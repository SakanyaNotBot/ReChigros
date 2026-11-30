#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace rechigros::audio {

// Maps the device's output-frame position back to music across silence, seeks and rate
// changes. The callback is the only writer; atomic slots let readers inspect old windows
// without blocking it or reading a partially replaced window.
class PlaybackTimeline final {
public:
  static constexpr std::size_t kCapacity = 1024;

  [[nodiscard]] static double extrapolateOutputFrame(double frame, double timestampSec,
      double nowSec, double sampleRate) noexcept {
    if (!std::isfinite(timestampSec) || !std::isfinite(nowSec)
        || !std::isfinite(sampleRate) || sampleRate <= 0.0) return frame;
    // A timestamp can describe a future presentation. Its signed distance from now
    // must be retained, otherwise that future frame would already appear to be audible.
    return frame + (nowSec - timestampSec) * sampleRate;
  }

  [[nodiscard]] static double renderOutputFrame(double sampleFrame, std::uint64_t hostTicks,
      std::uint64_t nowTicks, double secondsPerTick, double sampleRate,
      double rateScalar, double outputLatency) noexcept {
    if (!std::isfinite(sampleFrame) || !std::isfinite(secondsPerTick) || secondsPerTick <= 0.0
        || !std::isfinite(sampleRate) || sampleRate <= 0.0
        || !std::isfinite(rateScalar) || rateScalar <= 0.0
        || !std::isfinite(outputLatency) || outputLatency < 0.0) {
      return std::nan("");
    }
    const double ticks = nowTicks >= hostTicks ? static_cast<double>(nowTicks - hostTicks)
        : -static_cast<double>(hostTicks - nowTicks);
    return extrapolateOutputFrame(sampleFrame, 0.0,
        ticks * secondsPerTick - outputLatency, sampleRate / rateScalar);
  }

  [[nodiscard]] static double estimateOutputFrame(std::uint64_t callbackStart,
      std::uint32_t callbackFrames, double elapsedSec, double sampleRate,
      double deviceQueuedFrames) noexcept {
    double elapsed = elapsedSec * sampleRate;
    if (!std::isfinite(elapsed)) elapsed = 0.0;
    elapsed = std::clamp(elapsed, 0.0, static_cast<double>(callbackFrames));
    // The fixed client callback prefetch is outside the device's active queue.
    return static_cast<double>(callbackStart) + elapsed - std::max(0.0, deviceQueuedFrames);
  }

  void publish(std::uint64_t outputFrame, std::uint32_t frames, double musicFrame,
      float speed, std::uint64_t generation) noexcept {
    const auto sequence = published_.load(std::memory_order_relaxed) + 1;
    auto& slot = slots_[sequence % kCapacity];
    slot.sequence.store(0, std::memory_order_seq_cst);
    slot.output.store(outputFrame, std::memory_order_seq_cst);
    slot.frames.store(frames, std::memory_order_seq_cst);
    slot.music.store(musicFrame, std::memory_order_seq_cst);
    slot.speed.store(speed, std::memory_order_seq_cst);
    slot.generation.store(generation, std::memory_order_seq_cst);
    slot.sequence.store(sequence, std::memory_order_seq_cst);
    published_.store(sequence, std::memory_order_release);
  }

  [[nodiscard]] bool position(double outputFrame, std::uint64_t generation,
      double& musicFrame) const noexcept {
    if (!std::isfinite(outputFrame)) return false;
    const auto newest = published_.load(std::memory_order_acquire);
    const auto count = std::min<std::uint64_t>(newest, kCapacity);
    bool found = false;
    for (std::uint64_t index = 0; index < count; ++index) {
      const auto sequence = newest - index;
      const auto& slot = slots_[sequence % kCapacity];
      if (slot.sequence.load(std::memory_order_seq_cst) != sequence) continue;
      const auto first = slot.output.load(std::memory_order_seq_cst);
      const auto frames = slot.frames.load(std::memory_order_seq_cst);
      const auto music = slot.music.load(std::memory_order_seq_cst);
      const auto speed = slot.speed.load(std::memory_order_seq_cst);
      const auto epoch = slot.generation.load(std::memory_order_seq_cst);
      if (slot.sequence.load(std::memory_order_seq_cst) != sequence || epoch != generation) continue;
      const double advance = std::clamp(outputFrame - static_cast<double>(first),
          0.0, static_cast<double>(frames));
      musicFrame = music + advance * static_cast<double>(speed);
      found = true;
      if (outputFrame >= static_cast<double>(first)) return true;
    }
    return found;
  }

private:
  struct Slot {
    std::atomic<std::uint64_t> sequence{0}, output{0}, generation{0};
    std::atomic<std::uint32_t> frames{0};
    std::atomic<double> music{0.0};
    std::atomic<float> speed{0.0F};
  };
  std::array<Slot, kCapacity> slots_;
  std::atomic<std::uint64_t> published_{0};
};

} // namespace rechigros::audio
