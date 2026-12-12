#include "CoreAudioClock.hpp"
#include "rechigros/audio/PlaybackTimeline.hpp"

#include <TargetConditionals.h>
#include <AudioToolbox/AudioToolbox.h>
#include <mach/mach_time.h>
#if !TARGET_OS_IPHONE
#include <CoreAudio/CoreAudio.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

#if TARGET_OS_IPHONE
extern "C" void rechigrosCoreAudioSessionTiming(double* latency, double* duration);
#endif

namespace rechigros::audio {
namespace {
struct Clock {
  const ma_device* device{};
  AudioUnit unit{};
  bool installed{};
  bool hasOrigin{}; // Audio-thread state, reset only while the unit is stopped.
  double origin{};
  double secondsPerTick{};
  std::uint64_t outputOrigin{};
  bool refresh{true}; // Control thread only.
  double outputLatency{};
  double bufferDuration{};
  std::atomic<std::uint64_t> sequence{0}, host{0};
  std::atomic<double> sample{0.0}, scalar{1.0};
  std::atomic<bool> valid{false};
};

OSStatus rendered(void* opaque, AudioUnitRenderActionFlags* flags,
    const AudioTimeStamp* timestamp, UInt32 bus, UInt32 frames, AudioBufferList*) {
  auto& clock = *static_cast<Clock*>(opaque);
  if (!flags || !timestamp || bus != 0 || frames == 0
      || (*flags & kAudioUnitRenderAction_PostRender) == 0
      || (*flags & kAudioUnitRenderAction_PostRenderError) != 0
      || (timestamp->mFlags & (kAudioTimeStampHostTimeValid | kAudioTimeStampSampleTimeValid))
          != (kAudioTimeStampHostTimeValid | kAudioTimeStampSampleTimeValid)
      || !std::isfinite(timestamp->mSampleTime)) return noErr;
  if (!clock.hasOrigin) {
    clock.origin = timestamp->mSampleTime;
    clock.hasOrigin = true;
  }
  const double scalar = (timestamp->mFlags & kAudioTimeStampRateScalarValid)
      && std::isfinite(timestamp->mRateScalar) && timestamp->mRateScalar > 0.0
      ? timestamp->mRateScalar : 1.0;
  clock.sequence.fetch_add(1, std::memory_order_seq_cst);
  clock.host.store(timestamp->mHostTime, std::memory_order_seq_cst);
  clock.sample.store(timestamp->mSampleTime - clock.origin, std::memory_order_seq_cst);
  clock.scalar.store(scalar, std::memory_order_seq_cst);
  clock.sequence.fetch_add(1, std::memory_order_seq_cst);
  clock.valid.store(true, std::memory_order_release);
  return noErr;
}

void refreshTiming(Clock& clock) {
  if (!clock.refresh) return;
  clock.refresh = false;
#if TARGET_OS_IPHONE
  rechigrosCoreAudioSessionTiming(&clock.outputLatency, &clock.bufferDuration);
#else
  UInt32 frames = 0, size = sizeof(frames);
  AudioObjectPropertyAddress address{kAudioDevicePropertyLatency,
      kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(clock.device->coreaudio.deviceObjectIDPlayback,
          &address, 0, nullptr, &size, &frames) == noErr
      && clock.device->playback.internalSampleRate != 0) {
    clock.outputLatency = static_cast<double>(frames) / clock.device->playback.internalSampleRate;
  }
#endif
  if (!std::isfinite(clock.outputLatency) || clock.outputLatency < 0.0) clock.outputLatency = 0.0;
  if (!std::isfinite(clock.bufferDuration) || clock.bufferDuration < 0.0) clock.bufferDuration = 0.0;
}
} // namespace

void* createCoreAudioClock(const ma_device& device) {
  if (device.pContext->backend != ma_backend_coreaudio || !device.coreaudio.audioUnitPlayback) return nullptr;
  auto clock = std::make_unique<Clock>();
  clock->device = &device;
  clock->unit = static_cast<AudioUnit>(device.coreaudio.audioUnitPlayback);
  mach_timebase_info_data_t timebase{};
  if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.denom == 0) return nullptr;
  clock->secondsPerTick = static_cast<double>(timebase.numer) / timebase.denom * 1.0e-9;
  clock->installed = AudioUnitAddRenderNotify(clock->unit, rendered, clock.get()) == noErr;
  return clock.release();
}

void detachCoreAudioClock(void* opaque) {
  auto* clock = static_cast<Clock*>(opaque);
  if (!clock || !clock->installed) return;
  if (clock->device->coreaudio.audioUnitPlayback == clock->unit) {
    AudioUnitRemoveRenderNotify(clock->unit, rendered, clock);
  }
  clock->installed = false;
}

void destroyCoreAudioClock(void* opaque) {
  std::unique_ptr<Clock> clock(static_cast<Clock*>(opaque));
  if (clock) detachCoreAudioClock(clock.get());
}

void startCoreAudioClock(void* opaque, std::uint64_t outputFrame) {
  auto* clock = static_cast<Clock*>(opaque);
  if (!clock) return;
  clock->valid.store(false, std::memory_order_release);
  clock->hasOrigin = false;
  clock->outputOrigin = outputFrame;
  clock->refresh = true;
}

bool readCoreAudioClock(void* opaque, double& outputFrame) {
  auto* clock = static_cast<Clock*>(opaque);
  if (!clock) return false;
  refreshTiming(*clock); // First query follows AudioOutputUnitStart/session activation.
  if (!clock->installed || !clock->valid.load(std::memory_order_acquire)) return false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    const auto sequence = clock->sequence.load(std::memory_order_seq_cst);
    if (sequence & 1U) continue;
    const auto host = clock->host.load(std::memory_order_seq_cst);
    const auto sample = clock->sample.load(std::memory_order_seq_cst);
    const auto scalar = clock->scalar.load(std::memory_order_seq_cst);
    if (clock->sequence.load(std::memory_order_seq_cst) != sequence) continue;
    const auto now = mach_absolute_time();
    const double rate = static_cast<double>(clock->device->playback.internalSampleRate);
    if (rate <= 0.0 || host == 0) return false;
    // The render stamp already schedules the I/O buffer. Only the downstream hardware
    // latency is added; adding IOBufferDuration here would count that buffer twice.
    const double native = PlaybackTimeline::renderOutputFrame(sample, host, now,
        clock->secondsPerTick, rate, scalar, clock->outputLatency);
    outputFrame = static_cast<double>(clock->outputOrigin)
        + native * static_cast<double>(clock->device->sampleRate) / rate;
    return std::isfinite(outputFrame);
  }
  return false;
}

double coreAudioBufferFrames(void* opaque) {
  auto* clock = static_cast<Clock*>(opaque);
  if (!clock) return 0.0;
  refreshTiming(*clock);
  const double rate = clock->device->sampleRate;
  const double nominal = static_cast<double>(clock->device->playback.internalPeriodSizeInFrames)
      * clock->device->playback.internalPeriods
      / std::max(1.0, static_cast<double>(clock->device->playback.internalSampleRate));
  return (std::max(clock->bufferDuration, nominal) + clock->outputLatency) * rate;
}
} // namespace rechigros::audio
