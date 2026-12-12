#pragma once

#include <limits>

namespace rechigros::game {
struct JudgementEvent {
  int noteIndex{-1};
  int judgement{-1};
  // Chart time the judgement belongs to. A run whose feedback is scheduled presents each
  // note at this time instead of at the frame that noticed it; an event without one is
  // presented at the publishing frame's time.
  double timeSec{std::numeric_limits<double>::quiet_NaN()};
};
} // namespace rechigros::game
