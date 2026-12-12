#include "rechigros/game/NoteGeometry.hpp"

#include "rechigros/game/GameConstants.hpp"
#include "rechigros/game/JudgeLine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace rechigros::game {
namespace {
constexpr double PI = 3.14159265358979323846;
} // namespace

float speedFor(const Note& note, double scrollSpeed, SpeedBasis basis) noexcept {
  switch (basis) {
    case SpeedBasis::Render:
      return static_cast<float>((note.useOfficialSpeed ? 1.0 : note.speed) * scrollSpeed);
    case SpeedBasis::Control:
      return static_cast<float>((note.isHold && note.useOfficialSpeed ? 1.0 : note.speed) * scrollSpeed);
    case SpeedBasis::Judge:
      return static_cast<float>(note.speed * scrollSpeed);
  }
  return static_cast<float>(note.speed * scrollSpeed);
}

float renderSpeed(const Note& note, double scrollSpeed) noexcept {
  return speedFor(note, scrollSpeed, SpeedBasis::Render);
}

float controlSpeed(const Note& note, double scrollSpeed) noexcept {
  return speedFor(note, scrollSpeed, SpeedBasis::Control);
}

float judgeSpeed(const Note& note, double scrollSpeed) noexcept {
  return speedFor(note, scrollSpeed, SpeedBasis::Judge);
}

float applyYControlScale(float baseFpPx, float yControl) noexcept {
  return std::isfinite(yControl) ? baseFpPx * yControl : baseFpPx;
}

float rpeControlHeightFromBasePx(float baseFpPx, float yOffset, double visualSpeed,
    float stageAspect, float stageHeight) noexcept {
  if (!std::isfinite(baseFpPx) || !std::isfinite(stageAspect) || !std::isfinite(stageHeight)
      || !std::isfinite(visualSpeed) || stageHeight == 0.0F || std::abs(visualSpeed) < 1e-9) {
    return std::isfinite(yOffset) ? yOffset * RPE_HEIGHT : 0.0F;
  }
  const auto yOffsetRpe = yOffset * RPE_HEIGHT;
  const auto height = yOffsetRpe + baseFpPx * stageAspect * RPE_HEIGHT
      / (stageHeight * static_cast<float>(visualSpeed));
  return std::isfinite(height) ? height : (std::isfinite(yOffset) ? yOffsetRpe : 0.0F);
}

float calcInclineValue(float inclineSin, float baseFpPx, float transYPx,
    float stageAspect, float stageHeight) noexcept {
  const auto parameter = (baseFpPx * stageAspect + transYPx) * RPE_HEIGHT / (stageHeight * 360.0F);
  auto value = 1.0F - inclineSin * parameter;
  if (!std::isfinite(value) || value == 0.0F) value = 1.0F;
  return value;
}

float combineInclineSinr(float baseSinr, float skewDegrees) noexcept {
  const bool hasBase = std::isfinite(baseSinr);
  const bool hasSkew = std::isfinite(skewDegrees) && std::abs(skewDegrees) > 1e-6F;
  if (!hasBase && !hasSkew) return std::numeric_limits<float>::quiet_NaN();
  auto radians = hasBase ? std::asin(std::clamp(baseSinr, -1.0F, 1.0F)) : 0.0;
  if (hasSkew) radians += static_cast<double>(skewDegrees) * PI / 180.0;
  return static_cast<float>(std::sin(radians));
}

float yOffsetToTransYPx(float yOffset, double, float stageHeight) noexcept {
  return yOffset * stageHeight;
}

float sanitizeJudgeArea(float area) noexcept {
  if (!std::isfinite(area) || area <= 0.0F) return 1.0F;
  return std::max(1e-4F, area);
}

