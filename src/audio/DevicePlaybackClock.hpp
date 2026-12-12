#pragma once

#include <miniaudio.h>
#include "rechigros/audio/OutputTiming.hpp"

#include <cstdint>

namespace rechigros::audio {

class DevicePlaybackClock final {
public:
  ~DevicePlaybackClock();
  // primaryPeriod is supplied only for a matched shared speaker route at the same rate.
  void open(const ma_device& device, std::int32_t primaryPeriod = 0);
  void prepareClose();
  void close();
  void start(const ma_device& device, std::uint64_t outputFrame);
  [[nodiscard]] bool outputFrame(const ma_device& device, double& frame) const;
  [[nodiscard]] double bufferFrames(const ma_device& device) const;
  void maintainBuffer(const ma_device& device, bool playing = false);

private:
  void* clock_{};
  void* library_{};
  std::uint64_t frequency_{};
  std::uint64_t outputOrigin_{};
  std::int64_t nativeOrigin_{};
  using Timestamp = std::int32_t (*)(void*, std::int32_t, std::int64_t*, std::int64_t*);
  using FramesWritten = std::int64_t (*)(void*);
  using BufferSize = std::int32_t (*)(void*);
  Timestamp timestamp_{};
  FramesWritten written_{};
  BufferSize bufferSize_{};
  using SetBufferSize = std::int32_t (*)(void*, std::int32_t);
  SetBufferSize setBufferSize_{};
  BufferSize burstSize_{}, capacity_{}, xruns_{};
  std::int32_t primaryPeriod_{};
  std::int64_t lastBufferPoll_{};
  bool lastBufferPlaying_{};
  OutputBufferTuner bufferTuner_;
};

} // namespace rechigros::audio
