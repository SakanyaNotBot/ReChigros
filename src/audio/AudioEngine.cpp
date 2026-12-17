#include "rechigros/audio/AudioEngine.hpp"

#include "rechigros/audio/BufferAccess.hpp"
#include "rechigros/audio/Decoder.hpp"
#include "rechigros/audio/Mixer.hpp"
#include "rechigros/audio/MusicBlock.hpp"
#include "rechigros/audio/OutputClockSnapshot.hpp"
#include "rechigros/audio/OutputAnchorState.hpp"
#include "rechigros/audio/PlaybackSeek.hpp"
#include "rechigros/audio/PlaybackTimeline.hpp"
#include "rechigros/audio/ScheduledEffects.hpp"
#include "rechigros/audio/EventQueue.hpp"
#include "rechigros/audio/LiveHitQueue.hpp"
#include "rechigros/game/HitSoundEvent.hpp"
#include "DevicePlaybackClock.hpp"
#include "DeviceOutput.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <miniaudio.h>

#if defined(__OHOS__)
#include "OHAudioBackend.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#include "rechigros/game/Chart.hpp"
#if defined(__ANDROID__)
#include "OutputPcmProbe.hpp"
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <dlfcn.h>
#endif

namespace rechigros::audio {
namespace {
constexpr std::uint32_t kOutputChannels = 2;
/// Device period hint. The mixer accepts the negotiated native callback size.
#if defined(__ANDROID__)
constexpr std::uint32_t kPeriodFrames = 256; // OpenSL fallback and integer conversion scratch.
#else
constexpr std::uint32_t kPeriodFrames = 128;
#endif
/// OpenSL allocates two queue entries. AAudio negotiates its native burst before the
/// working queue is sized; Core Audio derives its preferred IO duration from kPeriodFrames.
constexpr std::uint32_t kPeriodCount = 2;
/// Depth of the lock-free effect queue. Triggers are dropped when it is full. The index
/// registers are 32-bit, so the capacity matches them and the ring arithmetic stays in one
/// type.
constexpr std::uint32_t kSfxQueueCapacity = 1024;
std::int64_t nowNanoseconds() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

void logAudio(const char* format, ...) noexcept {
  va_list arguments;
  va_start(arguments, format);
#if defined(__ANDROID__)
  __android_log_vprint(ANDROID_LOG_INFO, "ReChigrosAudio", format, arguments);
#else
  std::vfprintf(stderr, format, arguments);
#endif
  va_end(arguments);
}

#if defined(__ANDROID__)
// The backend can replace the native stream on its own route-change thread.
// Skip a clock or buffer query rather than blocking the game frame on that replacement.
class StreamAccess final {
public:
  explicit StreamAccess(ma_device& device) {
    if (device.pContext->backend == ma_backend_aaudio) {
      mutex_ = &device.aaudio.rerouteLock;
      locked_ = pthread_mutex_trylock(mutex_) == 0;
    }
  }
  ~StreamAccess() { if (mutex_ && locked_) pthread_mutex_unlock(mutex_); }
  explicit operator bool() const { return locked_; }
  StreamAccess(const StreamAccess&) = delete;
  StreamAccess& operator=(const StreamAccess&) = delete;
private:
  pthread_mutex_t* mutex_{};
  bool locked_{true};
};

struct AaudioShape {
  std::uint32_t burst{};
  std::int32_t sharingMode{-1};
  std::int32_t performanceMode{-1};
  std::int32_t callbackFrames{-1};
  std::int32_t spatializationBehavior{-1};
  std::int32_t deviceId{};
};

/// The AAudio library is resolved at run time because the minimum API level predates it.
AaudioShape queryAaudioShape(const ma_device& device) noexcept {
  AaudioShape shape;
  if (device.pContext == nullptr || device.pContext->backend != ma_backend_aaudio) return shape;
  void* library = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) return shape;
  auto* native = static_cast<AAudioStream*>(device.aaudio.pStreamPlayback);
  if (native == nullptr) {
    dlclose(library);
    return shape;
  }
  using GetInt32 = std::int32_t (*)(AAudioStream*);
  const auto getBurst = reinterpret_cast<GetInt32>(
      dlsym(library, "AAudioStream_getFramesPerBurst"));
  const auto getSharing = reinterpret_cast<GetInt32>(
      dlsym(library, "AAudioStream_getSharingMode"));
  const auto getPerformance = reinterpret_cast<GetInt32>(
      dlsym(library, "AAudioStream_getPerformanceMode"));
  if (getBurst != nullptr) {
    const auto burst = getBurst(native);
    if (burst > 0) shape.burst = static_cast<std::uint32_t>(burst);
  }
  const auto getId = reinterpret_cast<GetInt32>(dlsym(library, "AAudioStream_getDeviceId"));
  const auto getCallback = reinterpret_cast<GetInt32>(dlsym(library, "AAudioStream_getFramesPerDataCallback"));
  const auto getSpatialization = reinterpret_cast<GetInt32>(
      dlsym(library, "AAudioStream_getSpatializationBehavior"));
  if (getId != nullptr) shape.deviceId = getId(native);
  if (getSharing != nullptr) shape.sharingMode = getSharing(native);
  if (getPerformance != nullptr) shape.performanceMode = getPerformance(native);
  if (getCallback != nullptr) shape.callbackFrames = getCallback(native);
  if (getSpatialization != nullptr) shape.spatializationBehavior = getSpatialization(native);
  dlclose(library);
  return shape;
}

const char* aaudioSharingModeName(std::int32_t mode) noexcept {
  if (mode == AAUDIO_SHARING_MODE_EXCLUSIVE) return "exclusive";
  return mode == AAUDIO_SHARING_MODE_SHARED ? "shared" : "unknown";
}
#endif

std::string musicFileKey(const std::filesystem::path& path) {
  if (path.empty()) return {};
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) return {};
  const auto modified = std::filesystem::last_write_time(path, error);
  if (error) return {};
  return platform::pathToUtf8(path) + "|" + std::to_string(size) + "|"
      + std::to_string(static_cast<long long>(modified.time_since_epoch().count()));
}

struct SoundEvent {
  std::uint64_t epoch{};
  const AudioBuffer* bank{};
  std::int64_t queuedAt{};
};

struct SoundTrace {
  std::int64_t queuedAt{}, mixedAt{};
  std::uint64_t outputFrame{}, generation{};
  double beatErrorMs{};
};

struct LiveHitTrace {
  std::uint64_t serial{}, outputFrame{}, generation{};
  std::uint32_t count{};
  int firstNote{}, lastNote{};
  std::int64_t queuedAt{}, mixedAt{};
};

struct CallbackTrace {
  std::uint32_t frames{};
  std::uint32_t mixNs{};
};

void mixSilence(float* output, std::uint32_t frameCount) noexcept {
  std::memset(output, 0, static_cast<std::size_t>(frameCount) * kOutputChannels * sizeof(float));
}
} // namespace

/// Implementation notes
/// --------------------
/// The device callback owns mixing, the voice pool and the low-pass state. Threads
/// that replace decoded buffers drain the current mix and clear its voices before the
/// swap. A callback arriving during replacement renders silence without blocking.
struct AudioEngine::Impl final {
  Impl() = default;
  ~Impl() {
    endOutputWorker();
    if (effectPrefetchThread_.joinable()) effectPrefetchThread_.join();
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  // -- device lifecycle ------------------------------------------------

#if defined(__ANDROID__)
  bool openAndroidOutput(ma_device_config& config, std::uint64_t revision, bool allowAaudio) {
    const auto current = [&] {
      return !revision || (!suspended_.load(std::memory_order_acquire)
          && outputRequests_.current().revision == revision);
    };
    const auto open = [&](ma_backend backend, ma_format format) {
      if (!current()) return false;
      config.playback.format = format;
      config.dataCallback = format == ma_format_s16 ? &Impl::integerDataCallback : &Impl::dataCallback;
      if (ma_context_init(&backend, 1, nullptr, &context_) != MA_SUCCESS) return false;
      configureDeviceOutput(context_);
      if (current() && ma_device_init(&context_, &config, &device_) == MA_SUCCESS) {
        contextOpen_ = true;
        return true;
      }
      ma_context_uninit(&context_);
      return false;
    };
    if (allowAaudio
        && (open(ma_backend_aaudio, ma_format_f32) || open(ma_backend_aaudio, ma_format_s16))) return true;
    if (allowAaudio) closeAndroidAnchor();
    if (!current()) return false;

    // OpenSL requires a period before it can create its two-entry queue.
    const auto hint = androidPrimaryOutputHint();
    config.sampleRate = hint.sampleRate;
    config.periodSizeInFrames = hint.periodFrames ? hint.periodFrames : kPeriodFrames;
    return open(ma_backend_opensl, ma_format_s16);
  }

  struct AnchorCallbacks {
    OutputAnchorState& state;
    std::atomic<bool>& ready;
    std::uint64_t instance;
  };

  /// Resolved at run time because the minimum API level predates AAudio.
  struct AaudioApi {
    void* library{};
    bool loaded{};
    aaudio_result_t (*createBuilder)(AAudioStreamBuilder**){};
    void (*deleteBuilder)(AAudioStreamBuilder*){};
    void (*setSharingMode)(AAudioStreamBuilder*, aaudio_sharing_mode_t){};
    void (*setPerformanceMode)(AAudioStreamBuilder*, aaudio_performance_mode_t){};
    void (*setUsage)(AAudioStreamBuilder*, aaudio_usage_t){};
    void (*setContentType)(AAudioStreamBuilder*, aaudio_content_type_t){};
    void (*setChannelCount)(AAudioStreamBuilder*, std::int32_t){};
    void (*setFormat)(AAudioStreamBuilder*, aaudio_format_t){};
    void (*setDataCallback)(AAudioStreamBuilder*, AAudioStream_dataCallback, void*){};
    void (*setErrorCallback)(AAudioStreamBuilder*, AAudioStream_errorCallback, void*){};
    aaudio_result_t (*openStream)(AAudioStreamBuilder*, AAudioStream**){};
    aaudio_result_t (*start)(AAudioStream*){};
    aaudio_result_t (*requestStop)(AAudioStream*){};
    aaudio_result_t (*close)(AAudioStream*){};
    std::int32_t (*getDeviceId)(AAudioStream*){};
    std::int32_t (*getPerformanceMode)(AAudioStream*){};
    std::int32_t (*getSharingMode)(AAudioStream*){};
    std::int32_t (*getFramesPerBurst)(AAudioStream*){};
    aaudio_stream_state_t (*getState)(AAudioStream*){};
  };

  bool loadAaudio() {
    if (aaudio_.loaded) return true;
    void* library = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
      logAudio("[audio] anchor: libaaudio.so unavailable (%s)\n", dlerror());
      return false;
    }
    bool complete = true;
    const auto bind = [&]<typename Pointer>(const char* name, Pointer& target) {
      void* symbol = dlsym(library, name);
      if (symbol == nullptr) {
        logAudio("[audio] anchor: missing entry point %s\n", name);
        complete = false;
      }
      target = reinterpret_cast<Pointer>(symbol);
    };
    bind("AAudio_createStreamBuilder", aaudio_.createBuilder);
    bind("AAudioStreamBuilder_delete", aaudio_.deleteBuilder);
    bind("AAudioStreamBuilder_setSharingMode", aaudio_.setSharingMode);
    bind("AAudioStreamBuilder_setPerformanceMode", aaudio_.setPerformanceMode);
    bind("AAudioStreamBuilder_setChannelCount", aaudio_.setChannelCount);
    bind("AAudioStreamBuilder_setFormat", aaudio_.setFormat);
    bind("AAudioStreamBuilder_setDataCallback", aaudio_.setDataCallback);
    bind("AAudioStreamBuilder_setErrorCallback", aaudio_.setErrorCallback);
    bind("AAudioStreamBuilder_openStream", aaudio_.openStream);
    bind("AAudioStream_requestStart", aaudio_.start);
    bind("AAudioStream_requestStop", aaudio_.requestStop);
    bind("AAudioStream_close", aaudio_.close);
    bind("AAudioStream_getDeviceId", aaudio_.getDeviceId);
    bind("AAudioStream_getPerformanceMode", aaudio_.getPerformanceMode);
    bind("AAudioStream_getSharingMode", aaudio_.getSharingMode);
    bind("AAudioStream_getFramesPerBurst", aaudio_.getFramesPerBurst);
    bind("AAudioStream_getState", aaudio_.getState);
    // Usage and content type setters were added in API 28.
    aaudio_.setUsage = reinterpret_cast<decltype(aaudio_.setUsage)>(
        dlsym(library, "AAudioStreamBuilder_setUsage"));
    aaudio_.setContentType = reinterpret_cast<decltype(aaudio_.setContentType)>(
        dlsym(library, "AAudioStreamBuilder_setContentType"));
    if (!complete) {
      dlclose(library);
      aaudio_ = {};
      return false;
    }
    aaudio_.library = library;
    aaudio_.loaded = true;
    return true;
  }