RpeNotePlacement resolveRpeNotePlacement(const Note& note, const JudgeLine& line,
    double lineFloorPosition, double lineBpm, double scrollSpeed,
    float stageWidth, float stageHeight, float inclineRadians, bool holdStarted) noexcept {
  RpeNotePlacement placement;
  if (!(stageWidth > 1e-6F) || !(stageHeight > 1e-6F)) return placement;
  const double bpm = lineBpm > 0.0 ? lineBpm : 120.0;
  const double base = (note.floorPosition - lineFloorPosition) * PGR_HEIGHT
      * (PGR_BEAT / bpm) * RPE_HEIGHT;
  const double distance = (note.isHold && holdStarted ? 0.0 : base) + note.yOffset * RPE_HEIGHT;
  placement.controlHeight = static_cast<float>(distance);
  const bool parented = line.father >= 0;
  const double scaleX = parented ? std::max(stageWidth / RPE_WIDTH, stageHeight / RPE_HEIGHT)
      : stageWidth / RPE_WIDTH;
  const double scaleY = parented ? scaleX : stageHeight / RPE_HEIGHT;
  const double speed = note.speed * scrollSpeed;
  const double rawX = note.positionX * static_cast<double>(PGR_WIDTH) * RPE_WIDTH;
  const float pos = note.isHold ? 1.0F
      : line.calcNoteControl(placement.controlHeight, JudgeLine::NOTE_CTRL_X, 1.0F);
  const float y = note.isHold ? 1.0F
      : line.calcNoteControl(placement.controlHeight, JudgeLine::NOTE_CTRL_Y, 1.0F);
  double horizontal = rawX * pos;
  if (!note.isHold && std::isfinite(inclineRadians) && std::abs(inclineRadians) > 0.01 * PI / 180.0) {
    horizontal -= std::tan(rawX / 675.0 * inclineRadians) * distance * speed
        * (note.isAbove ? 1.0 : -1.0);
  }
  placement.baseDistancePx = static_cast<float>(base * speed * scaleY);
  placement.distancePx = static_cast<float>(distance * speed * y * scaleY);
  placement.alongLinePx = static_cast<float>(horizontal * scaleX);
  placement.sizeControl = note.isHold ? 1.0F
      : line.calcNoteControl(placement.controlHeight, JudgeLine::NOTE_CTRL_SCALE, 1.0F);
  placement.alphaControl = line.calcNoteControl(placement.controlHeight, JudgeLine::NOTE_CTRL_ALPHA, 1.0F);
  if (!note.isHold) {
    const float skew = line.calcNoteControl(placement.controlHeight, JudgeLine::NOTE_CTRL_SKEW, 0.0F);
    placement.shear = static_cast<float>(std::tan(rawX * skew * PI / 180.0));
  }
  return placement;
}

NoteGeometry resolveNoteGeometry(const Note& note, const JudgeLine& line, float stateInclineSinr,
    double lineFloorPosition, double lineBpm, double scrollSpeed,
    float stageWidth, float stageHeight, float inclineRadians) {
  NoteGeometry geometry;
  if (!(stageHeight > 1e-6F)) return geometry;
  if (line.rpeDialect == RpeDialect::Next && !note.isHold) {
    const auto placement = resolveRpeNotePlacement(note, line, lineFloorPosition, lineBpm,
        scrollSpeed, stageWidth, stageHeight, inclineRadians, false);
    geometry.baseDistancePx = placement.baseDistancePx;
    geometry.transYPx = note.yOffset * stageHeight;
    geometry.controlHeight = placement.controlHeight;
    geometry.visualDistancePx = placement.distancePx;
    geometry.inclineValue = 1.0F;
    geometry.alongLineOffsetPx = placement.alongLinePx;
    return geometry;
  }
  const auto stageAspect = stageWidth / stageHeight;
  const auto bpm = lineBpm > 0.0 ? lineBpm : 120.0;
  const auto speed = static_cast<double>(controlSpeed(note, scrollSpeed));

  geometry.baseDistancePx = static_cast<float>((note.floorPosition - lineFloorPosition) * PGR_HEIGHT
      * (PGR_BEAT / bpm) * stageHeight * speed);
  geometry.transYPx = yOffsetToTransYPx(note.yOffset, speed, stageHeight);
  geometry.controlHeight = rpeControlHeightFromBasePx(geometry.baseDistancePx, note.yOffset, speed,
      stageAspect, stageHeight);

  const auto yControl = line.calcNoteControl(geometry.controlHeight, JudgeLine::NOTE_CTRL_Y, 1.0F);
  const auto baseWithControl = applyYControlScale(geometry.baseDistancePx, yControl);
  geometry.visualDistancePx = baseWithControl + geometry.transYPx;

  const auto skewControl = line.calcNoteControl(geometry.controlHeight, JudgeLine::NOTE_CTRL_SKEW, 0.0F);
  const auto inclineSin = combineInclineSinr(stateInclineSinr, skewControl);
  if (std::isfinite(inclineSin)) {
    geometry.inclineValue = calcInclineValue(inclineSin, baseWithControl, geometry.transYPx,
        stageAspect, stageHeight);
  }

  auto offset = static_cast<float>(note.positionX * PGR_WIDTH * stageWidth);
  if (!note.isHold) {
    offset *= geometry.inclineValue;
    const auto xControl = line.calcNoteControl(geometry.controlHeight, JudgeLine::NOTE_CTRL_X, 1.0F);
    if (std::isfinite(xControl) && xControl != 0.0F) offset *= xControl;
  }
  geometry.alongLineOffsetPx = offset;
  return geometry;
}

