#include "rechigros/game/Chart.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/game/JudgeLine.hpp"
#include "rechigros/game/Note.hpp"
#include "rechigros/game/NoteGeometry.hpp"
#include "rechigros/render/batch/SpriteBatch.hpp"
#include "rechigros/render/scene/LineFrame.hpp"
#include "rechigros/render/scene/NoteBatch.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

namespace {

using namespace rechigros;

void require(bool condition, const char* message) {
  if (!condition) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

bool close(float first, float second, float epsilon = 1.0e-3F) {
  return std::abs(first - second) <= epsilon;
}

constexpr float kPi = 3.14159265358979323846F;
// floorPosition that yields a 120 RPE-height base distance at 120 bpm.
const double kFloorFactor = game::PGR_HEIGHT * (game::PGR_BEAT / 120.0) * game::RPE_HEIGHT;
// positionX that yields rawX = 675 RPE width units.
const double kPosX675 = 675.0 / (game::PGR_WIDTH * game::RPE_WIDTH);

game::Note makeNote(game::JudgeLine& line, bool above, bool hold = false) {
  game::Note note;
  note.master = &line;
  note.type = hold ? game::NOTE_HOLD : game::NOTE_TAP;
  note.isHold = hold;
  note.isAbove = above;
  note.speed = 1.0;
  note.positionX = kPosX675;
  note.floorPosition = 120.0 / kFloorFactor;
  note.sect = 0.0;
  note.judgeResult = -1;
  note.alpha = 1.0F;
  note.visibleTime = -1.0F;
  if (hold) {
    note.holdEndTime = 10.0;
    note.holdLength = 1.0;
    note.secht = 1.0;
    note.holdEndFloorPosition = note.floorPosition + 1.0 / kFloorFactor;
  }
  return note;
}

render::scene::LineFrame makeFrame(float inclineDeg) {
  render::scene::LineFrame frame;
  frame.valid = true;
  frame.renderable = true;
  frame.noteValid = true;
  frame.x = 0.0F;
  frame.y = 0.0F;
  frame.rotateDeg = 0.0F;
  frame.cosLine = 1.0F;
  frame.sinLine = 0.0F;
  frame.alphaRaw = 1.0F;
  frame.floorPosition = 0.0;
  frame.bpm = 120.0;
  frame.inclineRadians = std::isfinite(inclineDeg) ? inclineDeg * kPi / 180.0F
      : std::numeric_limits<float>::quiet_NaN();
  frame.inclineSinr = std::isfinite(inclineDeg) ? std::sin(inclineDeg * kPi / 180.0F)
      : std::numeric_limits<float>::quiet_NaN();
  frame.visibleMin = -1.0e6F;
  frame.visibleMax = 1.0e6F;
  frame.visiblePad = 0.0F;
  return frame;
}

render::scene::NotePassParams makeParams(bool official) {
  render::scene::NotePassParams params;
  params.stageWidth = 1350.0F;
  params.stageHeight = 900.0F;
  params.noteWidthBase = 100.0F;
  params.scrollSpeed = 1.0F;
  params.officialFormat = official;
  params.chartTimeSec = 0.0;
  params.frameGlobalAlpha = 1.0F;
  params.cullBounds = render::math::Rect{-1.0e6F, -1.0e6F, 2.0e6F, 2.0e6F};
  return params;
}

void constantControl(std::vector<game::JudgeLine::NoteControlPoint>& list, float value) {
  list = {{-1.0e9F, value, 0}, {1.0e9F, value, 0}};
}

// Number of head sprites drawn for one tap note under the given dialect and zero handling.
int headCount(game::RpeDialect dialect, bool official, bool sizeCtlZero, float noteSize,
    float noteXScale, bool parented) {
  game::Chart chart;
  auto line = std::make_unique<game::JudgeLine>();
  line->rpeDialect = dialect;
  line->bpm = 120.0;
  line->father = parented ? 0 : -1;
  line->noteVariantMasks[game::NOTE_TAP] = 1;
  line->notesByType.resize(5);
  if (sizeCtlZero) constantControl(line->noteScaleControls, 0.0F);
  auto note = makeNote(*line, true);
  note.size = noteSize;
  note.xScale = noteXScale;
  line->notesByType[game::NOTE_TAP].push_back(&note);
  chart.judgeLineList.push_back(std::move(line));

  const auto frame = makeFrame(std::numeric_limits<float>::quiet_NaN());
  const auto params = makeParams(official);
  std::vector<render::scene::LineFrame> frames{frame};
  std::vector<int> order{0};
  render::batch::SpriteBatch out;
  render::scene::buildHeadBatch(out, frames, order, chart, game::NOTE_TAP, false, 64.0F, 64.0F, params);
  return out.size();
}

} // namespace

int main() {
  using namespace rechigros;

  // Modern placement formula: 675 raw X, 45 deg incline, 120 distance.
  game::JudgeLine line;
  line.rpeDialect = game::RpeDialect::Next;
  line.bpm = 120.0;
  auto above = makeNote(line, true);
  auto below = makeNote(line, false);
  const float incline45 = 45.0F * kPi / 180.0F;
  const auto pa = game::resolveRpeNotePlacement(above, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45, false);
  const auto pb = game::resolveRpeNotePlacement(below, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45, false);
  require(close(pa.alongLinePx, 555.0F), "modern above along-line 555");
  require(close(pb.alongLinePx, 795.0F), "modern below along-line 795");
  require(close(pa.distancePx, 120.0F) && close(pa.baseDistancePx, 120.0F), "modern distance 120");
  require(close(pa.controlHeight, 120.0F), "modern control height equals raw distance");
  const auto p0 = game::resolveRpeNotePlacement(above, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, 0.0F, false);
  require(close(p0.alongLinePx, 675.0F), "no incline keeps raw X");

  // Parented 16:9 local scale is max(W/1350, H/900).
  game::JudgeLine parented;
  parented.rpeDialect = game::RpeDialect::Next;
  parented.father = 0;
  auto parentNote = makeNote(parented, true);
  const auto pp = game::resolveRpeNotePlacement(parentNote, parented, 0.0, 120.0, 1.0, 1280.0F, 720.0F, incline45, false);
  const float parentScale = 1280.0F / 1350.0F;
  require(close(pp.alongLinePx, 555.0F * parentScale), "parented along-line scale");
  require(close(pp.distancePx, 120.0F * parentScale), "parented distance scale");

  // Control curves feed the modern placement; a hold ignores size and keeps alpha sampling.
  constantControl(line.noteXControls, 0.0F);
  const auto posZero = game::resolveRpeNotePlacement(above, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, 0.0F, false);
  require(close(posZero.alongLinePx, 0.0F), "pos control zero collapses along-line");
  line.noteXControls.clear();
  constantControl(line.noteScaleControls, 0.0F);
  constantControl(line.noteAlphaControls, 0.0F);
  const auto ctl = game::resolveRpeNotePlacement(above, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, 0.0F, false);
  require(close(ctl.sizeControl, 0.0F) && close(ctl.alphaControl, 0.0F), "size/alpha controls sampled");
  auto hold = makeNote(line, true, true);
  const auto holdCtl = game::resolveRpeNotePlacement(hold, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45, false);
  require(close(holdCtl.sizeControl, 1.0F), "modern hold ignores size control");
  require(close(holdCtl.shear, 0.0F), "modern hold has no shear");
  const auto holdStarted = game::resolveRpeNotePlacement(hold, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45, true);
  require(close(holdStarted.distancePx, 0.0F) && close(holdStarted.controlHeight, 0.0F),
      "started hold samples alpha at the offset");
  line.noteScaleControls.clear();
  line.noteAlphaControls.clear();

  // Zero-speed note still samples controls at the offset distance.
  auto zeroSpeed = makeNote(line, true);
  zeroSpeed.speed = 0.0;
  zeroSpeed.yOffset = 0.5F;
  const auto zs = game::resolveRpeNotePlacement(zeroSpeed, line, 0.0, 120.0, 1.0, 1350.0F, 900.0F, 0.0F, false);
  require(close(zs.distancePx, 0.0F), "zero speed collapses distance");
  require(close(zs.controlHeight, 120.0F + 0.5F * game::RPE_HEIGHT),
      "zero speed still samples controls at base plus offset");

  // resolveNoteGeometry delegates to the helper only for Next non-hold notes.
  const auto geoNext = game::resolveNoteGeometry(above, line, std::numeric_limits<float>::quiet_NaN(),
      0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45);
  require(close(geoNext.alongLineOffsetPx, 555.0F), "Next judge geometry along-line");
  require(close(geoNext.visualDistancePx, 120.0F), "Next judge geometry distance");
  game::JudgeLine legacy;
  legacy.rpeDialect = game::RpeDialect::Legacy;
  auto legacyNote = makeNote(legacy, true);
  const auto geoLegacy = game::resolveNoteGeometry(legacyNote, legacy, std::sin(incline45),
      0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45);
  require(!close(geoLegacy.alongLineOffsetPx, 555.0F), "Legacy keeps its own geometry");
  const auto geoHold = game::resolveNoteGeometry(hold, line, std::numeric_limits<float>::quiet_NaN(),
      0.0, 120.0, 1.0, 1350.0F, 900.0F, incline45);
  require(!close(geoHold.alongLineOffsetPx, 555.0F), "Next hold keeps legacy judge geometry");

  // noteHeadPose uses the modern placement for a Next tap.
  const auto frame = makeFrame(45.0F);
  const auto params = makeParams(false);
  const auto pose = render::scene::noteHeadPose(above, frame, params);
  require(pose.valid && close(pose.x, 555.0F), "noteHeadPose modern X");
  require(close(pose.y, -120.0F), "noteHeadPose modern above Y");

  // Zero handling is isolated by dialect: RPE hides zero scale/size, Auto keeps the fallback.
  require(headCount(game::RpeDialect::Next, false, false, 1.0F, 1.0F, false) == 1, "Next normal note drawn");
  require(headCount(game::RpeDialect::Next, false, true, 1.0F, 1.0F, false) == 0, "Next size control zero hides");
  require(headCount(game::RpeDialect::Next, false, false, 0.0F, 1.0F, false) == 0, "Next zero size hides");
  require(headCount(game::RpeDialect::Next, false, false, 1.0F, 0.0F, false) == 0, "Next zero xScale hides");
  require(headCount(game::RpeDialect::Legacy, false, true, 1.0F, 1.0F, false) == 0, "Legacy size control zero hides");
  require(headCount(game::RpeDialect::Auto, true, true, 1.0F, 1.0F, false) == 1, "official zero size control falls back");
  require(headCount(game::RpeDialect::Auto, false, true, 1.0F, 1.0F, false) == 1, "PEC/plain zero size control falls back");
  require(headCount(game::RpeDialect::Auto, false, false, 0.0F, 1.0F, false) == 1, "PEC/plain zero size falls back");
  require(headCount(game::RpeDialect::Next, false, false, 1.0F, 1.0F, true) == 1, "parented Next note not mis-culled");

  // Hold hit-effect pose stays on the protected path for every dialect.
  game::JudgeLine::State state;
  state.floorPosition = 0.0;
  state.rotateDeg = 0.0F;
  state.xNorm = 0.0F;
  state.yNorm = 0.0F;
  state.inclineRadians = incline45;
  state.inclineSinr = std::sin(incline45);
  const auto holdNext = game::resolveHoldHeadEffectPose(hold, line, state, 0.0, 1.0, 0.0F, 0.0F, 1350.0F, 900.0F);
  const auto holdLegacy = game::resolveHoldHeadEffectPose(hold, legacy, state, 0.0, 1.0, 0.0F, 0.0F, 1350.0F, 900.0F);
  require(holdNext.valid && holdLegacy.valid, "hold effect poses valid");
  require(close(holdNext.x, holdLegacy.x) && close(holdNext.y, holdLegacy.y),
      "hold effect pose identical across dialects");
  const auto noteEffect = game::resolveNoteHeadEffectPose(above, line, state, 0.0, 1.0, 0.0F, 0.0F, 1350.0F, 900.0F);
  require(noteEffect.valid && close(noteEffect.x, 555.0F), "Next non-hold effect uses modern placement");

  std::cout << "RpeGeometryTests PASS\n";
  return 0;
}
