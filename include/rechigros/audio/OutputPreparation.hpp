#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace rechigros::audio {

// A load owns an output until it is cancelled. A route change invalidates the prepared
// result without giving the previous load permission to operate on the new one.
class OutputPreparation final {
public:
  using Ticket = std::uint64_t;
  enum class State { Cancelled, Pending, Ready, Failed };
  struct Work {
    Ticket owner{};
    std::uint64_t revision{};
    bool liveHits{};
    bool reopen{};
    bool start{true};
  };

  Ticket request(bool liveHits = false, bool start = true) {
    std::lock_guard lock(mutex_);
    ending_ = false;
    const auto revision = current_.revision + 1;
    current_ = {revision, revision, liveHits, false, start};
    state_ = State::Pending;
    changed_.notify_all();
    return current_.owner;
  }
  bool release(Ticket owner) {
    std::lock_guard lock(mutex_);
    if (!owner || current_.owner != owner) return false;
    current_.owner = 0;
    ++current_.revision;
    state_ = State::Cancelled;
    changed_.notify_all();
    return true;
  }
  void refresh(Ticket owner) {
    std::lock_guard lock(mutex_);
    if (!owner || current_.owner != owner) return;
    invalidate(true);
  }
  void setStart(Ticket owner, bool start, bool reopen = false) {
    std::lock_guard lock(mutex_);
    if (!owner || current_.owner != owner) return;
    if (current_.start == start && !reopen && state_ != State::Failed) return;
    current_.start = start;
    invalidate(reopen || current_.reopen || state_ == State::Failed);
  }
  void recover(Work work) {
    std::lock_guard lock(mutex_);
    if (work.owner && current_.revision == work.revision && state_ == State::Ready) invalidate(true);
  }
  Work current() const {
    std::lock_guard lock(mutex_);
    return current_;
  }
  State state(Ticket owner) const {
    std::lock_guard lock(mutex_);
    return owner && current_.owner == owner ? state_ : State::Cancelled;
  }
  bool next(std::uint64_t previous, Work& work, bool poll = false) {
    std::unique_lock lock(mutex_);
    const auto changed = [&] { return ending_ || current_.revision != previous; };
    if (poll) changed_.wait_for(lock, std::chrono::milliseconds(8), changed);
    else changed_.wait(lock, changed);
    work = current_;
    return !ending_;
  }
  bool complete(Work work, std::uint32_t rate) {
    std::lock_guard lock(mutex_);
    if (ending_ || !work.owner || work.revision != current_.revision) return false;
    current_.reopen = false;
    rate_ = rate;
    state_ = rate ? State::Ready : State::Failed;
    changed_.notify_all();
    return true;
  }
  std::uint32_t wait(Ticket owner) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return ending_ || owner != current_.owner || state_ != State::Pending; });
    return !ending_ && owner && owner == current_.owner && state_ == State::Ready ? rate_ : 0;
  }
  void shutdown() {
    std::lock_guard lock(mutex_);
    ending_ = true;
    current_.owner = 0;
    ++current_.revision;
    state_ = State::Cancelled;
    changed_.notify_all();
  }

private:
  void invalidate(bool reopen) {
    current_.reopen = reopen;
    ++current_.revision;
    state_ = State::Pending;
    changed_.notify_all();
  }

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  Work current_;
  std::uint32_t rate_{};
  State state_{State::Cancelled};
  bool ending_{};
};

} // namespace rechigros::audio
