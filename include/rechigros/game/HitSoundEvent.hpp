#pragma once

#include <string>

namespace rechigros::game {

struct HitSoundEvent {
  int type{};
  std::string hitSound;
  int noteIndex{-1};
};

} // namespace rechigros::game
