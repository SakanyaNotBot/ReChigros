#include "OHAudioBackend.hpp"

#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audio_session_manager.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>

namespace rechigros::audio::detail {
namespace {
constexpr unsigned kInterrupted = 1;
constexpr unsigned kResumed = 2;
constexpr unsigned kRerouted = 4;
constexpr unsigned kFailed = 8;
constexpr ma_uint32 kNativeSampleRate = 48000;

// AudioSession belongs to the process, including when several devices are open.
std::mutex sessionMutex;
unsigned sessionUsers{};
bool ownsSession{};

ma_result streamResult(OH_AudioStream_Result result) {
  switch (result) {
    case AUDIOSTREAM_SUCCESS: return MA_SUCCESS;
    case AUDIOSTREAM_ERROR_INVALID_PARAM: return MA_INVALID_ARGS;
    case AUDIOSTREAM_ERROR_ILLEGAL_STATE: return MA_INVALID_OPERATION;
    default: return MA_ERROR;
  }
}
} // namespace

struct OHAudioState {
  ma_device* device{};
  OH_AudioRenderer* renderer{};
  OH_AudioSessionManager* session{};
  ma_uint32 bytesPerFrame{};
  ma_format format{ma_format_unknown};
  ma_uint32 channels{};
  bool sessionHeld{};
  std::atomic<bool> enabled{false};
  std::atomic<bool> interrupted{false};
  std::atomic<unsigned> inFlight{0};
  std::atomic<unsigned> events{0};
  std::atomic<float> gain{1.0F};
};

namespace {
static_assert(std::is_standard_layout_v<OHAudioDevice>);
static_assert(offsetof(OHAudioDevice, device) == 0);

OHAudioDevice& extended(ma_device* device) {
  return *reinterpret_cast<OHAudioDevice*>(device);
}

ma_result acquireSession(OHAudioState& state) {
  std::lock_guard<std::mutex> lock{sessionMutex};
  if (state.sessionHeld) return MA_SUCCESS;
  if (OH_AudioManager_GetAudioSessionManager(&state.session) != AUDIOCOMMON_RESULT_SUCCESS
      || state.session == nullptr) return MA_ERROR;
  if (sessionUsers == 0) {
    ownsSession = !OH_AudioSessionManager_IsAudioSessionActivated(state.session);
  }
  if (!OH_AudioSessionManager_IsAudioSessionActivated(state.session)) {
    if (OH_AudioSessionManager_SetScene(state.session, AUDIO_SESSION_SCENE_MEDIA)
        != AUDIOCOMMON_RESULT_SUCCESS) return MA_ERROR;
    OH_AudioSession_Strategy strategy{};
    strategy.concurrencyMode = CONCURRENCY_PAUSE_OTHERS;
    if (OH_AudioSessionManager_ActivateAudioSession(state.session, &strategy)
        != AUDIOCOMMON_RESULT_SUCCESS) return MA_ERROR;
  }
  ++sessionUsers;
  state.sessionHeld = true;
  return MA_SUCCESS;
}

void releaseSession(OHAudioState& state) {
  std::lock_guard<std::mutex> lock{sessionMutex};
  if (!state.sessionHeld) return;
  state.sessionHeld = false;
  if (--sessionUsers == 0 && ownsSession) {
    OH_AudioSessionManager_DeactivateAudioSession(state.session);
    ownsSession = false;
  }
}

void waitForCallbacks(OHAudioState& state) {
  while (state.inFlight.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
}

OH_AudioData_Callback_Result writeData(OH_AudioRenderer*, void* userData,
    void* audioData, int32_t byteCount) {
  if (audioData == nullptr || byteCount <= 0) return AUDIO_DATA_CALLBACK_RESULT_INVALID;
  std::memset(audioData, 0, static_cast<std::size_t>(byteCount));
  auto* state = static_cast<OHAudioState*>(userData);
  if (state == nullptr) return AUDIO_DATA_CALLBACK_RESULT_VALID;
  // The gate and counter share one order: a drained callback cannot enter the mixer later.
  state->inFlight.fetch_add(1, std::memory_order_seq_cst);
  if (state->enabled.load(std::memory_order_seq_cst)
      && !state->interrupted.load(std::memory_order_acquire) && state->bytesPerFrame != 0) {
    const auto frames = static_cast<ma_uint32>(byteCount) / state->bytesPerFrame;
    if (frames != 0) {
      const ma_result result = ma_device_handle_backend_data_callback(
          state->device, audioData, nullptr, frames);
      if (result != MA_SUCCESS) {
        std::memset(audioData, 0, static_cast<std::size_t>(byteCount));
        state->events.fetch_or(kFailed, std::memory_order_release);
      } else {
        const float gain = state->gain.load(std::memory_order_relaxed);
        if (gain != 1.0F) {
          ma_apply_volume_factor_pcm_frames(audioData, frames, state->format, state->channels, gain);
        }
      }
    }
  }
  state->inFlight.fetch_sub(1, std::memory_order_seq_cst);
  return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

void interrupt(OH_AudioRenderer*, void* userData, OH_AudioInterrupt_ForceType,
    OH_AudioInterrupt_Hint hint) {
  auto& state = *static_cast<OHAudioState*>(userData);
  switch (hint) {
    case AUDIOSTREAM_INTERRUPT_HINT_PAUSE:
    case AUDIOSTREAM_INTERRUPT_HINT_STOP:
      state.enabled.store(false, std::memory_order_seq_cst);
      state.interrupted.store(true, std::memory_order_release);
      state.events.fetch_or(kInterrupted, std::memory_order_release);
      break;
    case AUDIOSTREAM_INTERRUPT_HINT_RESUME:
      state.interrupted.store(false, std::memory_order_release);
      state.events.fetch_or(kResumed, std::memory_order_release);
      break;
    case AUDIOSTREAM_INTERRUPT_HINT_DUCK: state.gain.store(0.2F, std::memory_order_relaxed); break;
    case AUDIOSTREAM_INTERRUPT_HINT_MUTE: state.gain.store(0.0F, std::memory_order_relaxed); break;
    case AUDIOSTREAM_INTERRUPT_HINT_UNDUCK:
    case AUDIOSTREAM_INTERRUPT_HINT_UNMUTE: state.gain.store(1.0F, std::memory_order_relaxed); break;
    default: break;
  }
}

void outputChanged(OH_AudioRenderer*, void* userData, OH_AudioStream_DeviceChangeReason) {
  static_cast<OHAudioState*>(userData)->events.fetch_or(kRerouted, std::memory_order_release);
}

void streamError(OH_AudioRenderer*, void* userData, OH_AudioStream_Result) {
  auto& state = *static_cast<OHAudioState*>(userData);
  if (state.enabled.exchange(false, std::memory_order_seq_cst)) {
    state.events.fetch_or(kFailed, std::memory_order_release);
  }
}

void destroyRenderer(OHAudioState& state) {
  state.enabled.store(false, std::memory_order_seq_cst);
  if (state.renderer != nullptr) {
    OH_AudioRenderer_Stop(state.renderer);
    OH_AudioRenderer_Release(state.renderer);
    state.renderer = nullptr;
  }
  waitForCallbacks(state);
  releaseSession(state);
}

ma_result createRenderer(OHAudioState& state, ma_device_descriptor& descriptor,
    OH_AudioStream_LatencyMode mode, OH_AudioStream_SampleFormat format, bool requestPeriod) {
  OH_AudioStreamBuilder* builder{};
  auto result = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
  if (result != AUDIOSTREAM_SUCCESS || builder == nullptr) return MA_FAILED_TO_OPEN_BACKEND_DEVICE;
  const auto configure = [&]() -> OH_AudioStream_Result {
    auto status = OH_AudioStreamBuilder_SetSamplingRate(builder, kNativeSampleRate);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetChannelCount(builder, 2);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetSampleFormat(builder, format);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetLatencyMode(builder, mode);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_GAME);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    if (requestPeriod && descriptor.periodSizeInFrames != 0) {
      if (descriptor.periodSizeInFrames > static_cast<ma_uint32>(std::numeric_limits<int32_t>::max())) {
        return AUDIOSTREAM_ERROR_INVALID_PARAM;
      }
      status = OH_AudioStreamBuilder_SetFrameSizeInCallback(builder,
          static_cast<int32_t>(descriptor.periodSizeInFrames));
      if (status != AUDIOSTREAM_SUCCESS) return status;
    }
    status = OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, &writeData, &state);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetRendererInterruptCallback(builder, &interrupt, &state);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    status = OH_AudioStreamBuilder_SetRendererErrorCallback(builder, &streamError, &state);
    if (status != AUDIOSTREAM_SUCCESS) return status;
    return OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback(builder, &outputChanged, &state);
  };
  result = configure();
  if (result == AUDIOSTREAM_SUCCESS) result = OH_AudioStreamBuilder_GenerateRenderer(builder, &state.renderer);
  OH_AudioStreamBuilder_Destroy(builder);
  if (result != AUDIOSTREAM_SUCCESS || state.renderer == nullptr) {
    destroyRenderer(state);
    return MA_FAILED_TO_OPEN_BACKEND_DEVICE;
  }

  int32_t sampleRate{}, channels{}, frames{};
  OH_AudioStream_SampleFormat actualFormat{};
  OH_AudioStream_LatencyMode actualMode{};
  if (OH_AudioRenderer_GetSamplingRate(state.renderer, &sampleRate) != AUDIOSTREAM_SUCCESS
      || OH_AudioRenderer_GetChannelCount(state.renderer, &channels) != AUDIOSTREAM_SUCCESS
      || OH_AudioRenderer_GetSampleFormat(state.renderer, &actualFormat) != AUDIOSTREAM_SUCCESS
      || OH_AudioRenderer_GetFrameSizeInCallback(state.renderer, &frames) != AUDIOSTREAM_SUCCESS
      || OH_AudioRenderer_GetLatencyMode(state.renderer, &actualMode) != AUDIOSTREAM_SUCCESS
      || sampleRate <= 0 || channels != 2 || frames <= 0
      || (actualFormat != AUDIOSTREAM_SAMPLE_F32LE && actualFormat != AUDIOSTREAM_SAMPLE_S16LE)) {
    destroyRenderer(state);
    return MA_FAILED_TO_OPEN_BACKEND_DEVICE;
  }
  descriptor.format = actualFormat == AUDIOSTREAM_SAMPLE_F32LE ? ma_format_f32 : ma_format_s16;
  descriptor.channels = static_cast<ma_uint32>(channels);
  descriptor.sampleRate = static_cast<ma_uint32>(sampleRate);
  descriptor.shareMode = ma_share_mode_shared;
  descriptor.periodSizeInFrames = static_cast<ma_uint32>(frames);
  descriptor.periodSizeInMilliseconds = 0;
  // OHAudio exposes callback size, not the number of hardware buffers.
  descriptor.periodCount = 1;
  ma_channel_map_init_standard(ma_standard_channel_map_default, descriptor.channelMap,
      MA_MAX_CHANNELS, descriptor.channels);
  state.format = descriptor.format;
  state.channels = descriptor.channels;
  state.bytesPerFrame = ma_get_bytes_per_frame(descriptor.format, descriptor.channels);
  std::fprintf(stderr, "[audio] OHAudio %d Hz, %d ch, %s, %d frames/callback, %s latency\n",
      sampleRate, channels, descriptor.format == ma_format_f32 ? "f32" : "s16", frames,
      actualMode == AUDIOSTREAM_LATENCY_MODE_FAST ? "fast" : "normal");
  return MA_SUCCESS;
}

ma_result deviceInit(ma_device* device, const ma_device_config* config,
    ma_device_descriptor* playback, ma_device_descriptor*) {
  auto& ex = extended(device);
  ex.state = nullptr;
  if (config->deviceType != ma_device_type_playback) return MA_DEVICE_TYPE_NOT_SUPPORTED;
  if (playback->pDeviceID != nullptr && playback->pDeviceID->custom.i != 0) return MA_NO_DEVICE;
  if (playback->shareMode == ma_share_mode_exclusive) return MA_SHARE_MODE_NOT_SUPPORTED;
  void* memory = ma_malloc(sizeof(OHAudioState), &device->pContext->allocationCallbacks);
  if (memory == nullptr) return MA_OUT_OF_MEMORY;
  auto* state = new (memory) OHAudioState{};
  state->device = device;
  const auto requested = *playback;
  const OH_AudioStream_LatencyMode modes[] = {
      AUDIOSTREAM_LATENCY_MODE_FAST, AUDIOSTREAM_LATENCY_MODE_NORMAL};
  const OH_AudioStream_SampleFormat formats[] = {AUDIOSTREAM_SAMPLE_F32LE, AUDIOSTREAM_SAMPLE_S16LE};
  for (auto mode : modes) {
    if (mode == AUDIOSTREAM_LATENCY_MODE_FAST
        && config->performanceProfile != ma_performance_profile_low_latency) continue;
    for (auto format : formats) {
      for (bool requestPeriod : {true, false}) {
        auto candidate = requested;
        if (createRenderer(*state, candidate, mode, format, requestPeriod) == MA_SUCCESS) {
          *playback = candidate;
          ex.state = state;
          return MA_SUCCESS;
        }
      }
    }
  }
  state->~OHAudioState();
  ma_free(memory, &device->pContext->allocationCallbacks);
  return MA_FAILED_TO_OPEN_BACKEND_DEVICE;
}

ma_result deviceUninit(ma_device* device) {
  auto& ex = extended(device);
  if (ex.state != nullptr) {
    destroyRenderer(*ex.state);
    ex.state->~OHAudioState();
    ma_free(ex.state, &device->pContext->allocationCallbacks);
    ex.state = nullptr;
  }
  return MA_SUCCESS;
}

ma_result deviceStart(ma_device* device) {
  auto* state = extended(device).state;
  if (state == nullptr) return MA_INVALID_OPERATION;
  const auto sessionResult = acquireSession(*state);
  if (sessionResult != MA_SUCCESS) return sessionResult;
  state->interrupted.store(false, std::memory_order_release);
  state->enabled.store(true, std::memory_order_seq_cst);
  auto result = OH_AudioRenderer_Start(state->renderer);
  OH_AudioStream_State nativeState{};
  if (result == AUDIOSTREAM_SUCCESS) {
    result = OH_AudioRenderer_GetCurrentState(state->renderer, &nativeState);
    if (result == AUDIOSTREAM_SUCCESS && nativeState != AUDIOSTREAM_STATE_RUNNING) {
      result = AUDIOSTREAM_ERROR_ILLEGAL_STATE;
    }
  }
  if (result != AUDIOSTREAM_SUCCESS) {
    state->enabled.store(false, std::memory_order_seq_cst);
    OH_AudioRenderer_Stop(state->renderer);
    waitForCallbacks(*state);
    releaseSession(*state);
  }
  return streamResult(result);
}

ma_result deviceStop(ma_device* device) {
  auto* state = extended(device).state;
  if (state == nullptr) return MA_INVALID_OPERATION;
  state->enabled.store(false, std::memory_order_seq_cst);
  const auto result = OH_AudioRenderer_Stop(state->renderer);
  waitForCallbacks(*state);
  if (result == AUDIOSTREAM_SUCCESS) releaseSession(*state);
  return streamResult(result);
}

ma_result deviceInfo(ma_context*, ma_device_type type, const ma_device_id* id, ma_device_info* info) {
  if (type != ma_device_type_playback) return MA_DEVICE_TYPE_NOT_SUPPORTED;
  if (id != nullptr && id->custom.i != 0) return MA_NO_DEVICE;
  *info = {};
  std::strcpy(info->name, "OHAudio default output");
  info->isDefault = MA_TRUE;
  info->nativeDataFormatCount = 2;
  for (ma_uint32 i = 0; i < 2; ++i) {
    info->nativeDataFormats[i].format = i == 0 ? ma_format_f32 : ma_format_s16;
    info->nativeDataFormats[i].channels = 2;
    info->nativeDataFormats[i].sampleRate = kNativeSampleRate;
    info->nativeDataFormats[i].flags = 0;
  }
  return MA_SUCCESS;
}

ma_result enumerateDevices(ma_context* context, ma_enum_devices_callback_proc callback, void* userData) {
  ma_device_info info{};
  deviceInfo(context, ma_device_type_playback, nullptr, &info);
  callback(context, ma_device_type_playback, &info, userData);
  return MA_SUCCESS;
}

void notify(ma_device& device, ma_device_notification_type type) {
  if (device.onNotification == nullptr) return;
  ma_device_notification notification{};
  notification.pDevice = &device;
  notification.type = type;
  device.onNotification(&notification);
}
} // namespace

ma_result initializeOHAudioBackend(ma_context*, const ma_context_config*, ma_backend_callbacks* callbacks) {
  *callbacks = {};
  callbacks->onContextEnumerateDevices = &enumerateDevices;
  callbacks->onContextGetDeviceInfo = &deviceInfo;
  callbacks->onDeviceInit = &deviceInit;
  callbacks->onDeviceUninit = &deviceUninit;
  callbacks->onDeviceStart = &deviceStart;
  callbacks->onDeviceStop = &deviceStop;
  return MA_SUCCESS;
}

void dispatchOHAudioNotifications(OHAudioDevice& device) {
  auto* state = device.state;
  if (state == nullptr) return;
  const auto events = state->events.exchange(0, std::memory_order_acq_rel);
  if (state->interrupted.load(std::memory_order_acquire)) {
    if ((events & kInterrupted) != 0) {
      waitForCallbacks(*state);
      notify(device.device, ma_device_notification_type_interruption_began);
    }
    state->events.fetch_or(events & (kRerouted | kFailed), std::memory_order_release);
  } else if ((events & (kResumed | kRerouted | kFailed)) != 0) {
    // The engine may replace decoded buffers once notified, so drain the mixer first.
    state->enabled.store(false, std::memory_order_seq_cst);
    waitForCallbacks(*state);
    notify(device.device, ma_device_notification_type_rerouted);
  }
}

} // namespace rechigros::audio::detail
