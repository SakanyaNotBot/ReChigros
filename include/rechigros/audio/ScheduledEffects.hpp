#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace rechigros::audio {

// Confirmed gestures can arrive out of beat order. They occupy a slot, not a mixer voice,
// until the callback that contains their first sample. If full, the caller keeps the hit
// on its ordinary live path.
template<class Event, std::size_t Capacity>
class ScheduledEffects final {
public:
  bool push(const Event& event, double musicSec, std::uint64_t epoch) noexcept {
    if (!epoch || !std::isfinite(musicSec)) return false;
    for (auto& slot : slots_) {
      State expected = State::Free;
      if (!slot.state.compare_exchange_strong(expected, State::Writing, std::memory_order_acquire)) continue;
      slot.event = event;
      slot.musicSec = musicSec;
      slot.epoch = epoch;
      slot.order = nextOrder_.fetch_add(1, std::memory_order_relaxed);
      pending_.fetch_add(1, std::memory_order_relaxed);
      slot.state.store(State::Ready, std::memory_order_release);
      return true;
    }
    return false;
  }

  void discardBefore(std::uint64_t epoch) noexcept {
    if (!pending_.load(std::memory_order_relaxed)) return;
    for (auto& slot : slots_) {
      if (slot.state.load(std::memory_order_acquire) == State::Ready && slot.epoch < epoch) {
        slot.state.store(State::Free, std::memory_order_release);
        pending_.fetch_sub(1, std::memory_order_relaxed);
      }
    }
  }

  template<class Start>
  void consume(std::uint64_t epoch, double firstMusicFrame, std::uint32_t rate, float speed,
      std::uint32_t frames, Start start) noexcept {
    if (!pending_.load(std::memory_order_relaxed)) return;
    struct Onset { Event event; std::uint32_t offset; std::uint64_t order; double musicSec; };
    std::array<Onset, Capacity> due;
    std::size_t count = 0;
    for (auto& slot : slots_) {
      if (slot.state.load(std::memory_order_acquire) != State::Ready || slot.epoch > epoch) continue;
      if (slot.epoch == epoch) {
        const double target = std::round(slot.musicSec * rate);
        const double offset = std::ceil((target - firstMusicFrame) / speed);
        if (offset >= frames) continue;
        due[count++] = {slot.event, static_cast<std::uint32_t>(std::max(0.0, offset)), slot.order, slot.musicSec};
      }
      slot.state.store(State::Free, std::memory_order_release);
      pending_.fetch_sub(1, std::memory_order_relaxed);
    }
    std::sort(due.begin(), due.begin() + count, [](const Onset& a, const Onset& b) {
      return a.offset != b.offset ? a.offset < b.offset : a.order < b.order;
    });
    for (std::size_t i = 0; i < count; ++i) start(due[i].event, due[i].offset, due[i].musicSec);
  }

private:
  enum class State : unsigned char { Free, Writing, Ready };
  struct Slot {
    std::atomic<State> state{State::Free};
    Event event{};
    double musicSec{};
    std::uint64_t epoch{}, order{};
  };
  std::array<Slot, Capacity> slots_;
  std::atomic<unsigned> pending_{0};
  std::atomic<std::uint64_t> nextOrder_{0};
};

} // namespace rechigros::audio
