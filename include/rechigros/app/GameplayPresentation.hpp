#pragma once

#include "rechigros/game/Chart.hpp"
#include "rechigros/game/GameplaySession.hpp"
#include "rechigros/render/NotePresentation.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <iterator>
#include <utility>
#include <vector>

namespace rechigros::app {

// Only changed notes and feedback are queued. Immutable chart geometry stays shared, and
// the session remains the sole authority for judgement, replay recording and sound events.
class GameplayPresentation final {
public:
  // Judgement, chart motion and live hit sounds share the generated callback timeline. The
  // device's audible cursor remains diagnostic data and does not move the gameplay clock.
  [[nodiscard]] static double judgementPlayhead(double generated) noexcept { return generated; }

  void reset(const game::Chart& chart, const game::JudgementEngine& judgement) {
    pending_.clear();
    events_.clear();
    heads_.clear();
    bodies_.clear();
    notes_.resize(chart.allNotesSorted.size());
    for (std::size_t index = 0; index < notes_.size(); ++index) {
      const auto* note = chart.allNotesSorted[index];
      notes_[index] = note != nullptr ? render::NotePresentation::current(*note) : render::NotePresentation{};
    }
    judgement_ = judgement;
  }

  void publish(const game::Chart& chart, double time, const game::JudgementEngine& judgement,
      std::vector<game::JudgementEvent> events, std::vector<game::HoldHeadBurst> heads,
      std::vector<game::HoldBodyBurst> bodies, bool scheduled) {
    if (events.empty() && heads.empty() && bodies.empty()) return;
    const auto noteState = [&](int index, render::NotePresentation& state) {
      if (index < 0 || static_cast<std::size_t>(index) >= chart.allNotesSorted.size()) return false;
      const auto* note = chart.allNotesSorted[static_cast<std::size_t>(index)];
      if (note == nullptr) return false;
      state = render::NotePresentation::current(*note);
      return true;
    };
    if (!scheduled) {
      const auto change = [&](int index) {
        render::NotePresentation state;
        if (noteState(index, state)) notes_[static_cast<std::size_t>(index)] = state;
      };
      for (const auto& event : events) change(event.noteIndex);
      for (const auto& head : heads) change(head.noteIndex);
      judgement_ = judgement;
      appendFeedback(events, heads, bodies);
      return;
    }
    // A scheduled run presents every note at its own time. One frame per distinct time keeps a
    // chord together and lets a later note wait for its own frame instead of the frame that
    // noticed it.
    const auto stampOf = [&](double stamp) { return std::isfinite(stamp) ? stamp : time; };
    std::vector<double> times;
    times.reserve(events.size() + heads.size() + bodies.size());
    for (const auto& event : events) times.push_back(stampOf(event.timeSec));
    for (const auto& head : heads) times.push_back(stampOf(head.timeSec));
    for (const auto& body : bodies) times.push_back(stampOf(body.timeSec));
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());
    const auto first = pending_.size();
    for (const auto stamp : times) pending_.emplace_back(Frame{stamp, judgement, {}, {}, {}, {}});
    const auto frameFor = [&](double stamp) -> Frame& {
      const auto slot = std::lower_bound(times.begin(), times.end(), stampOf(stamp)) - times.begin();
      return pending_[first + static_cast<std::size_t>(slot)];
    };
    const auto change = [&](Frame& frame, int index) {
      render::NotePresentation state;
      if (noteState(index, state)) frame.notes.emplace_back(index, state);
    };
    for (auto& event : events) {
      auto& frame = frameFor(event.timeSec);
      change(frame, event.noteIndex);
      frame.events.push_back(std::move(event));
    }
    for (auto& head : heads) {
      auto& frame = frameFor(head.timeSec);
      change(frame, head.noteIndex);
      frame.heads.push_back(std::move(head));
    }
    for (auto& body : bodies) frameFor(body.timeSec).bodies.push_back(std::move(body));
    // Output buffering is bounded. If a broken/stopped clock never consumes frames, retain
    // the newest state rather than growing memory for the rest of a song.
    if (pending_.size() > 1024) {
      events_.clear();
      heads_.clear();
      bodies_.clear();
      applyFront();
    }
  }

  void advance(double time) {
    while (!pending_.empty() && pending_.front().time <= time + 1.0e-9) applyFront();
  }

  [[nodiscard]] const std::vector<render::NotePresentation>& notes() const noexcept { return notes_; }
  [[nodiscard]] const game::JudgementEngine& judgement() const noexcept { return judgement_; }
  [[nodiscard]] std::size_t pendingFrames() const noexcept { return pending_.size(); }
  std::vector<game::JudgementEvent> takeEvents() { return std::exchange(events_, {}); }
  std::vector<game::HoldHeadBurst> takeHeads() { return std::exchange(heads_, {}); }
  std::vector<game::HoldBodyBurst> takeBodies() { return std::exchange(bodies_, {}); }

private:
  struct Frame {
    double time;
    game::JudgementEngine judgement;
    std::vector<std::pair<int, render::NotePresentation>> notes;
    std::vector<game::JudgementEvent> events;
    std::vector<game::HoldHeadBurst> heads;
    std::vector<game::HoldBodyBurst> bodies;
  };
  void applyFront() {
    auto& frame = pending_.front();
    for (const auto& [index, state] : frame.notes) notes_[static_cast<std::size_t>(index)] = state;
    judgement_ = std::move(frame.judgement);
    appendFeedback(frame.events, frame.heads, frame.bodies);
    pending_.pop_front();
  }
  void appendFeedback(std::vector<game::JudgementEvent>& events,
      std::vector<game::HoldHeadBurst>& heads, std::vector<game::HoldBodyBurst>& bodies) {
    const auto append = [](auto& output, auto& incoming) {
      if (output.empty()) output.swap(incoming);
      else output.insert(output.end(), incoming.begin(), incoming.end());
    };
    append(events_, events);
    append(heads_, heads);
    append(bodies_, bodies);
  }

  game::JudgementEngine judgement_;
  std::vector<render::NotePresentation> notes_;
  std::deque<Frame> pending_;
  std::vector<game::JudgementEvent> events_;
  std::vector<game::HoldHeadBurst> heads_;
  std::vector<game::HoldBodyBurst> bodies_;
};

} // namespace rechigros::app
