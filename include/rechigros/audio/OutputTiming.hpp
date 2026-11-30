#pragma once

#include <algorithm>
#include <cstdint>

namespace rechigros::audio {

[[nodiscard]] constexpr std::uint32_t effectPollFrames(std::uint32_t sampleRate) noexcept {
  return std::max(1U, sampleRate / 500U);
}

[[nodiscard]] constexpr std::uint32_t outputRefillFrames(std::uint32_t capacity,
    std::uint32_t period, std::uint32_t padding) noexcept {
  const auto target = std::min(capacity, period);
  return padding < target ? target - padding : 0;
}

// Tracks stable output separately from cold-start underruns.
class OutputBufferTuner final {
public:
  void reset() noexcept { *this = {}; }

  [[nodiscard]] std::int32_t update(std::int32_t burst, std::int32_t capacity,
      std::int32_t active, std::int32_t xruns, std::int64_t now, bool playing) noexcept {
    if (burst <= 0 || capacity <= 0) return active;
    const auto minimum = static_cast<std::int32_t>(std::min<std::int64_t>(2LL * burst, capacity));
    if (!initialized_) {
      initialized_ = true;
      lastXruns_ = xruns;
      lastCheck_ = stableSince_ = now;
      playing_ = playing;
      floor_ = minimum;
      return minimum;
    }
    if (playing != playing_) {
      playing_ = playing;
      lastXruns_ = xruns;
      lastCheck_ = stableSince_ = now;
      lastReduction_ = 0;
      floor_ = minimum;
      return minimum;
    }
    if (now - lastCheck_ < 250'000'000) return active;
    lastCheck_ = now;
    const bool underrun = xruns > lastXruns_;
    lastXruns_ = xruns;
    if (!playing) {
      stableSince_ = now;
      return minimum;
    }
    if (underrun) {
      stableSince_ = now;
      const auto target = static_cast<std::int32_t>(std::min<std::int64_t>(
          static_cast<std::int64_t>(active) + burst, capacity));
      if (lastReduction_ != 0) floor_ = std::max(floor_, target);
      lastReduction_ = 0;
      return target;
    }
    if (now - stableSince_ >= 2'000'000'000 && active > std::max(minimum, floor_)) {
      stableSince_ = lastReduction_ = now;
      return std::max(std::max(minimum, floor_), active - burst);
    }
    return active;
  }

private:
  bool initialized_{}, playing_{};
  std::int32_t lastXruns_{}, floor_{};
  std::int64_t lastCheck_{}, stableSince_{}, lastReduction_{};
};

} // namespace rechigros::audio
