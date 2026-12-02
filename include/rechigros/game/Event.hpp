#pragma once

#include "rechigros/game/RpeTrajectory.hpp"

#include <array>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace rechigros::game {

class RpeAnimationCurve;

// Common easing payload shared by every event type. An empty bezierLut means "not
// precomputed"; an empty bezierPoints means "no bezier data at all". A customCurve
// takes priority over the standard and Bezier fields, sampled over its domain.
struct EasingSpec {
  int type{0};
  float left{0.0F};
  float right{1.0F};
  bool bezier{false};
  std::vector<float> bezierPoints;
  std::vector<float> bezierLut;
  std::shared_ptr<const RpeAnimationCurve> customCurve;
  double customDomainLeft{0.0};
  double customDomainRight{1.0};
};

struct LineEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  double start{0.0};
  double end{0.0};
  std::shared_ptr<RpeTrajectory> trajectory;
  int trajectoryAxis{};
  double trajectoryScale{1.0};
  double trajectoryDomainLeft{0.0};
  double trajectoryDomainRight{1.0};
  double trajectoryOffsetStart{0.0};
  double trajectoryOffsetEnd{0.0};
  bool trajectoryInst{false};
};

struct MoveEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  double start{0.0};
  double end{0.0};
  double start2{0.0};
  double end2{0.0};
};

// `type` keeps the authored one-based easing index: 1 is the linear curve and 0 marks a
// constant-speed segment. The other event types store a zero-based index instead, so the
// two conventions are not interchangeable.
struct SpeedEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  double value{0.0};
  double endValue{std::numeric_limits<double>::quiet_NaN()};

  double floorPosition{0.0};
  int tweenId{2};
  bool isClamped{false};
  bool isBezier{false};
  bool isCustom{false};
  bool ignoreSpeedBezier{false};
  bool sampledIntegral{false};
  double totalHeight{0.0};
  double speedK{0.0};
  double speedB{0.0};
};

struct ColorEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  float startR{0.0F};
  float startG{0.0F};
  float startB{0.0F};
  float endR{0.0F};
  float endG{0.0F};
  float endB{0.0F};
};

struct TextEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  std::string text;
  std::string endText;
  bool hasEndText{false};
};

struct GifEvent : EasingSpec {
  double startTime{0.0};
  double endTime{0.0};
  double start{0.0};
  double end{0.0};
};

} // namespace rechigros::game