  // The power-saving output holds device-wide processing before the interactive stream opens.
  bool openAndroidAnchor() {
    if (anchorStream_ != nullptr && !androidAnchorLost()) return true;
    if (anchorStream_ != nullptr) closeAndroidAnchor();
    if (!loadAaudio()) return false;
    const auto revision = outputRequests_.current().revision;
    const auto current = [&] {
      return !suspended_.load(std::memory_order_acquire)
          && outputRequests_.current().revision == revision;
    };
    if (!current()) return false;
    AAudioStreamBuilder* builder = nullptr;
    if (aaudio_.createBuilder(&builder) != AAUDIO_OK || builder == nullptr) {
      logAudio("[audio] anchor builder failed\n");
      return false;
    }
    anchorCallbacks_ = std::make_unique<AnchorCallbacks>(
        AnchorCallbacks{anchorState_, anchorReady_, anchorState_.begin()});
    aaudio_.setSharingMode(builder, AAUDIO_SHARING_MODE_EXCLUSIVE);
    aaudio_.setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);
    if (aaudio_.setUsage) aaudio_.setUsage(builder, AAUDIO_USAGE_GAME);
    if (aaudio_.setContentType) aaudio_.setContentType(builder, AAUDIO_CONTENT_TYPE_MUSIC);
    aaudio_.setChannelCount(builder, static_cast<std::int32_t>(kOutputChannels));
    aaudio_.setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    aaudio_.setDataCallback(builder, &Impl::anchorCallback, anchorCallbacks_.get());
    aaudio_.setErrorCallback(builder, &Impl::anchorErrorCallback, anchorCallbacks_.get());
    const auto opened = aaudio_.openStream(builder, &anchorStream_);
    aaudio_.deleteBuilder(builder);
    if (opened != AAUDIO_OK || anchorStream_ == nullptr) {
      logAudio("[audio] anchor open failed: %d\n", static_cast<int>(opened));
      closeAndroidAnchor();
      return false;
    }
    const auto started = aaudio_.start(anchorStream_);
    const auto state = aaudio_.getState(anchorStream_);
    if (started == AAUDIO_OK && current() && !anchorState_.lost(anchorCallbacks_->instance)
        && state != AAUDIO_STREAM_STATE_DISCONNECTED && state != AAUDIO_STREAM_STATE_CLOSED) {
      anchorReady_.store(true, std::memory_order_release);
      anchorDeviceId_ = aaudio_.getDeviceId(anchorStream_);
      logAudio("[audio] anchor start requested state=%d route=%d performance=%d sharing=%s burst=%d\n",
          static_cast<int>(state), anchorDeviceId_, aaudio_.getPerformanceMode(anchorStream_),
          aaudioSharingModeName(aaudio_.getSharingMode(anchorStream_)),
          aaudio_.getFramesPerBurst(anchorStream_));
      return true;
    }
    logAudio("[audio] anchor start rejected: start=%d state=%d cancelled=%d\n",
        static_cast<int>(started), static_cast<int>(state), !current());
    closeAndroidAnchor();
    return false;
  }

  bool androidAnchorLost() const {
    if (anchorStream_ == nullptr) return false;
    const auto route = aaudio_.getDeviceId(anchorStream_);
    const auto state = aaudio_.getState(anchorStream_);
    const auto gameRoute = outputDeviceId_.load(std::memory_order_acquire);
    return anchorState_.lost(anchorCallbacks_->instance)
        || state == AAUDIO_STREAM_STATE_DISCONNECTED || state == AAUDIO_STREAM_STATE_CLOSED
        || (anchorDeviceId_ > 0 && route > 0 && route != anchorDeviceId_)
        || (outputUsesAaudio_.load(std::memory_order_acquire) && anchorDeviceId_ > 0
            && gameRoute > 0 && gameRoute != anchorDeviceId_);
  }

  void closeAndroidAnchor() {
    anchorReady_.store(false, std::memory_order_release);
    anchorState_.retire();
    if (auto* stream = std::exchange(anchorStream_, nullptr)) {
      aaudio_.requestStop(stream);
      aaudio_.close(stream);
    }
    anchorCallbacks_.reset();
    anchorDeviceId_ = 0;
  }

  static std::int32_t anchorCallback(AAudioStream*, void* user, void* audioData, std::int32_t frameCount) {
    if (audioData != nullptr && frameCount > 0) {
      std::memset(audioData, 0,
          static_cast<std::size_t>(frameCount) * kOutputChannels * sizeof(float));
      auto& callback = *static_cast<AnchorCallbacks*>(user);
      callback.state.pulled(callback.instance);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }

  static void anchorErrorCallback(AAudioStream*, void* user, aaudio_result_t) {
      auto& callback = *static_cast<AnchorCallbacks*>(user);
      callback.ready.store(false, std::memory_order_release);
      callback.state.failed(callback.instance);
  }

#endif

  bool openDeviceLocked(const OutputPreparation::Work& work) {
    if (deviceOpen_) return true;
    deviceLost_.store(false, std::memory_order_release);
    retiringDevice_.store(false, std::memory_order_release);
#if !defined(__ANDROID__)
    (void)work;
#endif

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = kOutputChannels;
    config.sampleRate = 0; // Follow the device rate; decoding converts at load time.
    config.periods = kPeriodCount;
    config.dataCallback = &Impl::dataCallback;
    config.notificationCallback = &Impl::notificationCallback;
    config.pUserData = this;
    config.noClip = MA_TRUE; // Every mixed frame is clamped here.
    config.noFixedSizedCallback = MA_TRUE;
#if defined(__ANDROID__)
    // One stream for both music and chords, always asking for low-latency delivery.
    const bool interactive = work.liveHits;
    deviceLiveHits_ = interactive;
    config.playback.shareMode = ma_share_mode_exclusive;
    config.performanceProfile = ma_performance_profile_low_latency;
    config.aaudio.allowSetBufferCapacity = MA_FALSE;
    config.aaudio.noAutoStartAfterReroute = MA_TRUE;
    config.aaudio.usage = ma_aaudio_usage_game;
    config.aaudio.contentType = ma_aaudio_content_type_music;
    config.opensl.streamType = ma_opensl_stream_type_media;
#else
    config.periodSizeInFrames = kPeriodFrames;
    config.performanceProfile = ma_performance_profile_low_latency;
#endif
#if defined(_WIN32)
    // Request the shared engine's minimum supported period.
    config.periodSizeInFrames = 1;
    config.wasapi.usage = ma_wasapi_usage_games;
    config.wasapi.noHardwareOffloading = MA_TRUE;
    config.wasapi.noAutoConvertSRC = MA_TRUE;
#endif

    std::int32_t primaryPeriod = 0;
#if defined(__ANDROID__)
    // The anchor has to exist before the game stream is created: the low-latency path is only
    // granted to a stream created on an output that no software device chain is attached to.
    const bool anchorReady = openAndroidAnchor();
    if (!anchorReady) {
      logAudio("[audio] low-latency AAudio output unavailable without a ready anchor; trying OpenSL\n");
    }
    if (!openAndroidOutput(config, work.revision, anchorReady)) return false;
    StreamAccess stream(device_);
    if (!stream) {
      ma_device_uninit(&device_);
      return false;
    }
    const auto shape = queryAaudioShape(device_);
    if (shape.deviceId > 0 && shape.performanceMode == AAUDIO_PERFORMANCE_MODE_NONE
        && shape.sharingMode == AAUDIO_SHARING_MODE_SHARED) {
      const auto hint = androidPrimaryOutputHint(shape.deviceId);
      if (hint.sampleRate == device_.playback.internalSampleRate) {
        primaryPeriod = static_cast<std::int32_t>(hint.periodFrames);
      }
    }
#else
    // Use a playback-only audio session on iOS.
    if (!contextOpen_) {
      ma_context_config contextConfig = ma_context_config_init();
#if defined(__APPLE__)
      contextConfig.coreaudio.sessionCategory = ma_ios_session_category_playback;
#endif
#if defined(__APPLE__)
      // Core Audio is the only playback backend on Apple platforms. Selecting it explicitly
      // keeps the preferred IO buffer and AVAudioSession category setup on the intended path.
      static constexpr ma_backend kAppleBackends[] = {ma_backend_coreaudio};
      const ma_result contextResult = ma_context_init(
          kAppleBackends, 1, &contextConfig, &context_);
#elif defined(__OHOS__)
      contextConfig.custom.onContextInit = &detail::initializeOHAudioBackend;
      static constexpr ma_backend kHarmonyBackends[] = {ma_backend_custom};
      const ma_result contextResult = ma_context_init(
          kHarmonyBackends, 1, &contextConfig, &context_);
#else
      const ma_result contextResult = ma_context_init(nullptr, 0, &contextConfig, &context_);
#endif
      if (contextResult != MA_SUCCESS) return false;
      configureDeviceOutput(context_);
      contextOpen_ = true;
    }

#if defined(_WIN32)
    if (context_.backend == ma_backend_wasapi) {
      config.wasapi.noAutoStreamRouting = MA_TRUE;
      if (!routeMonitor_.attach()) logAudio("[audio] WASAPI default endpoint notifications unavailable\n");
    }
#endif
    if (ma_device_init(&context_, &config, &device_) != MA_SUCCESS) return false;
#endif

#if defined(__ANDROID__)
    if (device_.pContext->backend == ma_backend_aaudio && anchorReady) {
      const auto shape = queryAaudioShape(device_);
      if (anchorDeviceId_ > 0 && shape.deviceId > 0 && shape.deviceId != anchorDeviceId_) {
        logAudio("[audio] anchor/game route mismatch anchor=%d game=%d\n",
            anchorDeviceId_, shape.deviceId);
        ma_device_uninit(&device_);
        if (contextOpen_) {
          ma_context_uninit(&context_);
          contextOpen_ = false;
        }
        closeAndroidAnchor();
        return false;
      }
    }
#endif

    deviceInitialized_ = true;
    outputBackend_.store(static_cast<int>(device_.pContext->backend), std::memory_order_release);
    deviceClock_.open(device_, primaryPeriod);
#if defined(__ANDROID__)
    if (device_.pContext->backend == ma_backend_aaudio) {
      const auto shape = queryAaudioShape(device_);
      outputUsesAaudio_.store(true, std::memory_order_release);
      outputDeviceId_.store(shape.deviceId, std::memory_order_release);
      outputSharingMode_.store(shape.sharingMode, std::memory_order_release);
      outputPerformanceMode_.store(shape.performanceMode, std::memory_order_release);
      outputSpatialization_.store(shape.spatializationBehavior, std::memory_order_release);
    } else {
      outputUsesAaudio_.store(false, std::memory_order_release);
      outputDeviceId_.store(0, std::memory_order_release);
      outputSharingMode_.store(-1, std::memory_order_release);
      outputPerformanceMode_.store(-1, std::memory_order_release);
      outputSpatialization_.store(-1, std::memory_order_release);
    }
#endif
    {
      std::lock_guard<std::mutex> state{stateMutex_};
      const auto newRate = device_.sampleRate != 0 ? device_.sampleRate : 48000U;
      retimeBuffers(newRate);
      sampleRate_.store(newRate, std::memory_order_release);
      const double workingFrames = deviceClock_.bufferFrames(device_);
      auto period = device_.playback.internalPeriodSizeInFrames
          ? device_.playback.internalPeriodSizeInFrames : kPeriodFrames;
      auto periods = device_.playback.internalPeriods ? device_.playback.internalPeriods : kPeriodCount;
#if defined(__ANDROID__)
      if (device_.pContext->backend == ma_backend_aaudio) {
        const double nativeFrames = workingFrames * device_.playback.internalSampleRate / newRate;
        // With variable callbacks the backend descriptor contains capacity, not a period.
        if (shape.burst) {
          period = shape.callbackFrames > 0 ? static_cast<ma_uint32>(shape.callbackFrames) : shape.burst;
          if (nativeFrames > 0.0) periods = static_cast<ma_uint32>(std::ceil(nativeFrames / period));
        }
        logAudio("[audio] request=exclusive/%s selected route=%d performance=%d sharing=%s stream_burst=%u callback=%d primary_period=%d active=%.0f frames (%.2f ms at %u Hz)\n",
            interactive ? "interactive" : "default",
            shape.deviceId, shape.performanceMode, aaudioSharingModeName(shape.sharingMode),
            shape.burst, shape.callbackFrames, primaryPeriod, nativeFrames, workingFrames * 1000.0 / newRate, newRate);
      }
#endif
      periodFrames_.store(period, std::memory_order_release);
      periodCount_.store(periods, std::memory_order_release);
      lowPass_.setSampleRate(static_cast<double>(newRate));
#if defined(__ANDROID__)
      if (device_.pContext->backend != ma_backend_aaudio)
#endif
      {
        logAudio("[audio] %s %u Hz, period %u frames x %u, working buffer %.2f ms\n",
            ma_get_backend_name(device_.pContext->backend), newRate, period, periods,
            workingFrames * 1000.0 / newRate);
      }
#if defined(_WIN32)
      logAudio("[audio] wasapi buffer %u frames, share mode %d, internal %u Hz %u ch format %d\n",
          device_.wasapi.actualBufferSizeInFramesPlayback,
          static_cast<int>(device_.playback.shareMode),
          device_.playback.internalSampleRate, device_.playback.internalChannels,
          static_cast<int>(device_.playback.internalFormat));
#endif
    }

    deviceOpen_.store(true, std::memory_order_release);
    return true;
  }

  void closeDeviceLocked() {
    retiringDevice_.store(true, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    deviceOpen_.store(false, std::memory_order_release);
    if (deviceInitialized_) {
      deviceInitialized_ = false;
      outputBackend_.store(-1, std::memory_order_release);
      if (ma_device_is_started(&device_)) ma_device_stop(&device_);
      deviceClock_.prepareClose();
      ma_device_uninit(&device_);
#if defined(__ANDROID__)
      outputUsesAaudio_.store(false, std::memory_order_release);
      outputDeviceId_.store(0, std::memory_order_release);
      outputSharingMode_.store(-1, std::memory_order_release);
      outputPerformanceMode_.store(-1, std::memory_order_release);
      outputSpatialization_.store(-1, std::memory_order_release);
      outputProbe_.close();
#endif
      deviceClock_.close();
      flushVoices();
      // The next stream starts with a fresh timeline even when its sample rate is unchanged.
      {
        std::lock_guard lock(seekMutex_);
        const auto target = seek_.read();
        const auto rate = sampleRate_.load(std::memory_order_relaxed);
        const double position = rate && target.generation == mixGeneration_
            ? mixPosition_ / rate : target.seconds;
        seek_.publish(position, soundEpoch_);
      }
    }
#if defined(__ANDROID__)
    closeAndroidAnchor();
#endif
    outputClock_.publish({});
    streamWarm_ = false;
    interrupted_.store(false, std::memory_order_release);
    if (contextOpen_) {
#if defined(_WIN32)
      routeMonitor_.detach();
#endif
      ma_context_uninit(&context_);
      contextOpen_ = false;
    }
  }

  bool startDeviceLocked() {
    if (!deviceOpen_ || suspended_.load(std::memory_order_acquire)) return false;
    if (!ma_device_is_started(&device_)) {
#if defined(__ANDROID__)
      {
        StreamAccess stream(device_);
        if (!stream) return false;
        deviceClock_.start(device_, generatedOutputFrames_.load(std::memory_order_relaxed));
      }
#else
      deviceClock_.start(device_, generatedOutputFrames_.load(std::memory_order_relaxed));
#endif
      if (ma_device_start(&device_) != MA_SUCCESS) return false;
    }
    // A synchronous backend can finish start before it posts the started notification.
    return !deviceLost_.load(std::memory_order_acquire);
  }

  // Native context creation and destruction share this thread, including WASAPI's COM lifetime.
  OutputPreparation::Ticket requestOutputLocked(bool liveHits, bool start) {
    const auto ticket = outputRequests_.request(liveHits, start);
    if (!outputWorker_.joinable()) {
      try {
        outputWorker_ = std::thread(&Impl::serviceOutput, this);
      } catch (const std::system_error&) {
        outputRequests_.complete(outputRequests_.current(), 0);
      }
    }
    return ticket;
  }

  void requestStart() {
    std::lock_guard lock(outputWorkerMutex_);
    if (suspended_.load(std::memory_order_acquire)) return;
    const auto work = outputRequests_.current();
    if (work.owner && outputWorker_.joinable()) outputRequests_.setStart(work.owner, true);
    else requestOutputLocked(work.liveHits, true);
  }

  void endOutputWorker() {
    std::lock_guard lock(outputWorkerMutex_);
    outputRequests_.shutdown();
    if (outputWorker_.joinable()) outputWorker_.join();
  }

  bool waitForPull(const OutputPreparation::Work& work) const {
    const auto before = silentCallbacks_.load(std::memory_order_acquire);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (silentCallbacks_.load(std::memory_order_acquire) == before) {
      if (suspended_.load(std::memory_order_acquire) || deviceLost_.load(std::memory_order_acquire)
          || ma_device_get_state(&device_) != ma_device_state_started
          || outputRequests_.current().revision != work.revision
          || std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  void prepareOutputLocked(const OutputPreparation::Work& work) {
    priming_.store(true, std::memory_order_release);
    const bool suspended = suspended_.load(std::memory_order_acquire);
#if defined(_WIN32)
    if (routeMonitor_.consumeChange()) deviceLost_.store(true, std::memory_order_release);
#endif
    const bool reuse = deviceOpen_ && !work.reopen && !deviceLost_.load(std::memory_order_acquire)
        && !suspended && work.owner && deviceProfileMatches(work)
        && (!streamWarm_ || (work.start && running_.load(std::memory_order_acquire)));
    if (!reuse) {
      if (work.owner && deviceOwner_ == work.owner && work.reopen
          && playing_.load(std::memory_order_acquire) && !paused_.load(std::memory_order_acquire)) {
        const auto heard = outputClock_.read();
        if (heard.rate && heard.generation && heard.sampledNs) {
          seekTo(heard.lastMusicFrame / heard.rate, heard.generation);
        }
      }
      closeDeviceLocked();
    }
    if (reuse && deviceOwner_ != work.owner) {
      soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
      logAudio("[audio] reuse stream owner=%llu\n", static_cast<unsigned long long>(work.owner));
    }
    deviceOwner_ = work.owner;
    if (!work.owner || suspended) {
      priming_.store(false, std::memory_order_release);
      return;
    }
    const auto current = [&] { return outputRequests_.current().revision == work.revision
        && !suspended_.load(std::memory_order_acquire); };
    bool ready = current() && openDeviceLocked(work) && current();
#if defined(__ANDROID__)
    if (ready && !reuse && work.liveHits && outputProbe_.open(hitPcmProbePath_, sampleRate_.load())) {
      logAudio("[audio] PCM probe origin=%llu rate=%u\n",
          static_cast<unsigned long long>(generatedOutputFrames_.load()), sampleRate_.load());
    }
#endif
    if (ready && work.start && !streamWarm_) {
      ready = startDeviceLocked() && waitForPull(work);
      streamWarm_ = ready;
    }
    if (!current()) return;
    ready = ready && !deviceLost_.load(std::memory_order_acquire)
        && (!work.start || running_.load(std::memory_order_acquire));
    if (!ready) closeDeviceLocked();
    else sampleOutputClock();
    priming_.store(false, std::memory_order_release);
    if (outputRequests_.complete(work, ready ? sampleRate_.load() : 0U)) {
      logAudio("[audio] output owner=%llu revision=%llu warm=%d rate=%u\n",
          static_cast<unsigned long long>(work.owner), static_cast<unsigned long long>(work.revision),
          streamWarm_, ready ? sampleRate_.load() : 0U);
    }
  }

  bool deviceProfileMatches(const OutputPreparation::Work& work) const noexcept {
#if defined(__ANDROID__)
    return work.liveHits == deviceLiveHits_;
#else
    (void)work;
    return true;
#endif
  }

  void serviceOutput() {
    OutputPreparation::Work work;
    auto revision = work.revision;
    while (outputRequests_.next(revision, work, deviceOpen_.load(std::memory_order_relaxed))) {
      std::lock_guard lock(deviceMutex_);
      if (outputRequests_.current().revision != work.revision) continue;
      if (revision != work.revision) {
        revision = work.revision;
        try {
          prepareOutputLocked(work);
        } catch (const std::exception& error) {
          logAudio("[audio] output preparation failed: %s\n", error.what());
          closeDeviceLocked();
          priming_.store(false, std::memory_order_release);
          outputRequests_.complete(work, 0);
        }
      } else if (deviceOpen_) {
#if defined(__OHOS__)
        detail::dispatchOHAudioNotifications(ohaudioDevice_);
#endif
#if defined(_WIN32)
        if (routeMonitor_.consumeChange()) deviceLost_.store(true, std::memory_order_release);
#endif
        const bool stopped = work.start && streamWarm_ && !interrupted_.load(std::memory_order_acquire)
            && (!running_.load(std::memory_order_acquire) || !ma_device_is_started(&device_));
#if defined(__ANDROID__)
        const bool anchorLost = androidAnchorLost();
        if (anchorLost) {
          anchorReady_.store(false, std::memory_order_release);
          logAudio("[audio] anchor route lost; rebuilding the playback output\n");
        }
#else
        const bool anchorLost = false;
#endif
        if (deviceLost_.load(std::memory_order_acquire) || stopped || anchorLost) {
          outputRequests_.recover(work);
        } else if (running_.load(std::memory_order_acquire)) {
          sampleOutputClock();
        }
      }
    }
    std::lock_guard lock(deviceMutex_);
    closeDeviceLocked();
  }

  // -- exclusive buffer access -----------------------------------------

  /// Requests an exclusive window for replacing decoded buffers. Returns once the
  /// audio thread has dropped every reference to them.
  void beginExclusive() {
    pcmAccess_.requestSwap();
    while (!pcmAccess_.trySwap()) std::this_thread::sleep_for(std::chrono::microseconds{200});
    soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
    flushVoices();
    liveBatches_.clear();
    queue_.clear();
    lowPass_.reset();
  }

  void endExclusive() { pcmAccess_.endSwap(); }

  /// Holds an exclusive window for the lifetime of the object.
  class ExclusiveScope final {
  public:
    explicit ExclusiveScope(Impl& impl) : impl_(impl), deviceLock_(impl.deviceMutex_) { impl_.beginExclusive(); }
    ~ExclusiveScope() { impl_.endExclusive(); }
    ExclusiveScope(const ExclusiveScope&) = delete;
    ExclusiveScope& operator=(const ExclusiveScope&) = delete;

  private:
    Impl& impl_;
    std::unique_lock<std::mutex> deviceLock_;
  };

  // The stopped stream leaves the next seek in seconds. Rebuild only PCM whose
  // rate differs from the new device, before its callback can read it.
  void retimeBuffers(std::uint32_t rate) {
    music_.resample(rate);
    musicDurationSec_.store(music_.durationSeconds(), std::memory_order_release);
    for (auto& bank : banks_) bank.resample(rate);
    std::lock_guard lock(customMutex_);
    for (auto& entry : customBanks_) entry.second->resample(rate);
  }

  // -- audio thread ----------------------------------------------------

  struct CallbackTimer {
    Impl& impl;
    std::uint32_t frames;
    std::int64_t started;

    CallbackTimer(Impl& owner, std::uint32_t count) noexcept : impl(owner), frames(count),
        started(owner.timingDiagnostics_.load(std::memory_order_relaxed) && owner.advancing()
            ? nowNanoseconds() : 0) {}

    ~CallbackTimer() {
      if (started) {
        const auto elapsed = std::clamp<std::int64_t>(nowNanoseconds() - started, 0,
            std::numeric_limits<std::uint32_t>::max());
        impl.callbackTraces_.push({frames, static_cast<std::uint32_t>(elapsed)});
      }
    }
  };

  static void dataCallback(ma_device* device, void* output, const void*, ma_uint32 frameCount) {
    auto& self = *static_cast<Impl*>(device->pUserData);
    const CallbackTimer timer{self, frameCount};
    self.mix(static_cast<float*>(output), frameCount);
  }

  static void notificationCallback(const ma_device_notification* notification) {
    if (notification == nullptr || notification->pDevice == nullptr) return;
    auto* self = static_cast<Impl*>(notification->pDevice->pUserData);
    if (self == nullptr) return;
    if (self->retiringDevice_.load(std::memory_order_acquire)) return;
    switch (notification->type) {
      case ma_device_notification_type_started:
        self->interrupted_.store(false, std::memory_order_release);
        self->running_.store(true, std::memory_order_release);
        break;
      case ma_device_notification_type_stopped:
        // A deliberate ma_device_stop is not a device loss: the same device can be started
        // again. Rebuilding it here would turn every pause/resume into a risky reinit.
        self->running_.store(false, std::memory_order_release);
        break;
      case ma_device_notification_type_rerouted:
#if !defined(__OHOS__)
      case ma_device_notification_type_interruption_began:
#endif
        self->running_.store(false, std::memory_order_release);
        self->deviceLost_.store(true, std::memory_order_release);
        break;
#if defined(__OHOS__)
      case ma_device_notification_type_interruption_began:
        self->interrupted_.store(true, std::memory_order_release);
        self->running_.store(false, std::memory_order_release);
        self->soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
        break;
#endif
      default:
        break;
    }
  }

  void flushVoices() { voices_.clear(); }

  static void integerDataCallback(ma_device* device, void* output, const void*, ma_uint32 frameCount) {
    auto& self = *static_cast<Impl*>(device->pUserData);
    const CallbackTimer timer{self, frameCount};
    auto* destination = static_cast<ma_int16*>(output);
    while (destination != nullptr && frameCount > 0) {
      const auto count = std::min<ma_uint32>(frameCount, kPeriodFrames);
      self.mix(self.integerMix_.data(), count);
      ma_pcm_f32_to_s16(destination, self.integerMix_.data(), count * kOutputChannels,
          ma_dither_mode_none);
      destination += count * kOutputChannels;
      frameCount -= count;
    }
  }

  AudioBuffer* bankFor(int noteType) noexcept {
    if (noteType <= 0 || static_cast<std::size_t>(noteType) >= banks_.size()) return nullptr;
    return &banks_[static_cast<std::size_t>(noteType)];
  }

  const AudioBuffer* noteBank(int type, int noteIndex) noexcept {
    const auto index = static_cast<std::size_t>(noteIndex);
    if (index < noteBanks_.size() && noteBanks_[index]) return noteBanks_[index];
    return bankFor(soundEffectBankFor(type));
  }

  bool acceptsEffects() const noexcept {
    return playing_.load(std::memory_order_acquire) && !paused_.load(std::memory_order_acquire)
        && !suspended_.load(std::memory_order_acquire) && running_.load(std::memory_order_acquire)
        && !deviceLost_.load(std::memory_order_acquire) && !priming_.load(std::memory_order_acquire);
  }

  std::int64_t effectTimestamp() const noexcept {
    return timingDiagnostics_.load(std::memory_order_relaxed) ? nowNanoseconds() : 0;
  }

  void queueEffect(const AudioBuffer* bank, std::uint64_t epoch) noexcept {
    if (bank && !queue_.push({epoch, bank, effectTimestamp()})) {
      droppedEffects_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  bool scheduleEffect(const AudioBuffer* bank, double musicSec, std::uint64_t epoch) noexcept {
    if (!bank || !std::isfinite(musicSec)) return false;
    if (scheduledEffects_.push({epoch, bank, effectTimestamp()}, musicSec, epoch)) return true;
    rejectedSchedules_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  void spawnVoice(const SoundEvent& event, std::uint64_t outputFrame,
      double beatErrorMs = std::numeric_limits<double>::quiet_NaN()) {
    if (event.bank == nullptr || event.bank->empty()) return;
    voices_.start(event.bank->data(), event.bank->frameCount());
    if (event.queuedAt != 0) {
      soundTraces_.push({event.queuedAt, nowNanoseconds(), outputFrame, mixGeneration_, beatErrorMs});
    }
  }

  void mix(float* output, std::uint32_t frameCount) {
    if (output == nullptr || frameCount == 0) return;
#if defined(__ANDROID__)
    struct CaptureOutput {
      OutputPcmProbe& probe;
      const float* stereo;
      std::uint32_t frames;
      ~CaptureOutput() { probe.append(stereo, frames); }
    } capture{outputProbe_, output, frameCount};
#endif
    const auto callbackStartOutputFrames = generatedOutputFrames_.fetch_add(frameCount,
        std::memory_order_relaxed);
    const auto rate = sampleRate_.load(std::memory_order_relaxed);
    const auto publishOutput = [&](float speed) {
      playbackTimeline_.publish(callbackStartOutputFrames, frameCount, mixPosition_, speed,
          mixGeneration_, nowNanoseconds(), rate);
    };

    if (!pcmAccess_.tryMix()) {
      publishOutput(0.0F);
      mixSilence(output, frameCount);
      return;
    }
    struct ReleasePcm {
      BufferAccess& access;
      ~ReleasePcm() { access.endMix(); }
    } release{pcmAccess_};

    const auto effectEpoch = soundEpoch_.load(std::memory_order_acquire);
    const auto target = seek_.read();
    if (target.generation && mixGeneration_ != target.generation) {
      mixGeneration_ = target.generation;
      mixPosition_ = target.seconds * rate;
      lowPass_.reset();
    }
    if (musicMixEpoch_ != effectEpoch) {
      flushVoices();
      musicMixEpoch_ = effectEpoch;
    }

    const bool priming = priming_.load(std::memory_order_acquire);
    const bool audible = target.generation && rate && playing_.load(std::memory_order_acquire)
        && !paused_.load(std::memory_order_acquire) && !priming
        && !suspended_.load(std::memory_order_acquire) && !deviceLost_.load(std::memory_order_acquire)
        && !retiringDevice_.load(std::memory_order_acquire);
    if (!audible) {
      // Keep the slots available during a pause or a run handoff without consuming a newer hit.
      for (std::uint32_t i = 0; i < decltype(queue_)::kUsableCapacity; ++i) {
        if (!queue_.consume([effectEpoch](const SoundEvent& event) { return event.epoch < effectEpoch; })) break;
      }
      liveBatches_.discardBefore(effectEpoch);
      scheduledEffects_.discardBefore(effectEpoch);
      publishOutput(0.0F);
      mixSilence(output, frameCount);
      if (priming) silentCallbacks_.fetch_add(1, std::memory_order_release);
      return;
    }

    const auto musicFrames = music_.frameCount();

    const float speed = mixer::clampSpeed(playbackSpeed_.load(std::memory_order_relaxed));
    const float musicGain = mixer::clampGain(musicVolume_.load(std::memory_order_relaxed));
    const float sfxGain = mixer::clampGain(sfxVolume_.load(std::memory_order_relaxed));
    const bool looping = musicLooping_.load(std::memory_order_relaxed);

    const float filterDelta = static_cast<float>(1.0 / static_cast<double>(rate)) * speed;
    const float targetCutoff = lowPassEnabled_.load(std::memory_order_relaxed)
        ? LowPassFilter::kClosedCutoffHz : LowPassFilter::kOpenCutoffHz;

    const double firstMusicFrame = mixPosition_;
    publishOutput(speed);
    lowPass_.setTargetCutoff(targetCutoff);
    mixPosition_ = mixer::renderMusicBlock(output, frameCount, music_.data(), musicFrames,
        mixPosition_, speed, looping, musicGain, lowPass_, filterDelta);

    // New effects can still use the first sample until the block is handed to the device.
    if (effectEpoch == soundEpoch_.load(std::memory_order_acquire)) {
      for (std::uint32_t i = 0; i < decltype(queue_)::kUsableCapacity; ++i) {
        if (!queue_.consume([&](const SoundEvent& event) {
              if (event.epoch > effectEpoch) return false;
              if (event.epoch == effectEpoch) spawnVoice(event, callbackStartOutputFrames);
              return true;
            })) break;
      }
    }
    if (effectEpoch == soundEpoch_.load(std::memory_order_acquire)) {
      liveBatches_.startDue(effectEpoch, voices_, [&](const LiveHitBatch& batch) {
        if (batch.submittedNs) liveHitTraces_.push({batch.serial,
            callbackStartOutputFrames, mixGeneration_, batch.count, batch.hits[0].noteIndex,
            batch.hits[batch.count - 1].noteIndex, batch.submittedNs, nowNanoseconds()});
      });
    }
    std::uint32_t mixedFrames = 0;
    const auto finishUntil = [&](std::uint32_t end) {
      if (end > mixedFrames) voices_.finish(output + 2 * mixedFrames, end - mixedFrames, sfxGain);
      mixedFrames = end;
    };
    if (effectEpoch == soundEpoch_.load(std::memory_order_acquire)) {
      scheduledEffects_.consume(effectEpoch, firstMusicFrame, rate, speed, frameCount,
          [&](const SoundEvent& sound, std::uint32_t offset, double beat) {
            finishUntil(offset);
            const double errorMs = ((firstMusicFrame + offset * static_cast<double>(speed)) / rate - beat) * 1000.0;
            spawnVoice(sound, callbackStartOutputFrames + offset, errorMs);
          });
    }
    if (effectEpoch != soundEpoch_.load(std::memory_order_acquire)) flushVoices();
    finishUntil(frameCount);
  }

  // -- transport and device timing --------------------------------------

  void seekTo(double seconds, std::uint64_t heardGeneration = 0) {
    std::lock_guard lock(seekMutex_);
    // A route recovery may replace only the seek revision that produced its checkpoint.
    if (heardGeneration && seek_.read().generation != heardGeneration) return;
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    const auto duration = musicDurationSec_.load(std::memory_order_acquire);
    if (duration > 0.0 && !musicLooping_.load(std::memory_order_relaxed)) {
      seconds = std::min(seconds, duration);
    }
    seek_.publish(seconds, soundEpoch_);
  }

  bool advancing() const noexcept {
    return playing_.load(std::memory_order_acquire) && !paused_.load(std::memory_order_acquire)
        && !suspended_.load(std::memory_order_acquire) && !priming_.load(std::memory_order_acquire);
  }

  static double generatedPosition(const PlaybackSeek::Target& target,
      const PlaybackTimeline::Window& window, std::int64_t now, bool advancing) noexcept {
    if (!window.rate || (target.generation && window.generation != target.generation)) return target.seconds;
    if (!advancing || window.speed == 0.0F) return window.endFrames() / window.rate;
    const auto elapsed = static_cast<double>(now - window.startedNs) * 1.0e-9;
    return mixer::estimatePlayheadFrames(window.musicFrame, static_cast<std::int32_t>(window.frames),
        window.speed, elapsed, window.rate) / window.rate;
  }

  double playheadSeconds() const noexcept {
    const auto target = seek_.read();
    const auto window = playbackTimeline_.latest();
    return generatedPosition(target, window, nowNanoseconds(), advancing());
  }

  static double estimateOutput(const PlaybackTimeline::Window& window, std::int64_t now,
      double bufferFrames) noexcept {
    return PlaybackTimeline::estimateOutputFrame(window.outputFrame, window.frames,
        static_cast<double>(now - window.startedNs) * 1.0e-9, window.rate, bufferFrames);
  }

  void sampleOutputClock() {
    const auto rate = sampleRate_.load(std::memory_order_relaxed);
#if defined(__ANDROID__)
    StreamAccess stream(device_);
    if (!stream) return;
    if (device_.pContext->backend == ma_backend_aaudio && !device_.aaudio.pStreamPlayback) {
      deviceLost_.store(true, std::memory_order_release);
      return;
    }
#endif
    if (streamWarm_) deviceClock_.maintainBuffer(device_, advancing());
    const auto buffer = deviceClock_.bufferFrames(device_);
    const auto target = seek_.read();
    if (!target.generation) return;
    const auto window = playbackTimeline_.latest();
    const bool haveWindow = window.rate == rate && window.generation == target.generation;
    double output = 0.0;
    const bool native = haveWindow && running_.load(std::memory_order_acquire)
        && deviceClock_.outputFrame(device_, output);
    const auto now = nowNanoseconds();
    if (!native && haveWindow) output = estimateOutput(window, now, buffer);
    auto music = target.seconds * rate;
    if (haveWindow) (void)playbackTimeline_.position(output, target.generation, music);
    outputClock_.publish({output, buffer, music, haveWindow ? now : 0, target.generation, rate, native});
  }

  void traceLiveBatches(double outputFrame, std::uint32_t rate, bool deviceClock,
      std::uint64_t generation, std::int64_t now) {
    LiveHitTrace t;
    while (liveHitTraces_.pop(t)) {
      const double mixedMs = static_cast<double>(t.mixedAt - t.queuedAt) * 1e-6;
      double outputMs = std::numeric_limits<double>::quiet_NaN();
      if (rate && t.generation == generation && std::isfinite(outputFrame)) {
        const double estimate = static_cast<double>(now - t.queuedAt) * 1e-6
            + (static_cast<double>(t.outputFrame) - outputFrame) * 1000.0 / rate;
        if (estimate + 1000.0 / rate >= mixedMs) outputMs = std::max(0.0, estimate);
      }
      logAudio("[audio] hit batch path=music serial=%llu count=%u notes=%d..%d frame=%llu queue_to_mix_ms=%.3f queue_to_reported_output_ms=%.3f device_clock=%d\n",
          static_cast<unsigned long long>(t.serial), t.count, t.firstNote, t.lastNote,
          static_cast<unsigned long long>(t.outputFrame), mixedMs, outputMs, deviceClock);
    }
  }

  bool resolveOutputFrame(const OutputClockSample& clock, const PlaybackTimeline::Window& window,
      std::uint64_t generation, std::int64_t now, double& output, bool& native) const noexcept {
    if (!clock.rate || clock.rate != window.rate || window.generation != generation
        || !running_.load(std::memory_order_acquire) || deviceLost_.load(std::memory_order_acquire)
        || suspended_.load(std::memory_order_acquire) || priming_.load(std::memory_order_acquire)) return false;
    native = clock.deviceClock && clock.freshAt(now, generation);
    output = native ? clock.frameAt(now) : estimateOutput(window, now, clock.bufferFrames);
    return true;
  }

  AudioEngine::PlaybackPosition playbackPosition() const noexcept {
    const auto target = seek_.read();
    const auto clock = outputClock_.read();
    const auto window = playbackTimeline_.latest();
    const auto now = nowNanoseconds();
    const auto generation = target.generation ? target.generation : window.generation;
    AudioEngine::PlaybackPosition result;
    result.generatedSec = generatedPosition(target, window, now, advancing());
    result.audibleSec = clock.rate && clock.generation == generation
        ? clock.lastMusicFrame / clock.rate : (target.generation ? target.seconds : result.generatedSec);
    double output = 0.0;
    double music = 0.0;
    if (resolveOutputFrame(clock, window, generation, now, output, result.deviceClock)
        && playbackTimeline_.position(output, generation, music)) {
      result.audibleSec = music / clock.rate;
    }
    const double speed = playbackSpeed_.load(std::memory_order_relaxed);
    result.outputDelaySec = std::max(0.0, result.generatedSec - result.audibleSec)
        / std::max(0.05, speed);
    return result;
  }

  void drainTimingDiagnostics() {
    const auto clock = outputClock_.read();
    const auto target = seek_.read();
    const auto window = playbackTimeline_.latest();
    const auto now = nowNanoseconds();
    double output = std::nan("");
    bool native = false;
    (void)resolveOutputFrame(clock, window, target.generation, now, output, native);
    traceLiveBatches(output, clock.rate, native, target.generation, now);
    SoundTrace trace;
    while (soundTraces_.pop(trace)) {
      const double mixedMs = static_cast<double>(trace.mixedAt - trace.queuedAt) * 1.0e-6;
      const double atOutputMs = clock.rate && trace.generation == target.generation && std::isfinite(output)
          ? static_cast<double>(now - trace.queuedAt) * 1.0e-6
              + (static_cast<double>(trace.outputFrame) - output) * 1000.0 / clock.rate
          : std::nan("");
      const bool valid = clock.rate && atOutputMs + 1000.0 / clock.rate >= mixedMs;
      logAudio("[audio] sound timing queued=%lld frame=%llu queued_to_mix=%.3f ms queued_to_output=%.3f ms clock=%d output_estimate_valid=%d primed=%d music_beat_error_ms=%.3f\n",
          static_cast<long long>(trace.queuedAt), static_cast<unsigned long long>(trace.outputFrame),
          mixedMs, valid ? std::max(0.0, atOutputMs) : std::nan(""), native, valid,
          std::isfinite(trace.beatErrorMs), trace.beatErrorMs);
    }
    CallbackTrace callback;
    while (callbackTraces_.pop(callback)) {
      callbackDurations_[callbackCount_++] = callback.mixNs;
      minCallbackFrames_ = std::min(minCallbackFrames_, callback.frames);
      maxCallbackFrames_ = std::max(maxCallbackFrames_, callback.frames);
      if (callbackCount_ != callbackDurations_.size()) continue;
      std::sort(callbackDurations_.begin(), callbackDurations_.end());
      logAudio("[audio] callback samples=%zu frames=%u..%u mix_us_p50=%.3f p95=%.3f p99=%.3f working_frames=%.0f\n",
          callbackCount_, minCallbackFrames_, maxCallbackFrames_, callbackDurations_[127] * 1.0e-3,
          callbackDurations_[243] * 1.0e-3, callbackDurations_[253] * 1.0e-3, clock.bufferFrames);
      callbackCount_ = 0;
      minCallbackFrames_ = std::numeric_limits<std::uint32_t>::max();
      maxCallbackFrames_ = 0;
    }
    const auto effects = droppedEffects_.exchange(0, std::memory_order_relaxed);
    const auto batches = droppedBatches_.exchange(0, std::memory_order_relaxed);
    const auto truncated = truncatedChords_.exchange(0, std::memory_order_relaxed);
    const auto schedules = rejectedSchedules_.exchange(0, std::memory_order_relaxed);
    if (effects || batches || truncated || schedules) {
      logAudio("[audio] queue overflow effects=%u chords=%u truncated_chords=%u rejected_schedules=%u\n",
          effects, batches, truncated, schedules);
    }
  }

  // -- members ---------------------------------------------------------

  mutable std::mutex deviceMutex_;
  mutable std::mutex stateMutex_;
#if defined(__OHOS__)
  detail::OHAudioDevice ohaudioDevice_{};
  ma_device& device_{ohaudioDevice_.device};
#else
  ma_device device_{};
#endif
  DevicePlaybackClock deviceClock_;
  PlaybackTimeline playbackTimeline_;
  OutputClockSnapshot outputClock_;
  ma_context context_{};
#if defined(_WIN32)
  WasapiRouteMonitor routeMonitor_;
#endif
  std::atomic<bool> deviceOpen_{false};
  std::atomic<std::int32_t> outputBackend_{-1};
  bool deviceInitialized_{};
  bool contextOpen_{};
  bool streamWarm_{};

  std::atomic<bool> running_{false};
  std::atomic<bool> deviceLost_{false};
  std::atomic<bool> playing_{false};
  std::atomic<bool> paused_{true};
  std::atomic<bool> suspended_{false};
  std::atomic<bool> priming_{false};
  std::atomic<bool> retiringDevice_{false};
  std::atomic<bool> interrupted_{false};
  std::atomic<std::uint32_t> silentCallbacks_{0};
  OutputPreparation outputRequests_;
  std::mutex outputWorkerMutex_;
  std::thread outputWorker_;
  OutputPreparation::Ticket deviceOwner_{};
  OutputPreparation::Ticket standaloneOutput_{}; // Guarded by outputWorkerMutex_.
#if defined(__ANDROID__)
  bool deviceLiveHits_{};
  AaudioApi aaudio_{};
  AAudioStream* anchorStream_{};
  OutputAnchorState anchorState_;
  std::atomic<bool> anchorReady_{false};
  std::unique_ptr<AnchorCallbacks> anchorCallbacks_;
  std::int32_t anchorDeviceId_{};
  std::atomic<std::int32_t> outputDeviceId_{0}, outputSharingMode_{-1},
      outputPerformanceMode_{-1}, outputSpatialization_{-1};
  std::atomic<bool> outputUsesAaudio_{false};
  OutputPcmProbe outputProbe_;
  std::filesystem::path hitPcmProbePath_;
#endif
  LiveHitQueue liveBatches_;
  EventQueue<LiveHitTrace, 128> liveHitTraces_;
  std::vector<const AudioBuffer*> noteBanks_;
  std::uint64_t nextLiveBatch_{}, musicMixEpoch_{};

  std::atomic<std::uint32_t> sampleRate_{0};
  std::atomic<std::uint32_t> periodFrames_{kPeriodFrames};
  std::atomic<std::uint32_t> periodCount_{kPeriodCount};

  BufferAccess pcmAccess_;
  EventQueue<SoundEvent, kSfxQueueCapacity> queue_;
  ScheduledEffects<SoundEvent, mixer::EffectVoices::kCapacity> scheduledEffects_;
  PlaybackSeek seek_;
  std::mutex seekMutex_;
  std::atomic<double> musicDurationSec_{0.0};
  std::atomic<std::uint64_t> soundEpoch_{1};
  std::atomic<bool> timingDiagnostics_{false};
  std::atomic<std::uint32_t> droppedEffects_{0}, droppedBatches_{0}, truncatedChords_{0}, rejectedSchedules_{0};
  EventQueue<SoundTrace, kSfxQueueCapacity> soundTraces_;
  EventQueue<CallbackTrace, 512> callbackTraces_;
  std::array<std::uint32_t, 256> callbackDurations_{};
  std::size_t callbackCount_{};
  std::uint32_t minCallbackFrames_{std::numeric_limits<std::uint32_t>::max()}, maxCallbackFrames_{};

  // Decoded audio, replaced only while the audio thread is standing down.
  AudioBuffer music_;
  std::string musicKey_;
  std::array<AudioBuffer, kSoundEffectBankCount> banks_;
  std::unordered_map<std::string, std::shared_ptr<AudioBuffer>> customBanks_;
  std::mutex customMutex_;

  // Provenance of each bank, read by diagnostic queries from any thread.
  std::array<SoundEffectStatus, kSoundEffectBankCount> effectStatus_;
  std::mutex effectStatusMutex_;
  // Key of the currently installed hit-sound bank set. Loading the same set again is a no-op,
  // which lets a background warm-up and the first run share one decode.
  std::mutex soundEffectsMutex_;
  std::string soundEffectsKey_;
  bool soundEffectsLoaded_{false};

  // Effect-bank prefetch: the decode runs on its own worker while a loading screen is up,
  // and loadSoundEffects then installs the finished set without reading the files again.
  std::mutex effectPrefetchMutex_;
  std::thread effectPrefetchThread_;
  std::atomic<bool> effectPrefetchRunning_{false};
  std::string effectPrefetchKey_;
  std::string prefetchedEffectsKey_;
  SoundEffectSet prefetchedEffects_;

  // Owned by the audio thread.
  mixer::EffectVoices voices_;
  std::array<float, kPeriodFrames * kOutputChannels> integerMix_{};
  LowPassFilter lowPass_;

  double mixPosition_{};
  std::uint64_t mixGeneration_{};
  std::atomic<std::uint64_t> generatedOutputFrames_{0};

  std::atomic<float> playbackSpeed_{1.0F};
  std::atomic<float> musicVolume_{1.0F};
  std::atomic<float> sfxVolume_{1.0F};
  std::atomic<bool> musicLooping_{false};
  std::atomic<bool> lowPassEnabled_{false};
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() = default;
AudioEngine::AudioEngine(AudioEngine&&) noexcept = default;
AudioEngine& AudioEngine::operator=(AudioEngine&&) noexcept = default;

bool AudioEngine::initialize() {
  OutputPreparation::Ticket ticket;
  {
    std::lock_guard lock(impl_->outputWorkerMutex_);
    if (impl_->suspended_.load(std::memory_order_acquire)) return false;
    const auto work = impl_->outputRequests_.current();
    if (work.owner) {
      const auto state = playbackOutputState(work.owner);
      if (work.owner != impl_->standaloneOutput_ || state != OutputPreparation::State::Failed) {
        return state == OutputPreparation::State::Ready;
      }
    }
    ticket = impl_->standaloneOutput_ = impl_->requestOutputLocked(false, false);
  }
  return preparePlaybackOutput(ticket) != 0;
}

OutputPreparation::Ticket AudioEngine::requestPlaybackOutputPreparation(bool liveHits) {
  std::lock_guard lock(impl_->outputWorkerMutex_);
  return impl_->requestOutputLocked(liveHits, true);
}

std::uint32_t AudioEngine::preparePlaybackOutput(OutputPreparation::Ticket ticket) {
  return impl_->outputRequests_.wait(ticket);
}

OutputPreparation::State AudioEngine::playbackOutputState(OutputPreparation::Ticket ticket) const {
  return impl_->outputRequests_.state(ticket);
}

void AudioEngine::bindLiveHitBanks(const game::Chart& chart) {
  std::lock_guard lock(impl_->customMutex_);
  auto& banks = impl_->noteBanks_;
  banks.resize(chart.allNotesSorted.size());
  for (std::size_t i = 0; i < banks.size(); ++i) {
    const auto* note = chart.allNotesSorted[i];
    banks[i] = note ? impl_->bankFor(soundEffectBankFor(note->type)) : nullptr;
    if (note && !note->hitSound.empty()) {
      const auto custom = impl_->customBanks_.find(note->hitSound);
      if (custom != impl_->customBanks_.end()) banks[i] = custom->second.get();
    }
  }
}

#if defined(__ANDROID__)
void AudioEngine::setHitPcmProbePath(std::filesystem::path path) {
  std::lock_guard lock(impl_->deviceMutex_);
  impl_->hitPcmProbePath_ = std::move(path);
}
#endif

void AudioEngine::releasePlaybackOutput(OutputPreparation::Ticket ticket) {
  impl_->outputRequests_.release(ticket);
}

void AudioEngine::shutdown() {
  impl_->endOutputWorker();
  // Stop the prefetch worker before the buffers it can touch are cleared.
  {
    std::thread prefetch;
    {
      std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
      prefetch = std::move(impl_->effectPrefetchThread_);
    }
    if (prefetch.joinable()) prefetch.join();
  }
  impl_->playing_.store(false, std::memory_order_release);
  impl_->paused_.store(true, std::memory_order_release);
  // The joined output worker has quiesced the callback before PCM is released.
  impl_->noteBanks_.clear();
  impl_->music_.clear();
  impl_->musicDurationSec_.store(0.0, std::memory_order_release);
  impl_->musicKey_.clear();
  for (auto& bank : impl_->banks_) bank.clear();
  impl_->customBanks_.clear();
  {
    std::lock_guard<std::mutex> lock{impl_->effectStatusMutex_};
    impl_->effectStatus_.fill(SoundEffectStatus{});
  }
  impl_->flushVoices();
  impl_->queue_.clear();
  {
    std::lock_guard<std::mutex> lock{impl_->soundEffectsMutex_};
    impl_->soundEffectsLoaded_ = false;
    impl_->soundEffectsKey_.clear();
  }
  impl_->liveBatches_.clear();
  impl_->seekTo(0.0);
}

void AudioEngine::beginSoundEffectPrefetch(const std::filesystem::path& assetRoot,
    const std::filesystem::path& skinDirectory) {
  const std::string key = platform::pathToUtf8(assetRoot) + "|" + platform::pathToUtf8(skinDirectory);
  {
    std::lock_guard<std::mutex> lock{impl_->soundEffectsMutex_};
    if (impl_->soundEffectsLoaded_ && impl_->soundEffectsKey_ == key) return;
  }
  std::thread previous;
  {
    std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
    // A finished prefetch for the same key is as good as a running one: the load will take
    // it from prefetchedEffects_ without reading the files again.
    if ((impl_->effectPrefetchRunning_.load(std::memory_order_acquire)
            && impl_->effectPrefetchKey_ == key)
        || impl_->prefetchedEffectsKey_ == key) {
      return;
    }
    // A worker for another skin is still decoding. Let it finish and start this one on a
    // later poll instead of joining it on the frame that asked; the waiting is what the
    // loading panel is for.
    if (impl_->effectPrefetchRunning_.load(std::memory_order_acquire)) return;
    previous = std::move(impl_->effectPrefetchThread_);
  }
  // A worker for another key (the player changed skins) is collected outside the lock; the
  // prefetch only ever runs on the loading screen's frames.
  if (previous.joinable()) previous.join();
  {
    std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
    impl_->effectPrefetchKey_ = key;
    impl_->prefetchedEffectsKey_.clear();
    impl_->effectPrefetchRunning_.store(true, std::memory_order_release);
    try {
      impl_->effectPrefetchThread_ = std::thread([this, assetRoot, skinDirectory, key] {
        SoundEffectSet resolved;
        const auto started = std::chrono::steady_clock::now();
        try {
          resolved = resolveSoundEffects(assetRoot, skinDirectory, 0);
        } catch (const std::exception& error) {
          logAudio("[audio] effect prefetch failed: %s\n", error.what());
        } catch (...) {
          logAudio("[audio] effect prefetch failed\n");
        }
        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();
        logAudio("[audio] effect bank prefetched offline in %.1f ms (skin %s, loaded=%d)\n",
            elapsedMs, platform::pathToUtf8(skinDirectory.filename()).c_str(), resolved.anyLoaded() ? 1 : 0);
        std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
        if (impl_->effectPrefetchKey_ == key) {
          impl_->prefetchedEffects_ = std::move(resolved);
          impl_->prefetchedEffectsKey_ = key;
        }
        impl_->effectPrefetchRunning_.store(false, std::memory_order_release);
      });
    } catch (...) {
      impl_->effectPrefetchRunning_.store(false, std::memory_order_release);
      throw;
    }
  }
}

bool AudioEngine::soundEffectsPrefetchDone() const {
  return !impl_->effectPrefetchRunning_.load(std::memory_order_acquire);
}

bool AudioEngine::loadSoundEffects(const std::filesystem::path& assetRoot,
    const std::filesystem::path& skinDirectory) {
  const std::string key = platform::pathToUtf8(assetRoot) + "|" + platform::pathToUtf8(skinDirectory);
  {
    std::lock_guard<std::mutex> keyLock{impl_->soundEffectsMutex_};
    if (impl_->soundEffectsLoaded_ && impl_->soundEffectsKey_ == key) return true;
  }
  // The loading screen waits for the prefetch, so this join only collects a finished worker;
  // a run that starts without one still takes the synchronous path below.
  {
    std::thread prefetch;
    {
      std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
      prefetch = std::move(impl_->effectPrefetchThread_);
    }
    if (prefetch.joinable()) prefetch.join();
  }
  SoundEffectSet resolved;
  bool havePrefetched = false;
  {
    std::lock_guard<std::mutex> lock{impl_->effectPrefetchMutex_};
    if (impl_->prefetchedEffectsKey_ == key && impl_->prefetchedEffects_.anyLoaded()) {
      resolved = std::move(impl_->prefetchedEffects_);
      impl_->prefetchedEffectsKey_.clear();
      havePrefetched = true;
    }
  }
  if (!initialize()) return false;
  if (!havePrefetched) {
    const auto rate = impl_->sampleRate_.load(std::memory_order_acquire);
    resolved = resolveSoundEffects(assetRoot, skinDirectory, rate);
  }
  const bool loaded = resolved.anyLoaded();
  const auto rate = impl_->sampleRate_.load(std::memory_order_acquire);
  for (auto& bank : resolved.banks) bank.resample(rate);

  {
    std::lock_guard<std::mutex> keyLock{impl_->soundEffectsMutex_};
    if (impl_->soundEffectsLoaded_ && impl_->soundEffectsKey_ == key) return true;
    // The whole bank set is swapped inside one window: every call replaces the previous skin
    // completely, and the audio thread never sees a bank from two different loads.
    Impl::ExclusiveScope scope{*impl_};
    for (auto& bank : resolved.banks) bank.resample(impl_->sampleRate_.load());
    impl_->banks_ = std::move(resolved.banks);
    std::lock_guard<std::mutex> lock{impl_->effectStatusMutex_};
    impl_->effectStatus_ = std::move(resolved.status);
    if (loaded) {
      impl_->soundEffectsKey_ = key;
      impl_->soundEffectsLoaded_ = true;
    }
  }
  return loaded;
}

void AudioEngine::installHitSounds(
    std::vector<std::pair<std::string, AudioBuffer>> buffers) {
  if (buffers.empty() || !initialize()) return;
  const auto rate = impl_->sampleRate_.load(std::memory_order_acquire);
  for (auto& entry : buffers) entry.second.resample(rate);
  // One exclusive window for the whole set; the frame that installs them does no decoding.
  Impl::ExclusiveScope scope{*impl_};
  std::lock_guard<std::mutex> lock{impl_->customMutex_};
  for (auto& entry : buffers) {
    if (entry.first.empty() || entry.second.empty() || impl_->customBanks_.contains(entry.first)) continue;
    entry.second.resample(impl_->sampleRate_.load());
    impl_->customBanks_.emplace(entry.first, std::make_shared<AudioBuffer>(std::move(entry.second)));
  }
}

bool AudioEngine::loadHitSound(const std::filesystem::path& path) {
  if (path.empty() || !initialize()) return false;
  const auto utf8 = path.generic_u8string();
  const std::string key(utf8.begin(), utf8.end());
  {
    std::lock_guard lock(impl_->customMutex_);
    if (impl_->customBanks_.contains(key)) return true;
  }
  const auto rate = impl_->sampleRate_.load(std::memory_order_acquire);
  auto decoded = Decoder::decodeFile(path, rate);
  if (decoded.empty()) return false;
  {
    Impl::ExclusiveScope scope{*impl_};
    std::lock_guard<std::mutex> lock{impl_->customMutex_};
    decoded.resample(impl_->sampleRate_.load());
    impl_->customBanks_.try_emplace(key, std::make_shared<AudioBuffer>(std::move(decoded)));
  }
  return true;
}

bool AudioEngine::hasMusicFile(const std::filesystem::path& path) const {
  const auto key = musicFileKey(path);
  std::lock_guard<std::mutex> lock{impl_->stateMutex_};
  return !key.empty() && impl_->musicKey_ == key && !impl_->music_.empty()
      && impl_->music_.sampleRate() == impl_->sampleRate_.load();
}

bool AudioEngine::loadMusic(const std::filesystem::path& path) {
  if (!initialize()) return false;
  if (hasMusicFile(path)) {
    restartPaused();
    return true;
  }

  const auto rate = impl_->sampleRate_.load(std::memory_order_acquire);
  return installDecodedMusic(Decoder::decodeFile(path, rate), path);
}

bool AudioEngine::installDecodedMusic(AudioBuffer decoded, const std::filesystem::path& source) {
  if (!initialize()) return false;
  if (decoded.empty()) return false;
  decoded.resample(impl_->sampleRate_.load(std::memory_order_acquire));

  impl_->paused_.store(true, std::memory_order_release);
  Impl::ExclusiveScope scope{*impl_};
  std::lock_guard state(impl_->stateMutex_);
  decoded.resample(impl_->sampleRate_.load());
  impl_->music_ = std::move(decoded);
  impl_->musicKey_ = musicFileKey(source);
  impl_->musicDurationSec_.store(impl_->music_.durationSeconds(), std::memory_order_release);
  impl_->musicLooping_.store(false, std::memory_order_release);
  impl_->seekTo(0.0);
  return true;
}

void AudioEngine::play() {
  if (impl_->suspended_.load(std::memory_order_acquire)) return;
  impl_->playing_.store(true, std::memory_order_release);
  impl_->paused_.store(false, std::memory_order_release);
  impl_->requestStart();
}

void AudioEngine::pause() {
  // The mixer already outputs silence while paused, so the device itself can stay alive.
  // Stopping it here would force a full device rebuild on the next play().
  if (!impl_->paused_.exchange(true, std::memory_order_acq_rel)) {
    impl_->soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
  }
}

void AudioEngine::stop() {
  impl_->playing_.store(false, std::memory_order_release);
  impl_->paused_.store(true, std::memory_order_release);
  impl_->seekTo(0.0);
}

void AudioEngine::suspend() {
  std::lock_guard lock(impl_->outputWorkerMutex_);
  if (impl_->suspended_.exchange(true, std::memory_order_acq_rel)) return;
  impl_->soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
  impl_->outputRequests_.refresh(impl_->outputRequests_.current().owner);
}

void AudioEngine::resume() {
  std::lock_guard lock(impl_->outputWorkerMutex_);
  if (!impl_->suspended_.exchange(false, std::memory_order_acq_rel)) return;
  impl_->outputRequests_.refresh(impl_->outputRequests_.current().owner);
}

void AudioEngine::invalidateOutputDevice() {
  std::lock_guard lock(impl_->outputWorkerMutex_);
  impl_->paused_.store(true, std::memory_order_release);
  impl_->playing_.store(false, std::memory_order_release);
  impl_->soundEpoch_.fetch_add(1, std::memory_order_acq_rel);
  impl_->outputRequests_.setStart(impl_->outputRequests_.current().owner, false, true);
}

void AudioEngine::seek(double second) { impl_->seekTo(second); }

void AudioEngine::restart() {
  impl_->seekTo(0.0);
  play();
}

void AudioEngine::restartPaused() {
  impl_->paused_.store(true, std::memory_order_release);
  impl_->playing_.store(true, std::memory_order_release);
  impl_->seekTo(0.0);
}

void AudioEngine::setVolume(float volume) { setMusicVolume(volume); }

void AudioEngine::setSoundEffectVolume(float volume) { setSfxVolume(volume); }

void AudioEngine::setMusicVolume(float volume) {
  impl_->musicVolume_.store(mixer::clampGain(volume), std::memory_order_release);
}

void AudioEngine::setSfxVolume(float volume) {
  impl_->sfxVolume_.store(mixer::clampGain(volume), std::memory_order_release);
}

void AudioEngine::setPlaybackSpeed(float speed) {
  impl_->playbackSpeed_.store(mixer::clampSpeed(speed), std::memory_order_release);
}

float AudioEngine::playbackSpeed() const {
  return impl_->playbackSpeed_.load(std::memory_order_acquire);
}

void AudioEngine::setMusicLooping(bool looping) {
  impl_->musicLooping_.store(looping, std::memory_order_release);
}

void AudioEngine::setLowPassEnabled(bool enabled) {
  impl_->lowPassEnabled_.store(enabled, std::memory_order_release);
}

void AudioEngine::triggerSoundEffect(int noteType) { triggerSoundEffect(noteType, -1); }

void AudioEngine::triggerSoundEffect(int noteType, const std::string& hitSound) {
  if (hitSound.empty()) return triggerSoundEffect(noteType);
  const auto epoch = soundEpoch();
  if (!impl_->acceptsEffects()) return;
  std::lock_guard lock(impl_->customMutex_);
  const auto found = impl_->customBanks_.find(hitSound);
  impl_->queueEffect(found == impl_->customBanks_.end()
      ? impl_->bankFor(soundEffectBankFor(noteType)) : found->second.get(), epoch);
}

void AudioEngine::triggerSoundEffect(int noteType, int noteIndex) {
  const auto epoch = soundEpoch();
  if (impl_->acceptsEffects()) impl_->queueEffect(impl_->noteBank(noteType, noteIndex), epoch);
}

void AudioEngine::triggerLiveHits(std::span<const game::HitSoundEvent> hits) {
  const auto epoch = soundEpoch();
  if (hits.empty() || !impl_->acceptsEffects()
      || !(impl_->sfxVolume_.load(std::memory_order_relaxed) > 0)) return;
  const auto submitted = impl_->effectTimestamp();
  const bool admitted = impl_->liveBatches_.fill([&](LiveHitBatch& batch) {
    batch.epoch = epoch;
    batch.serial = submitted ? ++impl_->nextLiveBatch_ : 0;
    batch.submittedNs = submitted;
    for (const auto& hit : hits) {
      if (batch.count == batch.hits.size()) {
        impl_->truncatedChords_.fetch_add(1, std::memory_order_relaxed);
        break;
      }
      batch.add(impl_->noteBank(hit.type, hit.noteIndex), hit.noteIndex);
    }
  });
  if (!admitted) impl_->droppedBatches_.fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t AudioEngine::soundEpoch() const noexcept {
  return impl_->soundEpoch_.load(std::memory_order_acquire);
}

bool AudioEngine::scheduleSoundEffect(int noteType, const std::string& hitSound, double musicSec,
    std::uint64_t epoch) {
  if (hitSound.empty()) return scheduleSoundEffect(noteType, -1, musicSec, epoch);
  if (epoch != soundEpoch() || !impl_->acceptsEffects()) return false;
  std::lock_guard lock(impl_->customMutex_);
  const auto found = impl_->customBanks_.find(hitSound);
  const auto* bank = found == impl_->customBanks_.end()
      ? impl_->bankFor(soundEffectBankFor(noteType)) : found->second.get();
  return impl_->scheduleEffect(bank, musicSec, epoch);
}

bool AudioEngine::scheduleSoundEffect(int noteType, int noteIndex, double musicSec, std::uint64_t epoch) {
  if (epoch != soundEpoch() || !impl_->acceptsEffects()) return false;
  return impl_->scheduleEffect(impl_->noteBank(noteType, noteIndex), musicSec, epoch);
}

void AudioEngine::setTimingDiagnostics(bool enabled) {
  impl_->timingDiagnostics_.store(enabled, std::memory_order_release);
}

void AudioEngine::drainTimingDiagnostics() {
  if (impl_->timingDiagnostics_.load(std::memory_order_relaxed)) impl_->drainTimingDiagnostics();
}

SoundEffectSource AudioEngine::soundEffectSource(int noteType) const {
  const auto slot = static_cast<std::size_t>(soundEffectBankFor(noteType));
  std::lock_guard<std::mutex> lock{impl_->effectStatusMutex_};
  return impl_->effectStatus_[slot].source;
}

std::string AudioEngine::soundEffectSourceLabel(int noteType) const {
  const auto slot = static_cast<std::size_t>(soundEffectBankFor(noteType));
  std::lock_guard<std::mutex> lock{impl_->effectStatusMutex_};
  const auto& label = impl_->effectStatus_[slot].label;
  return label.empty() ? "none" : label;
}

std::string AudioEngine::soundEffectSourcesLabel() const {
  std::lock_guard<std::mutex> lock{impl_->effectStatusMutex_};
  const auto& status = impl_->effectStatus_;
  const auto name = [&status](int noteType) {
    const auto& text = status[static_cast<std::size_t>(noteType)].label;
    return text.empty() ? std::string{"none"} : text;
  };
  return "tap=" + name(game::NOTE_TAP) + " drag=" + name(game::NOTE_DRAG)
      + " flick=" + name(game::NOTE_FLICK);
}

double AudioEngine::cursorSeconds() const { return impl_->playheadSeconds(); }

double AudioEngine::getPlayheadSeconds() const { return impl_->playheadSeconds(); }

AudioEngine::PlaybackPosition AudioEngine::playbackPosition() const { return impl_->playbackPosition(); }

double AudioEngine::getMusicDurationSeconds() const {
  return impl_->musicDurationSec_.load(std::memory_order_acquire);
}

bool AudioEngine::isPlaying() const {
  return impl_->playing_.load(std::memory_order_acquire)
      && !impl_->paused_.load(std::memory_order_acquire)
      && !impl_->suspended_.load(std::memory_order_acquire);
}

bool AudioEngine::isSuspended() const { return impl_->suspended_.load(std::memory_order_acquire); }

bool AudioEngine::hasMusic() const {
  std::lock_guard state(impl_->stateMutex_);
  return !impl_->music_.empty();
}

bool AudioEngine::musicLooping() const {
  return impl_->musicLooping_.load(std::memory_order_acquire);
}

std::uint32_t AudioEngine::outputSampleRate() const {
  return impl_->deviceOpen_.load(std::memory_order_acquire) ? impl_->sampleRate_.load() : 0U;
}

std::uint32_t AudioEngine::outputPeriodFrames() const {
  return impl_->periodFrames_.load(std::memory_order_acquire);
}

std::uint32_t AudioEngine::outputPeriodCount() const {
  return impl_->periodCount_.load(std::memory_order_acquire);
}

double AudioEngine::outputLatencySeconds() const {
  const auto clock = impl_->outputClock_.read();
  return clock.rate ? clock.bufferFrames / clock.rate : 0.0;
}

std::string AudioEngine::outputPathLabel() const {
  const auto backend = impl_->outputBackend_.load(std::memory_order_acquire);
  if (backend < 0) return "none";
  std::string label = ma_get_backend_name(static_cast<ma_backend>(backend));
#if defined(__ANDROID__)
  if (impl_->outputUsesAaudio_.load(std::memory_order_acquire)) {
    const auto sharing = impl_->outputSharingMode_.load(std::memory_order_acquire);
    const auto performance = impl_->outputPerformanceMode_.load(std::memory_order_acquire);
    label += sharing == AAUDIO_SHARING_MODE_SHARED ? " shared" : " exclusive/unknown";
    switch (performance) {
      case AAUDIO_PERFORMANCE_MODE_LOW_LATENCY: label += " low-latency"; break;
      case AAUDIO_PERFORMANCE_MODE_POWER_SAVING: label += " power-saving"; break;
      case AAUDIO_PERFORMANCE_MODE_NONE: label += " performance=none"; break;
      default: label += " performance=" + std::to_string(performance); break;
    }
    label += " route=" + std::to_string(impl_->outputDeviceId_.load(std::memory_order_acquire));
    const auto spatialization = impl_->outputSpatialization_.load(std::memory_order_acquire);
    if (spatialization == 2) label += " spatialization=never";
    else if (spatialization == 1) label += " spatialization=auto";
    else label += " spatialization=unknown";
    label += impl_->anchorReady_.load(std::memory_order_acquire)
        ? " anchor=ready" : " anchor=unavailable";
  }
#endif
  return label;
}

std::uint32_t AudioEngine::voiceCapacity() noexcept { return mixer::EffectVoices::kCapacity; }

} // namespace rechigros::audio
