#pragma once

#include <algorithm>
#include <cstdint>

namespace rechigros::audio {

[[nodiscard]] constexpr std::uint32_t outputRefillFrames(std::uint32_t capacity,
    std::uint32_t period, std::uint32_t padding) noexcept {
  const auto target = std::min(capacity, period);
  return padding < target ? target - padding : 0;
}

inline constexpr std::int64_t kBufferPollNs = 250'000'000;

// Tracks stable output separately from cold-start underruns.
class OutputBufferTuner final {
public:
  void reset() noexcept { *this = {}; }

  void acceptGrant(std::int32_t requested, std::int32_t granted) noexcept {
    if (granted > requested) grantedMinimum_ = granted;
  }

  [[nodiscard]] std::int32_t update(std::int32_t burst, std::int32_t capacity,
      std::int32_t active, std::int32_t xruns, std::int64_t now, bool playing,
      std::int32_t primaryPeriod = 0) noexcept {
    if (burst <= 0 || capacity <= 0 || active <= 0 || active > capacity) return active;
    // On a shared speaker track AAudio can report the AudioTrack notification interval,
    // several hardware periods long. Size the working queue in primary-output periods
    // when that hint was matched to this route and sample rate.
    const auto step = primaryPeriod > 0 ? primaryPeriod : burst;
    const auto doubleBurst = static_cast<std::int32_t>(std::min<std::int64_t>(2LL * step, capacity));
    if (!initialized_) {
      initialized_ = true;
      // Start at two native bursts. Some legacy streams report a notification period
      // larger than their whole active queue; it cannot describe that queue's minimum.
      const auto normal = active < burst ? active : doubleBurst;
      initial_ = std::min(capacity, std::max({normal, grantedMinimum_, xruns < 0 ? active : 0}));
      lastXruns_ = xruns;
      lastCheck_ = stableSince_ = now;
      playing_ = playing;
      return initial_;
    }
    if (playing != playing_) {
      playing_ = playing;
      lastXruns_ = xruns;
      lastCheck_ = stableSince_ = now;
      lastReductionFrom_ = 0;
      return active;
    }
    if (now - lastCheck_ < kBufferPollNs) return active;
    lastCheck_ = now;
    const bool validCounters = xruns >= 0 && lastXruns_ >= 0 && xruns >= lastXruns_;
    const bool underrun = validCounters && xruns > lastXruns_;
    lastXruns_ = xruns;
    if (!playing || !validCounters) {
      stableSince_ = now;
      lastReductionFrom_ = 0;
      return active;
    }
    if (underrun) {
      stableSince_ = now;
      const auto target = static_cast<std::int32_t>(std::min<std::int64_t>(
          static_cast<std::int64_t>(active) + step, capacity));
      if (active <= std::min(initial_, burst)) failedMinimum_ = std::max(failedMinimum_, target);
      // An underrun shortly after shrinking rules out that depth until the stream is replaced.
      if (lastReductionFrom_ > 0 && now - lastReduction_ <= kStableNs) {
        failedMinimum_ = std::max(failedMinimum_, lastReductionFrom_);
      }
      lastReductionFrom_ = 0;
      return std::min(capacity, std::max(target, failedMinimum_));
    }
    const auto minimum = std::min(capacity, std::max({initial_, grantedMinimum_, failedMinimum_}));
    if (now - stableSince_ >= kStableNs && active > minimum) {
      stableSince_ = lastReduction_ = now;
      lastReductionFrom_ = active;
      return std::max(minimum, active - step);
    }
    return active;
  }

private:
  bool initialized_{}, playing_{};
  static constexpr std::int64_t kStableNs = 2'000'000'000;
  std::int32_t lastXruns_{}, grantedMinimum_{}, initial_{}, failedMinimum_{}, lastReductionFrom_{};
  std::int64_t lastCheck_{}, stableSince_{}, lastReduction_{};
};

} // namespace rechigros::audio
