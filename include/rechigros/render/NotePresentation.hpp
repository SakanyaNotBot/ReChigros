#pragma once

#include "rechigros/game/Note.hpp"

#include <span>

namespace rechigros::render {

// The mutable note fields read by the drawing passes. The session can schedule audio
// ahead of presentation without making a future judgement disappear from this frame.
struct NotePresentation {
  int judgement{-1};
  bool clicked{};
  bool holdPerfect{};

  [[nodiscard]] static NotePresentation current(const game::Note& note) noexcept {
    return {note.judgeResult, note.clicked, note.holdPerfect};
  }
};

[[nodiscard]] inline NotePresentation presentedNote(const game::Note& note,
    std::span<const NotePresentation> notes) noexcept {
  return note.sortedIndex >= 0 && static_cast<std::size_t>(note.sortedIndex) < notes.size()
      ? notes[static_cast<std::size_t>(note.sortedIndex)] : NotePresentation::current(note);
}

} // namespace rechigros::render
