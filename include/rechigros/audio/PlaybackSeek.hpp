#pragma once

#include <atomic>
#include <cstdint>

namespace rechigros::audio {

// Control-side writers are serialized. The mixer can take a coherent seek at a block
// boundary or try again on its next pull. Seconds survive a device-rate change.
class PlaybackSeek final {
public:
  struct Target {
    double seconds{};
    std::uint64_t generation{};
  };

  void publish(double seconds, std::atomic<std::uint64_t>& soundEpoch) noexcept {
    sequence_.fetch_add(1);
    seconds_.store(seconds);
    soundEpoch.fetch_add(1, std::memory_order_acq_rel);
    sequence_.fetch_add(1);
  }

  [[nodiscard]] Target read() const noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
      const auto before = sequence_.load();
      if (before & 1U) continue;
      const auto seconds = seconds_.load();
      if (sequence_.load() == before) return {seconds, before / 2};
    }
    return {};
  }

private:
  std::atomic<double> seconds_{0.0};
  std::atomic<std::uint64_t> sequence_{2};
};

} // namespace rechigros::audio