namespace {
HoldHeadEffectPose resolveHeadEffectPose(const Note& note, const JudgeLine& line,
    const JudgeLine::State& state, double timeSec, double scrollSpeed,
    float stageX, float stageY, float stageWidth, float stageHeight, bool pinLate) noexcept {
  HoldHeadEffectPose pose;
  if (!(stageHeight > 1e-6F)) return pose;

  const float stageAspect = stageWidth / stageHeight;
  const double bpm = line.bpm > 0.0 ? line.bpm : 120.0;
  const double speed = static_cast<double>(renderSpeed(note, scrollSpeed));
  const float transYPx = yOffsetToTransYPx(note.yOffset, speed, stageHeight);
  const bool onLine = pinLate && timeSec > note.sect;
  float visualFp = transYPx;
  float offsetX = static_cast<float>(note.positionX * PGR_WIDTH * stageWidth);

  if (!onLine) {
    const float baseFp = static_cast<float>((note.floorPosition - state.floorPosition) * PGR_HEIGHT
        * (PGR_BEAT / bpm) * stageHeight * speed);
    const float controlHeight = rpeControlHeightFromBasePx(
        baseFp, note.yOffset, speed, stageAspect, stageHeight);
    const float yControl = line.calcNoteControl(controlHeight, JudgeLine::NOTE_CTRL_Y, 1.0F);
    const float baseWithControl = applyYControlScale(baseFp, yControl);
    visualFp = baseWithControl + transYPx;

    if (!note.isHold) {
      const float skewControl =
          line.calcNoteControl(controlHeight, JudgeLine::NOTE_CTRL_SKEW, 0.0F);
      const float inclineSin = combineInclineSinr(state.inclineSinr, skewControl);
      if (std::isfinite(inclineSin)) {
        offsetX *= calcInclineValue(inclineSin, baseWithControl, transYPx, stageAspect, stageHeight);
      }
      const float xControl = line.calcNoteControl(controlHeight, JudgeLine::NOTE_CTRL_X, 1.0F);
      if (std::isfinite(xControl) && xControl != 0.0F) offsetX *= xControl;
    }
  }

  const float lineX = stageX + state.xNorm * stageWidth;
  const float lineY = stageY + state.yNorm * stageHeight;
  const double radians = static_cast<double>(state.rotateDeg) * PI / 180.0;
  const float cosLine = static_cast<float>(std::cos(radians));
  const float sinLine = static_cast<float>(std::sin(radians));
  const float noteX = lineX + offsetX * cosLine;
  const float noteY = lineY + offsetX * sinLine;
  const float dirX = note.isAbove ? sinLine : -sinLine;
  const float dirY = note.isAbove ? -cosLine : cosLine;

  pose.valid = true;
  pose.x = noteX + visualFp * dirX;
  pose.y = noteY + visualFp * dirY;
  pose.rotationDeg = state.rotateDeg + (note.isAbove ? 0.0F : 180.0F);
  return pose;
}
} // namespace

HoldHeadEffectPose resolveHoldHeadEffectPose(const Note& note, const JudgeLine& line,
    const JudgeLine::State& state, double timeSec, double scrollSpeed,
    float stageX, float stageY, float stageWidth, float stageHeight) noexcept {
  return resolveHeadEffectPose(note, line, state, timeSec, scrollSpeed,
      stageX, stageY, stageWidth, stageHeight, true);
}

HoldHeadEffectPose resolveNoteHeadEffectPose(const Note& note, const JudgeLine& line,
    const JudgeLine::State& state, double timeSec, double scrollSpeed,
    float stageX, float stageY, float stageWidth, float stageHeight) noexcept {
  if (line.rpeDialect == RpeDialect::Next && !note.isHold && stageHeight > 1e-6F) {
    const auto placement = resolveRpeNotePlacement(note, line, state.floorPosition, line.bpm,
        scrollSpeed, stageWidth, stageHeight, state.inclineRadians, false);
    const float lineX = stageX + state.xNorm * stageWidth;
    const float lineY = stageY + state.yNorm * stageHeight;
    const double radians = static_cast<double>(state.rotateDeg) * PI / 180.0;
    const float cosLine = static_cast<float>(std::cos(radians));
    const float sinLine = static_cast<float>(std::sin(radians));
    const float noteX = lineX + placement.alongLinePx * cosLine;
    const float noteY = lineY + placement.alongLinePx * sinLine;
    const float dirX = note.isAbove ? sinLine : -sinLine;
    const float dirY = note.isAbove ? -cosLine : cosLine;
    HoldHeadEffectPose pose;
    pose.valid = true;
    pose.x = noteX + placement.distancePx * dirX;
    pose.y = noteY + placement.distancePx * dirY;
    pose.rotationDeg = state.rotateDeg + (note.isAbove ? 0.0F : 180.0F);
    return pose;
  }
  return resolveHeadEffectPose(note, line, state, timeSec, scrollSpeed,
      stageX, stageY, stageWidth, stageHeight, false);
}
} // namespace rechigros::game
