#include "DevicePlaybackClock.hpp"
#include "rechigros/audio/PlaybackTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <SDL3/SDL_log.h>

#if defined(_WIN32)
#include <audioclient.h>
#elif defined(__ANDROID__)
#include <SLES/OpenSLES.h>
#include <dlfcn.h>
#include <time.h>
#elif defined(__APPLE__)
#include "CoreAudioClock.hpp"
#endif

namespace rechigros::audio {

DevicePlaybackClock::~DevicePlaybackClock() { close(); }

void DevicePlaybackClock::prepareClose() {
#if defined(_WIN32)
  if (clock_ != nullptr) static_cast<IAudioClock*>(clock_)->Release();
  clock_ = nullptr;
#elif defined(__APPLE__)
  detachCoreAudioClock(clock_);
#endif
}

void DevicePlaybackClock::close() {
#if defined(_WIN32)
  if (clock_ != nullptr) static_cast<IAudioClock*>(clock_)->Release();
#elif defined(__ANDROID__)
  if (library_ != nullptr) dlclose(library_);
#elif defined(__APPLE__)
  destroyCoreAudioClock(clock_);
#endif
  clock_ = library_ = nullptr;
  timestamp_ = nullptr;
  written_ = nullptr;
  bufferSize_ = burstSize_ = capacity_ = xruns_ = nullptr;
  setBufferSize_ = nullptr;
  primaryPeriod_ = 0;
  lastBufferPoll_ = 0;
  lastBufferPlaying_ = false;
  bufferTuner_.reset();
  frequency_ = outputOrigin_ = 0;
  nativeOrigin_ = 0;
}

void DevicePlaybackClock::open(const ma_device& device, std::int32_t primaryPeriod) {
  close();
  primaryPeriod_ = primaryPeriod;
#if defined(_WIN32)
  if (device.pContext->backend == ma_backend_wasapi && device.wasapi.pAudioClientPlayback != nullptr) {
    auto* client = static_cast<IAudioClient*>(device.wasapi.pAudioClientPlayback);
    IAudioClock* clock = nullptr;
    if (SUCCEEDED(client->GetService(__uuidof(IAudioClock), reinterpret_cast<void**>(&clock)))) {
      UINT64 frequency = 0;
      if (SUCCEEDED(clock->GetFrequency(&frequency)) && frequency != 0) {
        clock_ = clock;
        frequency_ = frequency;
      } else {
        clock->Release();
      }
    }
  }
#elif defined(__ANDROID__)
  if (device.pContext->backend == ma_backend_aaudio) {
    library_ = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
    if (library_ != nullptr) {
      timestamp_ = reinterpret_cast<Timestamp>(dlsym(library_, "AAudioStream_getTimestamp"));
      written_ = reinterpret_cast<FramesWritten>(dlsym(library_, "AAudioStream_getFramesWritten"));
      bufferSize_ = reinterpret_cast<BufferSize>(dlsym(library_, "AAudioStream_getBufferSizeInFrames"));
      burstSize_ = reinterpret_cast<BufferSize>(dlsym(library_, "AAudioStream_getFramesPerBurst"));
      capacity_ = reinterpret_cast<BufferSize>(dlsym(library_, "AAudioStream_getBufferCapacityInFrames"));
      xruns_ = reinterpret_cast<BufferSize>(dlsym(library_, "AAudioStream_getXRunCount"));
      setBufferSize_ = reinterpret_cast<SetBufferSize>(dlsym(library_, "AAudioStream_setBufferSizeInFrames"));
      maintainBuffer(device);
    }
  }
#elif defined(__APPLE__)
  clock_ = createCoreAudioClock(device);
#else
  (void)device;
#endif
}

void DevicePlaybackClock::start(const ma_device& device, std::uint64_t outputFrame) {
  outputOrigin_ = outputFrame;
  nativeOrigin_ = 0;
#if defined(__ANDROID__)
  if (written_ != nullptr && device.aaudio.pStreamPlayback != nullptr) {
    nativeOrigin_ = std::max<std::int64_t>(0, written_(device.aaudio.pStreamPlayback));
  }
#elif defined(__APPLE__)
  startCoreAudioClock(clock_, outputFrame);
#else
  (void)device;
#endif
}

bool DevicePlaybackClock::outputFrame(const ma_device& device, double& frame) const {
  const double rate = static_cast<double>(device.sampleRate);
#if defined(_WIN32)
  if (clock_ != nullptr && frequency_ != 0) {
    UINT64 position = 0, sampledAt = 0;
    if (SUCCEEDED(static_cast<IAudioClock*>(clock_)->GetPosition(&position, &sampledAt)) && sampledAt != 0) {
      LARGE_INTEGER now{}, frequency{};
      if (QueryPerformanceCounter(&now) && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) {
        const double elapsed = std::max(0.0, static_cast<double>(now.QuadPart)
            / static_cast<double>(frequency.QuadPart) - static_cast<double>(sampledAt) * 1.0e-7);
        frame = static_cast<double>(outputOrigin_)
            + (static_cast<double>(position) / static_cast<double>(frequency_) + elapsed) * rate;
        return std::isfinite(frame);
      }
    }
  }
#elif defined(__ANDROID__)
  if (device.pContext->backend == ma_backend_opensl) {
    const auto player = static_cast<SLPlayItf>(device.opensl.pAudioPlayer);
    SLmillisecond position = SL_TIME_UNKNOWN;
    if (player && (*player)->GetPosition(player, &position) == SL_RESULT_SUCCESS && position != SL_TIME_UNKNOWN) {
      frame = static_cast<double>(outputOrigin_) + position * rate / 1000.0;
      return true;
    }
    return false;
  }
  if (timestamp_ != nullptr && device.aaudio.pStreamPlayback != nullptr) {
    std::int64_t position = 0, sampledAt = 0;
    if (timestamp_(device.aaudio.pStreamPlayback, CLOCK_MONOTONIC, &position, &sampledAt) == 0) {
      timespec now{};
      if (clock_gettime(CLOCK_MONOTONIC, &now) == 0 && sampledAt > 0) {
        const double nowSec = static_cast<double>(now.tv_sec)
            + static_cast<double>(now.tv_nsec) * 1.0e-9;
        const double internalRate = static_cast<double>(device.playback.internalSampleRate);
        if (internalRate > 0.0) {
          const double nativeFrame = PlaybackTimeline::extrapolateOutputFrame(
              static_cast<double>(position - nativeOrigin_),
              static_cast<double>(sampledAt) * 1.0e-9, nowSec, internalRate);
          frame = static_cast<double>(outputOrigin_) + nativeFrame * rate / internalRate;
          return std::isfinite(frame);
        }
      }
    }
  }
#elif defined(__APPLE__)
  return readCoreAudioClock(clock_, frame);
#else
  (void)rate;
  (void)frame;
#endif
  return false;
}

void DevicePlaybackClock::maintainBuffer(const ma_device& device, bool playing) {
#if defined(__ANDROID__)
  if (device.pContext->backend != ma_backend_aaudio) return;
  auto* stream = device.aaudio.pStreamPlayback;
  if (stream == nullptr || setBufferSize_ == nullptr || bufferSize_ == nullptr
      || burstSize_ == nullptr || capacity_ == nullptr || xruns_ == nullptr) return;
  const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (lastBufferPoll_ && playing == lastBufferPlaying_ && now - lastBufferPoll_ < kBufferPollNs) return;
  lastBufferPoll_ = now;
  lastBufferPlaying_ = playing;
  const auto burst = burstSize_(stream);
  const auto capacity = capacity_(stream);
  const auto xruns = xruns_(stream);
  const auto active = bufferSize_(stream);
  const auto target = bufferTuner_.update(burst, capacity, active, xruns, now, playing, primaryPeriod_);
  if (target <= 0 || target == active) return;
  const auto granted = setBufferSize_(stream, target);
  if (granted > 0) bufferTuner_.acceptGrant(target, granted);
  else if (target < active) bufferTuner_.acceptGrant(target, active);
  SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
      "[audio] active buffer %d/%d frames, burst=%d, xruns=%d (previous %d, requested %d)",
      granted > 0 ? granted : active, capacity, burst, xruns, active, target);
#else
  (void)device;
  (void)playing;
#endif
}

double DevicePlaybackClock::bufferFrames(const ma_device& device) const {
  const double internalRate = static_cast<double>(device.playback.internalSampleRate);
  if (internalRate <= 0.0) return 0.0;
  double frames = static_cast<double>(device.playback.internalPeriodSizeInFrames)
      * static_cast<double>(device.playback.internalPeriods);
#if defined(_WIN32)
  if (device.pContext->backend == ma_backend_wasapi) {
    frames = std::min(device.wasapi.actualBufferSizeInFramesPlayback,
        device.wasapi.periodSizeInFramesPlayback);
  }
#elif defined(__ANDROID__)
  if (bufferSize_ != nullptr && device.aaudio.pStreamPlayback != nullptr) {
    const auto active = bufferSize_(device.aaudio.pStreamPlayback);
    if (active > 0) frames = static_cast<double>(active);
  }
#endif
#if defined(__APPLE__)
  if (clock_ != nullptr) return coreAudioBufferFrames(clock_);
#endif
  return frames * static_cast<double>(device.sampleRate) / internalRate;
}

} // namespace rechigros::audio
