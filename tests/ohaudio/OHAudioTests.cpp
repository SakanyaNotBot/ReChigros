#include "OHAudioBackend.hpp"
#include <ohaudio/native_audiostreambuilder.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {
void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}
} // namespace

struct StreamConfig {
  int32_t rate{}, channels{}, period{};
  OH_AudioStream_SampleFormat format{};
  OH_AudioStream_LatencyMode mode{};
  OH_AudioStream_EncodingType encoding{};
  OH_AudioStream_Usage usage{};
  OH_AudioRenderer_OnWriteDataCallback write{};
  OH_AudioRenderer_OnInterruptCallback interrupt{};
  OH_AudioRenderer_OnErrorCallback error{};
  OH_AudioRenderer_OutputDeviceChangeCallback changed{};
  void* user{};
};
struct OH_AudioStreamBuilder { StreamConfig config; int setters{}; };
struct OH_AudioRenderer { StreamConfig config; bool running{}; };
struct OH_AudioSessionManager {};

namespace mock {
struct Options {
  bool rejectFast{}, rejectFloat{}, rejectPeriod{};
  bool failCreate{}, failGenerate{}, partialRenderer{}, failQuery{}, failStart{}, notRunning{};
  bool failSession{}, failScene{}, failActivation{}, failStop{};
  int failSetter{};
  int32_t rate{44100}, channels{2}, period{192};
} options;
int builders{}, renderers{}, releases{}, activations{}, deactivations{};
bool sessionActive{};
OH_AudioSessionManager session;
OH_AudioRenderer* latest{};
std::vector<StreamConfig> attempts;
std::atomic<bool> stopEntered{false};

void reset() {
  require(builders == 0 && renderers == 0 && !sessionActive, "native objects and sessions released");
  options = {};
  releases = activations = deactivations = 0;
  latest = nullptr;
  attempts.clear();
  stopEntered.store(false);
}
OH_AudioStream_Result configure(OH_AudioStreamBuilder* builder) {
  return ++builder->setters == options.failSetter ? AUDIOSTREAM_ERROR_SYSTEM : AUDIOSTREAM_SUCCESS;
}
std::vector<unsigned char> render(OH_AudioRenderer* renderer, int32_t byteCount) {
  constexpr std::uint64_t guard = 0xA5A5A5A5A5A5A5A5ULL;
  std::vector<std::uint64_t> storage((static_cast<std::size_t>(byteCount) + 7) / 8 + 2, guard);
  auto* data = reinterpret_cast<unsigned char*>(storage.data() + 1);
  require(renderer->config.write(renderer, renderer->config.user, data, byteCount)
      == AUDIO_DATA_CALLBACK_RESULT_VALID, "valid native write callback");
  require(storage.front() == guard, "write preserves leading guard");
  auto* end = reinterpret_cast<unsigned char*>(storage.data() + storage.size());
  require(std::all_of(data + byteCount, end, [](auto value) { return value == 0xA5; }),
      "write preserves trailing guard");
  return {data, data + byteCount};
}
void hint(OH_AudioRenderer* renderer, OH_AudioInterrupt_Hint value) {
  renderer->config.interrupt(renderer, renderer->config.user, AUDIOSTREAM_INTERRUPT_FORCE, value);
}
} // namespace mock

