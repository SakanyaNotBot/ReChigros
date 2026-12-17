#pragma once

#include <atomic>
#include <cstdint>

namespace rechigros::audio {

// One control thread replaces the stream; callbacks carry the instance they belong to.
class OutputAnchorState final {
public:
  [[nodiscard]] std::uint64_t begin() noexcept {
    next_ += 4;
    state_.store(next_, std::memory_order_release);
    return next_;
  }

  void retire() noexcept { state_.store(0, std::memory_order_release); }
  void pulled(std::uint64_t instance) noexcept { mark(instance, kPulled); }
  void failed(std::uint64_t instance) noexcept { mark(instance, kFailed); }

  [[nodiscard]] bool ready(std::uint64_t instance) const noexcept {
    return state_.load(std::memory_order_acquire) == (instance | kPulled);
  }
  [[nodiscard]] bool lost(std::uint64_t instance) const noexcept {
    const auto state = state_.load(std::memory_order_acquire);
    return instance != 0 && (state & ~kFlags) == instance && (state & kFailed) != 0;
  }

private:
  static constexpr std::uint64_t kPulled = 1, kFailed = 2, kFlags = kPulled | kFailed;
  void mark(std::uint64_t instance, std::uint64_t flag) noexcept {
    auto state = state_.load(std::memory_order_relaxed);
    while (instance != 0 && (state & ~kFlags) == instance) {
      if (state_.compare_exchange_weak(state, state | flag,
          std::memory_order_release, std::memory_order_relaxed)) return;
    }
  }

  std::atomic<std::uint64_t> state_{0};
  std::uint64_t next_{};
};

} // namespace rechigros::audio
