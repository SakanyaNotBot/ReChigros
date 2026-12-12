#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace rechigros::audio {

// One producer and one consumer; a full queue never blocks the caller.
template<class Event, std::uint32_t Capacity>
class EventQueue final {
  static_assert(Capacity > 1);
public:
  static constexpr std::uint32_t kUsableCapacity = Capacity - 1;

  bool push(const Event& event) noexcept {
    return tryWrite([&](Event& slot) { slot = event; return true; });
  }

  // A slot remains private to its producer until the complete event is published.
  template<class Write>
  bool tryWrite(Write writeEvent) noexcept {
    const auto write = write_.load(std::memory_order_relaxed);
    const auto next = (write + 1) % Capacity;
    if (next == read_.load(std::memory_order_acquire) || !writeEvent(events_[write])) return false;
    write_.store(next, std::memory_order_release);
    return true;
  }

  bool pop(Event& event) noexcept {
    return consume([&](const Event& slot) { event = slot; return true; });
  }

  // The consumer borrows a slot until it returns. Returning false leaves it queued.
  template<class Consume>
  bool consume(Consume consumeEvent) noexcept {
    const auto read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire) || !consumeEvent(std::as_const(events_[read]))) return false;
    read_.store((read + 1) % Capacity, std::memory_order_release);
    return true;
  }

  void clear() noexcept {
    read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
  }

private:
  std::atomic<std::uint32_t> write_{0}, read_{0};
  std::array<Event, Capacity> events_{};
};

} // namespace rechigros::audio
