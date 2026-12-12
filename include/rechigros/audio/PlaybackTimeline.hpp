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

  struct Window {
    std::uint64_t outputFrame{}, generation{};
    double musicFrame{};
    std::int64_t startedNs{};
    std::uint32_t frames{}, rate{};
    float speed{};

    [[nodiscard]] double endFrames() const noexcept { return musicFrame + frames * static_cast<double>(speed); }
  };

  void publish(std::uint64_t outputFrame, std::uint32_t frames, double musicFrame,
      float speed, std::uint64_t generation, std::int64_t startedNs = 0, std::uint32_t rate = 0) noexcept {
    const auto sequence = published_.load(std::memory_order_relaxed) + 1;
    auto& slot = slots_[sequence % kCapacity];
    slot.sequence.store(0, std::memory_order_relaxed);
    // If a reader sees any of this payload during reuse, its acquire fence also sees
    // the preceding invalidation when it checks the sequence again.
    std::atomic_thread_fence(std::memory_order_release);
    slot.output.store(outputFrame, std::memory_order_relaxed);
    slot.generation.store(generation, std::memory_order_relaxed);
    slot.music.store(musicFrame, std::memory_order_relaxed);
    slot.startedNs.store(startedNs, std::memory_order_relaxed);
    slot.frames.store(frames, std::memory_order_relaxed);
    slot.rate.store(rate, std::memory_order_relaxed);
    slot.speed.store(speed, std::memory_order_relaxed);
    slot.sequence.store(sequence, std::memory_order_release);
    published_.store(sequence, std::memory_order_release);
  }

  [[nodiscard]] Window latest() const noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
      const auto sequence = published_.load(std::memory_order_acquire);
      if (!sequence) break;
      Window window;
      if (read(sequence, window)) return window;
    }
    return {};
  }

  [[nodiscard]] bool position(double outputFrame, std::uint64_t generation,
      double& musicFrame) const noexcept {
    if (!std::isfinite(outputFrame)) return false;
    const auto newest = published_.load(std::memory_order_acquire);
    const auto count = std::min<std::uint64_t>(newest, kCapacity);
    bool found = false;
    for (std::uint64_t index = 0; index < count; ++index) {
      Window window;
      if (!read(newest - index, window) || window.generation > generation) continue;
      if (window.generation < generation) break;
      const auto start = static_cast<double>(window.outputFrame);
      const auto advance = std::clamp(outputFrame - start, 0.0, static_cast<double>(window.frames));
      musicFrame = window.musicFrame + advance * static_cast<double>(window.speed);
      found = true;
      if (outputFrame >= start) return true;
    }
    return found;
  }

private:
  struct Slot {
    std::atomic<std::uint64_t> sequence{0}, output{0}, generation{0};
    std::atomic<double> music{0.0};
    std::atomic<std::int64_t> startedNs{0};
    std::atomic<std::uint32_t> frames{0}, rate{0};
    std::atomic<float> speed{0.0F};
  };

  [[nodiscard]] bool read(std::uint64_t sequence, Window& window) const noexcept {
    const auto& slot = slots_[sequence % kCapacity];
    if (slot.sequence.load(std::memory_order_acquire) != sequence) return false;
    window = {slot.output.load(std::memory_order_relaxed), slot.generation.load(std::memory_order_relaxed),
        slot.music.load(std::memory_order_relaxed), slot.startedNs.load(std::memory_order_relaxed),
        slot.frames.load(std::memory_order_relaxed), slot.rate.load(std::memory_order_relaxed),
        slot.speed.load(std::memory_order_relaxed)};
    std::atomic_thread_fence(std::memory_order_acquire);
    return slot.sequence.load(std::memory_order_relaxed) == sequence;
  }
  std::array<Slot, kCapacity> slots_;
  std::atomic<std::uint64_t> published_{0};
};

} // namespace rechigros::audio
