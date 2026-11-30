#pragma once

#include "rechigros/game/Chart.hpp"
#include "rechigros/game/GameplaySession.hpp"
#include "rechigros/render/NotePresentation.hpp"

#include <deque>
#include <iterator>
#include <utility>
#include <vector>

namespace rechigros::app {

// Only changed notes and feedback are queued. Immutable chart geometry stays shared, and
// the session remains the sole authority for judgement, replay recording and sound events.
class GameplayPresentation final {
public:
  [[nodiscard]] static double judgementPlayhead(double generated, double audible,
      bool scheduled) noexcept {
    return scheduled ? generated : audible;
  }

  [[nodiscard]] static double feedbackTime(double judged, double drawn,
      bool scheduled) noexcept {
    return scheduled ? drawn : judged;
  }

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

  void enqueue(const game::Chart& chart, double time, const game::JudgementEngine& judgement,
      std::vector<game::JudgementEvent> events, std::vector<game::HoldHeadBurst> heads,
      std::vector<game::HoldBodyBurst> bodies) {
    if (events.empty() && heads.empty() && bodies.empty()) return;
    pending_.push_back({time, judgement, {}, std::move(events), std::move(heads), std::move(bodies)});
    auto& frame = pending_.back();
    const auto change = [&](int index) {
      if (index >= 0 && static_cast<std::size_t>(index) < chart.allNotesSorted.size()) {
        const auto* note = chart.allNotesSorted[static_cast<std::size_t>(index)];
        if (note != nullptr) frame.notes.emplace_back(index, render::NotePresentation::current(*note));
      }
    };
    for (const auto& event : frame.events) change(event.noteIndex);
    for (const auto& head : frame.heads) change(head.noteIndex);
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
    events_.insert(events_.end(), frame.events.begin(), frame.events.end());
    heads_.insert(heads_.end(), frame.heads.begin(), frame.heads.end());
    bodies_.insert(bodies_.end(), frame.bodies.begin(), frame.bodies.end());
    pending_.pop_front();
  }

  game::JudgementEngine judgement_;
  std::vector<render::NotePresentation> notes_;
  std::deque<Frame> pending_;
  std::vector<game::JudgementEvent> events_;
  std::vector<game::HoldHeadBurst> heads_;
  std::vector<game::HoldBodyBurst> bodies_;
};

} // namespace rechigros::app
