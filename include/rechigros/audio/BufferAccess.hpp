#pragma once

#include <atomic>

namespace rechigros::audio {

// The callback never waits. A control-thread swap only drains a reader that is actually
// using the PCM, regardless of how long the device takes between callbacks.
class BufferAccess final {
public:
  bool tryMix() noexcept {
    return !swapPending_.load(std::memory_order_acquire) && !inUse_.test_and_set(std::memory_order_acquire);
  }
  void endMix() noexcept { inUse_.clear(std::memory_order_release); }
  void requestSwap() noexcept { swapPending_.store(true, std::memory_order_release); }
  bool trySwap() noexcept { return !inUse_.test_and_set(std::memory_order_acquire); }
  void endSwap() noexcept {
    inUse_.clear(std::memory_order_release);
    swapPending_.store(false, std::memory_order_release);
  }

private:
  std::atomic<bool> swapPending_{false};
  std::atomic_flag inUse_ = ATOMIC_FLAG_INIT;
};

} // namespace rechigros::audio
