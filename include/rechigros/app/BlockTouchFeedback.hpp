#pragma once

#include "rechigros/game/GameplaySession.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace rechigros::app {

// A swallowed pointer keeps a disc until release, then shrinks at its last position.
class BlockTouchFeedback final {
public:
  struct Point {
    float x{};
    float y{};
    float scale{};
  };

  void reset() noexcept { *this = BlockTouchFeedback{}; }

  std::span<const Point> update(std::span<const game::GameplaySession::BlockedTouch> touches,
      double nowSec) noexcept {
    for (auto& slot : slots_) slot.held = false;
    for (const auto& touch : touches) {
      Slot* slot = nullptr;
      for (auto& candidate : slots_) {
        if (candidate.occupied && candidate.id == touch.id) {
          slot = &candidate;
          break;
        }
      }
      if (slot == nullptr) {
        for (auto& candidate : slots_) {
          if (candidate.occupied && candidate.endScale != 0.0) continue;
          slot = &candidate;
          break;
        }
      }
      if (slot == nullptr) continue;
      if (!slot->occupied || slot->endScale == 0.0) {
        slot->occupied = true;
        slot->id = touch.id;
        slot->startSec = nowSec;
        slot->startScale = 0.0;
        slot->endScale = 1.0;
        slot->scale = 0.0;
      }
      slot->held = true;
      slot->x = touch.x;
      slot->y = touch.y;
    }

    std::size_t count = 0;
    for (auto& slot : slots_) {
      if (!slot.occupied) continue;
      if (!slot.held && slot.endScale != 0.0) {
        slot.startSec = nowSec;
        slot.startScale = slot.scale;
        slot.endScale = 0.0;
      }
      const double progress = std::clamp((nowSec - slot.startSec) / 0.1, 0.0, 1.0);
      slot.scale = slot.startScale + (slot.endScale - slot.startScale) * progress;
      if (slot.endScale == 0.0 && progress >= 1.0) {
        slot = {};
        continue;
      }
      if (!(slot.scale > 0.0)) continue;
      points_[count++] = {slot.x, slot.y, static_cast<float>(slot.scale)};
    }
    return {points_.data(), count};
  }

private:
  struct Slot {
    std::int64_t id{};
    float x{};
    float y{};
    double startSec{};
    double startScale{};
    double endScale{};
    double scale{};
    bool held{};
    bool occupied{};
  };

  std::array<Slot, 10> slots_{};
  std::array<Point, 10> points_{};
};

} // namespace rechigros::app
