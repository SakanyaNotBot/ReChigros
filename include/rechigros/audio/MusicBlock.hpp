#pragma once

#include "rechigros/audio/Mixer.hpp"

namespace rechigros::audio::mixer {

// Render into the device's writable stereo block. Keep the unwrapped cursor for the
// playback timeline, even when the audio reads across a loop seam or into the silent tail.
inline double renderMusicBlock(float* output, std::uint32_t frames, const float* pcm,
    std::int64_t pcmFrames, double position, float speed, bool looping, float gain,
    LowPassFilter& filter, float filterDelta) noexcept {
  const auto write = [&](float left, float right) {
    filter.advance(filterDelta);
    filter.process(left, right);
    *output++ = left;
    *output++ = right;
  };
  if (pcm == nullptr || pcmFrames <= 0) {
    for (std::uint32_t i = 0; i < frames; ++i) {
      write(0.0F, 0.0F);
      position = advancePosition(position, speed);
    }
    return position;
  }

  // Inside the exactly representable integer range, sample and advance without
  // interpolation, rechecking the bounds only at the end of each contiguous run.
  constexpr double kExactIntegerLimit = 0x1p53;
  const auto step = speed >= 1.0F && speed <= kMaxPlaybackSpeed ? static_cast<std::int64_t>(speed) : 0;
  if (step > 0 && static_cast<float>(step) == speed && position >= 0.0
      && position <= kExactIntegerLimit - static_cast<double>(frames) * speed
      && std::floor(position) == position) {
    auto index = static_cast<std::int64_t>(position);
    if (looping) index %= pcmFrames;
    auto remaining = frames;
    while (remaining && index < pcmFrames) {
      const auto available = 1 + (pcmFrames - 1 - index) / step;
      const auto count = static_cast<std::uint32_t>(std::min<std::int64_t>(remaining, available));
      const auto* source = pcm + index * 2;
      if (step == 1) {
        for (std::uint32_t i = 0; i < count; ++i) {
          write(0.0F + source[0] * gain, 0.0F + source[1] * gain);
          source += 2;
        }
      } else {
        for (std::uint32_t i = 0; i < count; ++i) {
          const auto* sample = source + static_cast<std::int64_t>(i) * step * 2;
          write(0.0F + sample[0] * gain, 0.0F + sample[1] * gain);
        }
      }
      remaining -= count;
      index += static_cast<std::int64_t>(count) * step;
      if (looping && index >= pcmFrames) index %= pcmFrames;
    }
    for (std::uint32_t i = 0; i < remaining; ++i) write(0.0F, 0.0F);
    return position + static_cast<double>(frames) * speed;
  }

  for (std::uint32_t i = 0; i < frames; ++i) {
    const auto sample = position >= 0.0 ? sampleMusic(pcm, pcmFrames, position, looping) : StereoSample{};
    write(0.0F + sample.left * gain, 0.0F + sample.right * gain);
    position = advancePosition(position, speed);
  }
  return position;
}

} // namespace rechigros::audio::mixer