extern "C" {
OH_AudioStream_Result OH_AudioStreamBuilder_Create(OH_AudioStreamBuilder** out, OH_AudioStream_Type type) {
  require(type == AUDIOSTREAM_TYPE_RENDERER, "playback renderer requested");
  *out = nullptr;
  if (mock::options.failCreate) return AUDIOSTREAM_ERROR_SYSTEM;
  *out = new OH_AudioStreamBuilder{};
  ++mock::builders;
  return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_Destroy(OH_AudioStreamBuilder* builder) {
  delete builder;
  --mock::builders;
  return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetSamplingRate(OH_AudioStreamBuilder* b, int32_t value) {
  b->config.rate = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetChannelCount(OH_AudioStreamBuilder* b, int32_t value) {
  b->config.channels = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetSampleFormat(OH_AudioStreamBuilder* b, OH_AudioStream_SampleFormat value) {
  b->config.format = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetEncodingType(OH_AudioStreamBuilder* b, OH_AudioStream_EncodingType value) {
  b->config.encoding = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetLatencyMode(OH_AudioStreamBuilder* b, OH_AudioStream_LatencyMode value) {
  b->config.mode = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererInfo(OH_AudioStreamBuilder* b, OH_AudioStream_Usage value) {
  b->config.usage = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetFrameSizeInCallback(OH_AudioStreamBuilder* b, int32_t value) {
  b->config.period = value; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererWriteDataCallback(OH_AudioStreamBuilder* b, OH_AudioRenderer_OnWriteDataCallback callback, void* user) {
  b->config.write = callback; b->config.user = user; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererInterruptCallback(OH_AudioStreamBuilder* b, OH_AudioRenderer_OnInterruptCallback callback, void* user) {
  require(user == b->config.user, "interrupt callback owns the same stream");
  b->config.interrupt = callback; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererErrorCallback(OH_AudioStreamBuilder* b, OH_AudioRenderer_OnErrorCallback callback, void* user) {
  require(user == b->config.user, "error callback owns the same stream");
  b->config.error = callback; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback(OH_AudioStreamBuilder* b, OH_AudioRenderer_OutputDeviceChangeCallback callback, void* user) {
  require(user == b->config.user, "route callback owns the same stream");
  b->config.changed = callback; return mock::configure(b);
}
OH_AudioStream_Result OH_AudioStreamBuilder_GenerateRenderer(OH_AudioStreamBuilder* b, OH_AudioRenderer** out) {
  mock::attempts.push_back(b->config);
  *out = nullptr;
  if ((mock::options.rejectFast && b->config.mode == AUDIOSTREAM_LATENCY_MODE_FAST)
      || (mock::options.rejectFloat && b->config.format == AUDIOSTREAM_SAMPLE_F32LE)
      || (mock::options.rejectPeriod && b->config.period != 0)) return AUDIOSTREAM_ERROR_INVALID_PARAM;
  if (!mock::options.failGenerate || mock::options.partialRenderer) {
    *out = new OH_AudioRenderer{b->config};
    ++mock::renderers;
    mock::latest = *out;
  }
  return mock::options.failGenerate ? AUDIOSTREAM_ERROR_SYSTEM : AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetSamplingRate(OH_AudioRenderer*, int32_t* value) {
  *value = mock::options.rate;
  return mock::options.failQuery ? AUDIOSTREAM_ERROR_SYSTEM : AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetChannelCount(OH_AudioRenderer*, int32_t* value) {
  *value = mock::options.channels; return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetSampleFormat(OH_AudioRenderer* r, OH_AudioStream_SampleFormat* value) {
  *value = r->config.format; return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetFrameSizeInCallback(OH_AudioRenderer*, int32_t* value) {
  *value = mock::options.period; return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetLatencyMode(OH_AudioRenderer* r, OH_AudioStream_LatencyMode* value) {
  *value = r->config.mode; return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetCurrentState(OH_AudioRenderer* r, OH_AudioStream_State* value) {
  *value = r->running ? AUDIOSTREAM_STATE_RUNNING : AUDIOSTREAM_STATE_PREPARED;
  return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_Start(OH_AudioRenderer* r) {
  require(mock::sessionActive, "audio session activated before playback");
  if (mock::options.failStart) return AUDIOSTREAM_ERROR_SYSTEM;
  r->running = !mock::options.notRunning;
  return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_Stop(OH_AudioRenderer* r) {
  mock::stopEntered.store(true, std::memory_order_release);
  if (mock::options.failStop) return AUDIOSTREAM_ERROR_SYSTEM;
  r->running = false; return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_Release(OH_AudioRenderer* r) {
  if (mock::latest == r) mock::latest = nullptr;
  delete r;
  --mock::renderers;
  ++mock::releases;
  return AUDIOSTREAM_SUCCESS;
}
OH_AudioCommon_Result OH_AudioManager_GetAudioSessionManager(OH_AudioSessionManager** out) {
  *out = &mock::session;
  return mock::options.failSession ? AUDIOCOMMON_RESULT_ERROR_SYSTEM : AUDIOCOMMON_RESULT_SUCCESS;
}
bool OH_AudioSessionManager_IsAudioSessionActivated(OH_AudioSessionManager*) { return mock::sessionActive; }
OH_AudioCommon_Result OH_AudioSessionManager_SetScene(OH_AudioSessionManager*, OH_AudioSession_Scene scene) {
  require(scene == AUDIO_SESSION_SCENE_MEDIA, "media audio session");
  return mock::options.failScene ? AUDIOCOMMON_RESULT_ERROR_SYSTEM : AUDIOCOMMON_RESULT_SUCCESS;
}
OH_AudioCommon_Result OH_AudioSessionManager_ActivateAudioSession(OH_AudioSessionManager*, const OH_AudioSession_Strategy* strategy) {
  require(strategy->concurrencyMode == CONCURRENCY_PAUSE_OTHERS, "game audio focus policy");
  if (mock::options.failActivation) return AUDIOCOMMON_RESULT_ERROR_SYSTEM;
  mock::sessionActive = true;
  ++mock::activations;
  return AUDIOCOMMON_RESULT_SUCCESS;
}
OH_AudioCommon_Result OH_AudioSessionManager_DeactivateAudioSession(OH_AudioSessionManager*) {
  mock::sessionActive = false;
  ++mock::deactivations;
  return AUDIOCOMMON_RESULT_SUCCESS;
}
} // extern "C"

namespace {
using namespace std::chrono_literals;
using rechigros::audio::detail::OHAudioDevice;
using rechigros::audio::detail::dispatchOHAudioNotifications;

struct Client {
  std::atomic<unsigned> frames{0};
  std::mutex mutex;
  std::condition_variable ready;
  bool block{}, entered{}, proceed{};
  std::vector<ma_device_notification_type> notifications;
};
void mix(ma_device* device, void* output, const void*, ma_uint32 frames) {
  auto& client = *static_cast<Client*>(device->pUserData);
  {
    std::unique_lock<std::mutex> lock{client.mutex};
    if (client.block) {
      client.entered = true;
      client.ready.notify_all();
      client.ready.wait(lock, [&] { return client.proceed; });
    }
  }
  auto* samples = static_cast<float*>(output);
  for (ma_uint32 i = 0; i < frames; ++i) {
    samples[2 * i] = 0.25F;
    samples[2 * i + 1] = -0.5F;
  }
  client.frames.fetch_add(frames);
}
void notify(const ma_device_notification* notification) {
  static_cast<Client*>(notification->pDevice->pUserData)->notifications.push_back(notification->type);
}
struct Fixture {
  ma_context context{};
  OHAudioDevice output;
  Client client;
  bool opened{};
  Fixture() {
    auto config = ma_context_config_init();
    config.custom.onContextInit = &rechigros::audio::detail::initializeOHAudioBackend;
    const ma_backend backend = ma_backend_custom;
    require(ma_context_init(&backend, 1, &config, &context) == MA_SUCCESS, "custom context opens");
  }
  ~Fixture() {
    if (opened) ma_device_uninit(&output.device);
    ma_context_uninit(&context);
  }
  ma_result open(ma_performance_profile profile = ma_performance_profile_low_latency) {
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.periodSizeInFrames = 128;
    config.performanceProfile = profile;
    config.dataCallback = &mix;
    config.notificationCallback = &notify;
    config.noFixedSizedCallback = MA_TRUE;
    config.noClip = MA_TRUE;
    config.pUserData = &client;
    const auto result = ma_device_init(&context, &config, &output.device);
    opened = result == MA_SUCCESS;
    return result;
  }
  void start() {
    require(open() == MA_SUCCESS, "device opens");
    require(ma_device_start(&output.device) == MA_SUCCESS, "device starts");
  }
};
bool silent(const std::vector<unsigned char>& bytes) {
  return std::all_of(bytes.begin(), bytes.end(), [](auto value) { return value == 0; });
}
float sample(const std::vector<unsigned char>& bytes, std::size_t index) {
  float value;
  std::memcpy(&value, bytes.data() + index * sizeof(float), sizeof(float));
  return value;
}

void negotiatedOutput() {
  Fixture test;
  require(test.open() == MA_SUCCESS, "float device opens");
  require(test.output.device.sampleRate == 44100
      && test.output.device.playback.internalPeriodSizeInFrames == 192, "uses negotiated rate and period");
  require(mock::latest->config.usage == AUDIOSTREAM_USAGE_GAME
      && mock::latest->config.mode == AUDIOSTREAM_LATENCY_MODE_FAST, "game low latency selected");
  require(silent(mock::render(mock::latest, 56)), "unstarted device emits silence");
  require(ma_device_start(&test.output.device) == MA_SUCCESS, "float device starts");
  const auto bytes = mock::render(mock::latest, 59);
  require(std::abs(sample(bytes, 0) - 0.25F) < 1e-6F
      && std::abs(sample(bytes, 1) + 0.5F) < 1e-6F, "real miniaudio delivers mixed float data");
  require(test.client.frames == 7 && bytes[56] == 0 && bytes[58] == 0, "partial frame is cleared");
  require(mock::latest->config.write(mock::latest, mock::latest->config.user, nullptr, 8)
      == AUDIO_DATA_CALLBACK_RESULT_INVALID, "invalid buffer rejected");
  require(ma_device_stop(&test.output.device) == MA_SUCCESS, "device stops");
  require(silent(mock::render(mock::latest, 56)), "stopped device emits silence");
  require(!mock::sessionActive, "stop releases owned session");
  require(ma_device_start(&test.output.device) == MA_SUCCESS, "same renderer restarts");
  require(!silent(mock::render(mock::latest, 56)), "restart resumes output");
}
void signed16Fallback() {
  mock::options.rejectFloat = true;
  Fixture test;
  test.start();
  require(test.output.device.playback.internalFormat == ma_format_s16, "S16 fallback negotiated");
  const auto bytes = mock::render(mock::latest, 28);
  std::int16_t left{}, right{};
  std::memcpy(&left, bytes.data(), sizeof(left));
  std::memcpy(&right, bytes.data() + sizeof(left), sizeof(right));
  require(std::abs(left - 8192) <= 2 && std::abs(right + 16384) <= 2, "real miniaudio converts float to S16");
}
void normalFallback() {
  mock::options.rejectFast = mock::options.rejectFloat = mock::options.rejectPeriod = true;
  Fixture test;
  test.start();
  require(mock::attempts.size() == 8 && mock::latest->config.mode == AUDIOSTREAM_LATENCY_MODE_NORMAL
      && mock::latest->config.period == 0, "normal S16 default period remains available");
}
void conservativeOutput() {
  Fixture test;
  require(test.open(ma_performance_profile_conservative) == MA_SUCCESS
      && mock::latest->config.mode == AUDIOSTREAM_LATENCY_MODE_NORMAL, "conservative profile skips fast mode");
}
void initializationFailures() {
  for (int setter = 1; setter <= 11; ++setter) {
    mock::options.failSetter = setter;
    Fixture test;
    const auto result = test.open();
    // The callback-period setter is optional; omitting it still yields a valid renderer.
    require(result == MA_SUCCESS || (mock::builders == 0 && mock::renderers == 0),
        "configuration failure frees every native object");
  }
  mock::options = {};
  for (int failure = 0; failure < 7; ++failure) {
    mock::options = {};
    if (failure == 0) mock::options.failCreate = true;
    if (failure == 1) mock::options.failGenerate = true;
    if (failure == 2) mock::options.failGenerate = mock::options.partialRenderer = true;
    if (failure == 3) mock::options.failQuery = true;
    if (failure == 4) mock::options.rate = 0;
    if (failure == 5) mock::options.channels = 1;
    if (failure == 6) mock::options.period = 0;
    Fixture test;
    require(test.open() != MA_SUCCESS, "invalid native device fails initialization");
    require(mock::builders == 0 && mock::renderers == 0 && !mock::sessionActive,
        "failed initialization leaves no native resources");
  }
}
void startFailures() {
  for (int failure = 0; failure < 5; ++failure) {
    mock::options = {};
    if (failure == 0) mock::options.failSession = true;
    if (failure == 1) mock::options.failScene = true;
    if (failure == 2) mock::options.failActivation = true;
    if (failure == 3) mock::options.failStart = true;
    if (failure == 4) mock::options.notRunning = true;
    Fixture test;
    require(test.open() == MA_SUCCESS, "start failure fixture opens");
    require(ma_device_start(&test.output.device) != MA_SUCCESS && !mock::sessionActive,
        "failed start releases focus and reports failure");
    require(silent(mock::render(mock::latest, 56)), "failed start cannot mix");
    mock::options = {};
    require(ma_device_start(&test.output.device) == MA_SUCCESS, "failed start can be retried");
  }
}
void sharedSession() {
  Fixture first;
  Fixture second;
  first.start();
  second.start();
  require(mock::activations == 1, "devices share the process audio session");
  require(ma_device_stop(&first.output.device) == MA_SUCCESS
      && mock::sessionActive && mock::deactivations == 0, "one device cannot release another's session");
  require(ma_device_stop(&second.output.device) == MA_SUCCESS
      && !mock::sessionActive && mock::deactivations == 1, "last device releases owned session");
}
void borrowedSession() {
  mock::sessionActive = true;
  { Fixture test; test.start(); }
  require(mock::sessionActive && mock::deactivations == 0, "preexisting audio session stays active");
  mock::sessionActive = false;
}
void interrupts() {
  Fixture test;
  test.start();
  auto* renderer = mock::latest;
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_DUCK);
  require(std::abs(sample(mock::render(renderer, 56), 0) - 0.05F) < 1e-6F, "duck attenuates output");
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_UNDUCK);
  require(std::abs(sample(mock::render(renderer, 56), 0) - 0.25F) < 1e-6F, "unduck restores output");
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_MUTE);
  const auto muted = mock::render(renderer, 56);
  for (std::size_t i = 0; i < muted.size() / sizeof(float); ++i) {
    require(sample(muted, i) == 0.0F, "mute silences output");
  }
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_UNMUTE);
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_PAUSE);
  require(silent(mock::render(renderer, 56)), "interruption suspends mixing");
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.back() == ma_device_notification_type_interruption_began,
      "interruption delivered on control thread");
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_RESUME);
  require(silent(mock::render(renderer, 56)), "resume waits for control-thread rebuild");
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.back() == ma_device_notification_type_rerouted,
      "resume requests a negotiated reopen");
}
void coalescedInterrupts() {
  Fixture test;
  test.start();
  auto* renderer = mock::latest;
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_PAUSE);
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_RESUME);
  require(silent(mock::render(renderer, 56)), "coalesced resume cannot reopen mixing");
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.back() == ma_device_notification_type_rerouted,
      "coalesced interruption requests reopen");
}
void rendererErrors() {
  Fixture test;
  test.start();
  auto* renderer = mock::latest;
  const auto count = test.client.notifications.size();
  renderer->config.error(renderer, renderer->config.user, AUDIOSTREAM_ERROR_SYSTEM);
  require(test.client.notifications.size() == count && silent(mock::render(renderer, 56)),
      "error closes mixing before its deferred notification");
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.back() == ma_device_notification_type_rerouted,
      "renderer error requests recovery");
  mock::options.failStop = true;
  require(ma_device_stop(&test.output.device) != MA_SUCCESS, "native stop failure is reported");
}
void deferredEvents() {
  Fixture test;
  test.start();
  auto* renderer = mock::latest;
  const auto before = test.client.notifications.size();
  renderer->config.changed(renderer, renderer->config.user, AUDIOSTREAM_DEVICE_CHANGE_REASON_NEW_DEVICE_AVAILABLE);
  require(test.client.notifications.size() == before, "route callback does not call application");
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.size() == before + 1, "route notification deferred to poll");
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_PAUSE);
  renderer->config.error(renderer, renderer->config.user, AUDIOSTREAM_ERROR_SYSTEM);
  dispatchOHAudioNotifications(test.output);
  require(silent(mock::render(renderer, 56)), "error silences callbacks during interruption");
  mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_RESUME);
  dispatchOHAudioNotifications(test.output);
  require(test.client.notifications.back() == ma_device_notification_type_rerouted, "error retained until resume");
}
enum class ControlOperation { Stop, Interruption, Route };
void callbackQuiescence(ControlOperation operation) {
  const bool interruption = operation == ControlOperation::Interruption;
  const bool stoppingDevice = operation == ControlOperation::Stop;
  Fixture test;
  test.start();
  auto* renderer = mock::latest;
  test.client.block = true;
  auto writing = std::async(std::launch::async, [&] { return mock::render(renderer, 56); });
  {
    std::unique_lock<std::mutex> lock{test.client.mutex};
    require(test.client.ready.wait_for(lock, 2s, [&] { return test.client.entered; }), "mixer entered");
  }
  std::atomic<bool> polling{false};
  if (interruption) mock::hint(renderer, AUDIOSTREAM_INTERRUPT_HINT_PAUSE);
  if (operation == ControlOperation::Route) {
    renderer->config.changed(renderer, renderer->config.user, AUDIOSTREAM_DEVICE_CHANGE_REASON_NEW_DEVICE_AVAILABLE);
  }
  mock::stopEntered.store(false);
  auto stopping = std::async(std::launch::async, [&] {
    polling.store(true, std::memory_order_release);
    if (stoppingDevice) require(ma_device_stop(&test.output.device) == MA_SUCCESS, "concurrent stop succeeds");
    else dispatchOHAudioNotifications(test.output);
  });
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (!(stoppingDevice ? mock::stopEntered.load(std::memory_order_acquire) : polling.load(std::memory_order_acquire))) {
    require(std::chrono::steady_clock::now() < deadline, "control operation entered");
    std::this_thread::yield();
  }
  require(stopping.wait_for(20ms) == std::future_status::timeout, "control waits for active mixer");
  {
    std::lock_guard<std::mutex> lock{test.client.mutex};
    test.client.proceed = true;
  }
  test.client.ready.notify_all();
  require(stopping.wait_for(2s) == std::future_status::ready, "control completes after mixer exits");
  stopping.get();
  writing.get();
  const auto frames = test.client.frames.load();
  require(silent(mock::render(renderer, 56)) && test.client.frames == frames, "no mixing after quiescence");
}
} // namespace

int main() {
  const auto run = [](const char* name, auto function) {
    mock::reset();
    function();
    require(mock::builders == 0 && mock::renderers == 0 && !mock::sessionActive, "test releases native state");
    std::cout << "PASS: " << name << '\n';
  };
  run("negotiated float output and restart", negotiatedOutput);
  run("S16 conversion fallback", signed16Fallback);
  run("normal latency fallback", normalFallback);
  run("conservative profile", conservativeOutput);
  run("initialization failure cleanup", initializationFailures);
  run("session and renderer start failures", startFailures);
  run("process session sharing", sharedSession);
  run("preexisting session ownership", borrowedSession);
  run("interruption recovery", interrupts);
  run("coalesced pause and resume", coalescedInterrupts);
  run("renderer and stop errors", rendererErrors);
  run("deferred route and error events", deferredEvents);
  run("stop waits for callbacks", [] { callbackQuiescence(ControlOperation::Stop); });
  run("interruption waits for callbacks", [] { callbackQuiescence(ControlOperation::Interruption); });
  run("route change waits for callbacks", [] { callbackQuiescence(ControlOperation::Route); });
  return 0;
}
