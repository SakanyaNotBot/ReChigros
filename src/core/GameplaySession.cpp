#include "rechigros/game/GameplaySession.hpp"

#include "rechigros/game/GameConstants.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace rechigros::game {
namespace {
constexpr double DRAG_MISS_THRESHOLD = 0.100;
constexpr double HOLD_TAIL_EARLY_SETTLE = 0.220;
constexpr int HOLD_SAFE_FRAME_INIT = 2;
constexpr float JUDGE_DISTANCE_Y_SCALE = 2.2F;
constexpr double PI = 3.14159265358979323846;

// Notes further ahead than this are never candidates.
constexpr double HORIZON_SEC = 1.5;

// An autoplay note reaches the audio timeline this far ahead of its own frame, so the mixer
// holds it before it writes that frame. The lead covers one mixer block plus one frame at the
// fastest playback speed.
constexpr double AUTOPLAY_SOUND_LEAD_SEC = 0.300;

// Spatial radii in positionX space.
constexpr float RADIUS_DRAG_PRIME = 2.1F;
constexpr float RADIUS_FLICK_PRIME = 2.1F;
constexpr float RADIUS_HOLD_BODY = 1.9F;
constexpr float RADIUS_SPATIAL_LIMIT = 1.9F;
} // namespace

void GameplaySession::setChart(Chart* chart, bool challengeMode) {
  chart_ = chart;
  challengeMode_ = challengeMode;
  judgeCursor_ = 0;
  autoNoteIndex_ = 0;
  autoSoundIndex_ = 0;
  challengeTimeSum_ = 0.0;
  frameTimeIndex_ = frameTimeCount_ = 0;
  challengeTimingStarted_ = false;
  frameTimes_.fill(0.0);
  hasUpdateTime_ = false;
  lastUpdateTimeSec_ = 0.0;
  soundEvents_.clear();
  emittedHeads_.assign(chart_ ? chart_->allNotesSorted.size() : 0, false);
  soundEpoch_ = 0;
  scheduledSounds_.assign(chart_ && primedSoundSink_ ? chart_->allNotesSorted.size() : 0, false);
  judgementEvents_.clear();
  cancelInputs();
  if (chart_) chart_->resetRuntime();
  blocks_ = chart_ ? chart_->blockAreaList : std::vector<OfficialBlock>{};
  for (auto& block : blocks_) block.resetRuntime();
  rpeNoiseRuntimes_.clear();
  rpeNoiseSamples_.clear();
  if (chart_ != nullptr) {
    rpeNoiseRuntimes_.reserve(chart_->rpeNoiseAreas.size());
    for (const auto& area : chart_->rpeNoiseAreas) rpeNoiseRuntimes_.emplace_back(area);
    rpeNoiseSamples_.resize(rpeNoiseRuntimes_.size());
  }
  blockWindowOrder_.resize(blocks_.size());
  for (std::size_t index = 0; index < blockWindowOrder_.size(); ++index) {
    blockWindowOrder_[index] = index;
  }
  std::stable_sort(blockWindowOrder_.begin(), blockWindowOrder_.end(), [this](std::size_t first,
      std::size_t second) {
    return blocks_[first].appearTime < blocks_[second].appearTime;
  });
  blockWindowActive_.clear();
  blockWindowActive_.reserve(blocks_.size());
  blockWindowCursor_ = 0;
  blockWindowTimeSec_ = -1.0e300;
  blockWindowReady_ = true;
  blockedTouchIds_.clear();
  blockedTouches_.clear();
  blockedTouchPulseSec_ = -1.0;
  // A restarted or seeked run starts a new recording, and a replay restarts from its first
  // entry. The recording mode itself survives, because it belongs to the session settings.
  replayCursor_ = 0;
  recordedHoldPressNotes_.clear();
  holdFxNotes_.clear();
  activeHolds_.clear();
  holdBodyBursts_.clear();
  holdHeadBursts_.clear();
  if (replayRecording_) recordedReplay_.clear();
  judgement_.reset(chart_ ? static_cast<int>(chart_->allNotesSorted.size()) : 0, challengeMode);
  judgement_.setAutoplay(autoplay_);
  judgement_.setReplayPlayback(replayPlayback_);
  if (autoplay_) judgement_.setHitOffsetIndicatorEnabled(false);
}

void GameplaySession::setViewport(Viewport viewport) noexcept {
  viewport.width = std::max(1.0F, viewport.width);
  viewport.height = std::max(1.0F, viewport.height);
  if (!std::isfinite(viewport.targetAspect) || viewport.targetAspect <= 0.0F) {
    viewport.targetAspect = 16.0F / 9.0F;
  }
  if (!std::isfinite(viewport.scrollSpeed)) viewport.scrollSpeed = 1.0F;
  if (!std::isfinite(viewport.keyScale) || viewport.keyScale <= 0.0F) viewport.keyScale = 1.0F;
  viewport_ = viewport;
}

void GameplaySession::setAutoplay(bool value) noexcept {
  if (autoplay_ != value) clearKeyPresses();
  autoplay_ = value;
  judgeCursor_ = 0;
  autoNoteIndex_ = 0;
  autoSoundIndex_ = 0;
  judgement_.setAutoplay(value);
  if (value) judgement_.setHitOffsetIndicatorEnabled(false);
}

GameplaySession::Stage GameplaySession::stage() const noexcept {
  Stage result;
  result.aspect = viewport_.targetAspect;
  result.width = viewport_.width;
  result.height = result.width / result.aspect;
  if (result.height > viewport_.height) {
    result.height = viewport_.height;
    result.width = result.height * result.aspect;
  }
  result.left = (viewport_.width - result.width) * 0.5F;
  result.top = (viewport_.height - result.height) * 0.5F;
  return result;
}

float GameplaySession::fingerWorldScale() const noexcept {
  auto scale = viewport_.height * 0.1F;
  if (!std::isfinite(scale) || scale <= 1e-6F) scale = stage().height * 0.1F;
  return std::isfinite(scale) && scale > 1e-6F ? scale : 1.0F;
}

void GameplaySession::touchDown(std::int64_t id, float x, float y, bool started) {
  const auto scale = fingerWorldScale();
  auto touch = std::make_unique<Touch>(x, y, x / scale, (viewport_.height - y) / scale);
  // A finger that was already on the glass when the pause began is seated without a fresh
  // press edge: it can hold a body and catch a drag, but it does not click a tap note that
  // happens to sit under it at the resume point.
  touch->started = started;
  touches_[id] = std::move(touch);
}

void GameplaySession::touchMove(std::int64_t id, float x, float y) noexcept {
  const auto found = touches_.find(id);
  if (found == touches_.end()) return;
  found->second->x = x;
  found->second->y = y;
  const auto scale = fingerWorldScale();
  found->second->flick.move(x / scale, (viewport_.height - y) / scale);
}

void GameplaySession::touchUp(std::int64_t id) noexcept {
  touches_.erase(id);
  blockedTouchIds_.erase(id);
  std::erase_if(blockedTouches_, [id](const BlockedTouch& touch) { return touch.id == id; });
  if (blockedTouches_.empty()) blockedTouchPulseSec_ = -1.0;
}

void GameplaySession::cancelTouches() noexcept {
  touches_.clear();
  blockedTouchIds_.clear();
  blockedTouches_.clear();
  blockedTouchPulseSec_ = -1.0;
}

void GameplaySession::settleTouches() noexcept {
  for (auto& [id, touch] : touches_) {
    (void)id;
    touch->started = false;
    touch->flick.settleAtCurrentPosition();
  }
}

void GameplaySession::keyDown(int key, bool started) noexcept {
  if (key < 0 || key >= KEY_COUNT) return;
  const auto index = static_cast<std::size_t>(key);
  if (heldKeys_.test(index)) return;
  heldKeys_.set(index);
  if (started) ++pendingKeyPresses_;
}

void GameplaySession::keyUp(int key) noexcept {
  if (key < 0 || key >= KEY_COUNT) return;
  heldKeys_.reset(static_cast<std::size_t>(key));
}

void GameplaySession::cancelInputs() noexcept {
  cancelTouches();
  heldKeys_.reset();
  clearKeyPresses();
}

void GameplaySession::settleInputs() noexcept {
  settleTouches();
  clearKeyPresses();
}

NoteGeometry GameplaySession::geometryFor(const Note& note, const JudgeLine::State& state,
    const Stage& view) const noexcept {
  auto* line = note.master;
  if (!line) return {};
  return resolveNoteGeometry(note, *line, state.inclineSinr, state.floorPosition, line->bpm,
      viewport_.scrollSpeed, view.width, view.height, state.inclineRadians);
}

float GameplaySession::effectiveJudgeArea(const Note& note, double chartTime) const noexcept {
  const auto view = stage();
  auto area = sanitizeJudgeArea(note.judgeArea);
  auto* line = note.master;
  if (!line || line->noteJudgeAreaControls.empty()) return area;
  const auto state = line->fillState(chartTime, view.aspect);
  const auto geometry = geometryFor(note, state, view);
  const auto control = line->calcNoteControl(geometry.controlHeight, JudgeLine::NOTE_CTRL_JUDGE_AREA, 1.0F);
  if (std::isfinite(control) && control > 0.0F) area *= control;
  return sanitizeJudgeArea(area);
}

float GameplaySession::touchPosition(const Note& note, float x, float y, double chartTime) const noexcept {
  auto* line = note.master;
  if (!line) return std::numeric_limits<float>::max();
  const auto view = stage();
  if (chart_ != nullptr && chart_->rpeCamera.available()) {
    const auto camera = chart_->rpeCamera.sample(chartTime);
    const auto point = camera.planeAt(x, y, viewport_.width, viewport_.height,
        view.height / 900.0F);
    if (!point) return std::numeric_limits<float>::max();
    const float scale = view.height / 900.0F;
    x = view.left + view.width * 0.5F + static_cast<float>((*point)[0] * scale);
    y = view.top + view.height * 0.5F - static_cast<float>((*point)[1] * scale);
  }
  const auto state = line->fillState(chartTime, view.aspect);
  const auto lineX = view.left + state.xNorm * view.width;
  const auto lineY = view.top + state.yNorm * view.height;
  const auto radians = state.rotateDeg * PI / 180.0;
  const auto cosine = static_cast<float>(std::cos(radians));
  const auto sine = static_cast<float>(std::sin(radians));
  const auto alongPixels = (x - lineX) * cosine + (y - lineY) * sine;

  // Incline and X control only shape non-hold notes; a hold keeps its raw offset.
  const auto geometry = geometryFor(note, state, view);
  const auto notePixels = note.isHold
      ? static_cast<float>(note.positionX * PGR_WIDTH * view.width)
      : geometry.alongLineOffsetPx;

  const auto scale = JudgementEngine::judgePositionScalePx(viewport_.height, view.height, view.width);
  return std::abs(alongPixels / scale - notePixels / scale) / effectiveJudgeArea(note, chartTime);
}

float GameplaySession::judgeDistance(const Note& note, float x, float y, double chartTime) const noexcept {
  return judgeDistanceFromPosition(note, x, y, chartTime,
      touchPosition(note, x, y, chartTime));
}

float GameplaySession::judgeDistanceFromPosition(const Note& note, float x, float y,
    double chartTime, float position) const noexcept {
  auto* line = note.master;
  if (!line) return std::numeric_limits<float>::max();
  const auto view = stage();
  if (chart_ != nullptr && chart_->rpeCamera.available()) {
    const auto camera = chart_->rpeCamera.sample(chartTime);
    const auto point = camera.planeAt(x, y, viewport_.width, viewport_.height,
        view.height / 900.0F);
    if (!point) return std::numeric_limits<float>::max();
    const float scale = view.height / 900.0F;
    x = view.left + view.width * 0.5F + static_cast<float>((*point)[0] * scale);
    y = view.top + view.height * 0.5F - static_cast<float>((*point)[1] * scale);
  }
  const auto state = line->fillState(chartTime, view.aspect);
  const auto lineX = view.left + state.xNorm * view.width;
  const auto lineY = view.top + state.yNorm * view.height;
  const auto radians = state.rotateDeg * PI / 180.0;
  const auto sine = static_cast<float>(std::sin(radians));
  const auto cosine = static_cast<float>(std::cos(radians));
  if (!std::isfinite(position)) return std::numeric_limits<float>::max();
  const auto dx = x - lineX;
  const auto dy = y - lineY;
  const auto scale = JudgementEngine::judgePositionScalePx(viewport_.height, view.height, view.width);
  const auto perpendicular = (-dx * sine + dy * cosine) / scale;
  return position + std::abs(perpendicular / JUDGE_DISTANCE_Y_SCALE);
}

void GameplaySession::setLiveSoundSink(LiveSoundSink sink, PrimedSoundSink schedule) {
  liveSoundSink_ = std::move(sink);
  primedSoundSink_ = std::move(schedule);
  scheduledSounds_.assign(chart_ && primedSoundSink_ ? chart_->allNotesSorted.size() : 0, false);
}

void GameplaySession::schedulePrimedSound(const Note& note) {
  const auto index = static_cast<std::size_t>(note.sortedIndex);
  if (soundEpoch_ && index < scheduledSounds_.size() && !scheduledSounds_[index]
      && primedSoundSink_(note, soundEpoch_)) scheduledSounds_[index] = true;
}

void GameplaySession::emitHitSound(const Note& note, int type) {
  const auto index = static_cast<std::size_t>(note.sortedIndex);
  // A note already handed to the audio timeline sounds there, on its own frame.
  if (index < scheduledSounds_.size() && scheduledSounds_[index]) return;
  if (!autoplay_ && !replayPlayback_ && index < emittedHeads_.size()) {
    if (emittedHeads_[index]) return;
    emittedHeads_[index] = true;
  }
  if (liveSoundSink_ && !autoplay_ && !replayPlayback_) liveSoundSink_(type, note.hitSound);
  else soundEvents_.push_back({type, note.hitSound, note.sortedIndex});
}

void GameplaySession::activateHold(Note& note, bool perfect, double chartTime, double diff,
    bool recordPress) noexcept {
  note.holdActive = true;
  note.holdPerfect = perfect;
  note.holdPreJudge = false;
  note.holdFxActive = true;
  note.holdUpTimeSec = std::numeric_limits<double>::infinity();
  note.holdDiffSec = diff;
  note.safeFrame = HOLD_SAFE_FRAME_INIT;
  note.clicked = true;
  note.holdBroken = false;
  // The body burst timer restarts with the head, and the hold joins the small set the
  // per-frame burst work walks instead of scanning the whole chart.
  note.holdFxTimerSec = 0.0;
  if (std::find(holdFxNotes_.begin(), holdFxNotes_.end(), &note) == holdFxNotes_.end()) {
    holdFxNotes_.push_back(&note);
  }
  const auto activePosition = std::lower_bound(activeHolds_.begin(), activeHolds_.end(), &note,
      [](const Note* first, const Note* second) { return first->sortedIndex < second->sortedIndex; });
  if (activePosition == activeHolds_.end() || *activePosition != &note) {
    activeHolds_.insert(activePosition, &note);
  }
  const auto judgement = perfect ? JudgementEngine::Judgement::Perfect
                                 : JudgementEngine::Judgement::Good;
  judgement_.recordOffset(note, judgement, diff, true);
  judgement_.recordIndicator(note, judgement, diff, true);
  emitHitSound(note, NOTE_TAP);
  // The head burst spawns at the moment and place the head was hit; the
  // renderer resolves that position from the line state of the judged frame.
  holdHeadBursts_.push_back({note.sortedIndex, chartTime, perfect});
  if (recordPress) recordHoldPress(note, perfect, diff);
}

bool GameplaySession::commitNote(Note& note, JudgementEngine::Judgement judgement,
    double diff, double time, bool emitSound) noexcept {
  const auto committed = judgement_.commit(note, judgement, diff, time);
  if (committed) {
    judgementEvents_.push_back({note.sortedIndex, static_cast<int>(judgement), time});
    const auto index = static_cast<std::size_t>(note.sortedIndex);
    if (emitSound && note.type != NOTE_HOLD && JudgementEngine::isHit(judgement)
        && (index >= scheduledSounds_.size() || !scheduledSounds_[index])) {
      emitHitSound(note, note.type);
    }
    recordJudgement(note, judgement, diff, time);
  }
  return committed;
}

void GameplaySession::recordJudgement(const Note& note, JudgementEngine::Judgement judgement,
    double diffSec, double chartTimeSec) {
  if (!replayRecording_ || note.sortedIndex < 0) return;
  ReplayJudgement entry;
  switch (note.type) {
    case NOTE_TAP: entry.type = ReplayJudgement::Type::Tap; break;
    case NOTE_DRAG: entry.type = ReplayJudgement::Type::Drag; break;
    case NOTE_HOLD: entry.type = ReplayJudgement::Type::HoldRelease; break;
    case NOTE_FLICK: entry.type = ReplayJudgement::Type::Flick; break;
    default: entry.type = ReplayJudgement::Type::Tap; break;
  }
  entry.noteIndex = note.sortedIndex;
  entry.judgement = static_cast<int>(judgement);
  // A hold release and a miss are timed at the frame they happened; every other judgement
  // is timed at the moment the note was actually hit, which is the note time minus the
  // signed timing delta.
  const bool atFrameTime = entry.type == ReplayJudgement::Type::HoldRelease
      || judgement == JudgementEngine::Judgement::Miss;
  entry.timeSec = atFrameTime
      ? chartTimeSec
      : JudgementEngine::chartTimeForJudgementDiff(note, diffSec, chartTimeSec);
  recordedReplay_.push_back(entry);
}

void GameplaySession::recordHoldPress(const Note& note, bool perfect, double diffSec) {
  if (!replayRecording_ || note.sortedIndex < 0) return;
  if (!recordedHoldPressNotes_.insert(note.sortedIndex).second) return;
  ReplayJudgement entry;
  entry.type = ReplayJudgement::Type::HoldPress;
  entry.noteIndex = note.sortedIndex;
  entry.judgement = perfect ? static_cast<int>(JudgementEngine::Judgement::Perfect)
                            : static_cast<int>(JudgementEngine::Judgement::Good);
  entry.timeSec = JudgementEngine::chartTimeForJudgementDiff(note, diffSec, note.sect);
  recordedReplay_.push_back(entry);
}

void GameplaySession::recordMissingHoldPresses() {
  if (!replayRecording_ || chart_ == nullptr) return;
  for (auto* note : activeHolds_) {
    if (note->type != NOTE_HOLD || !note->holdActive) continue;
    recordHoldPress(*note, note->holdPerfect, note->holdDiffSec);
  }
}

bool GameplaySession::touchBlocked(std::int64_t id) const noexcept {
  return blockedTouchIds_.find(id) != blockedTouchIds_.end();
}

std::vector<GameplaySession::BlockedTouch> GameplaySession::liveTouches() const {
  std::vector<BlockedTouch> result;
  result.reserve(touches_.size());
  for (const auto& [id, touch] : touches_) {
    if (touch != nullptr) result.push_back({id, touch->x, touch->y});
  }
  return result;
}

std::size_t GameplaySession::copyLiveTouches(std::span<BlockedTouch> output) const noexcept {
  std::size_t count = 0;
  for (const auto& [id, touch] : touches_) {
    if (touch == nullptr) continue;
    if (count == output.size()) break;
    output[count++] = {id, touch->x, touch->y};
  }
  return count;
}

void GameplaySession::fillBlockedTouchPositions(
    std::vector<std::array<float, 2>>& output) const {
  output.clear();
  output.reserve(blockedTouches_.size());
  for (const auto& touch : blockedTouches_) output.push_back({touch.x, touch.y});
}

std::vector<std::array<float, 2>> GameplaySession::blockedTouchPositions() const {
  std::vector<std::array<float, 2>> positions;
  fillBlockedTouchPositions(positions);
  return positions;
}

void GameplaySession::setBlockTouchObserver(BlockTouchObserver observer) {
  blockTouchObserver_ = std::move(observer);
  // A new observer has missed every edge so far, so the next frame states the current one.
  blockTouchRepublish_ = blockTouchObserver_ != nullptr;
  publishedBlockTouch_ = false;
}

void GameplaySession::publishBlockTouchState(double time) {
  (void)time;
  const bool touching = !blockedTouches_.empty();
  if (!blockTouchRepublish_ && touching == publishedBlockTouch_) return;
  blockTouchRepublish_ = false;
  publishedBlockTouch_ = touching;
  if (blockTouchObserver_) blockTouchObserver_(touching);
}

void GameplaySession::updateBlockWindow(double time) {
  const auto inWindow = [this, time](std::size_t index) {
    const auto& block = blocks_[index];
    return time >= static_cast<double>(block.appearTime)
        && time < static_cast<double>(block.disappearTime);
  };
  const bool rebuilding = time < blockWindowTimeSec_;
  if (rebuilding) {
    // A seek can move previously live blocks outside their window. Keep runtime state for
    // blocks that remain live, but reset those that the full scan would now reset.
    for (const std::size_t index : blockWindowActive_) {
      if (!inWindow(index)) blocks_[index].resetRuntime();
    }
    blockWindowActive_.clear();
    blockWindowCursor_ = 0;
  }

  bool added = false;
  while (blockWindowCursor_ < blockWindowOrder_.size()) {
    const std::size_t index = blockWindowOrder_[blockWindowCursor_];
    if (static_cast<double>(blocks_[index].appearTime) > time) break;
    ++blockWindowCursor_;
    if (inWindow(index)) {
      blockWindowActive_.push_back(index);
      added = true;
    }
  }
  if (added) {
    // The collision pass historically scans authored order; retain that order for overlapping
    // normal and subtract regions even though the cursor is sorted by appear time.
    std::sort(blockWindowActive_.begin(), blockWindowActive_.end());
  }
  if (!rebuilding) {
    std::erase_if(blockWindowActive_, [this, time](std::size_t index) {
      const auto& block = blocks_[index];
      if (time < static_cast<double>(block.appearTime)
          || time >= static_cast<double>(block.disappearTime)) {
        blocks_[index].resetRuntime();
        return true;
      }
      return false;
    });
  }
  blockWindowTimeSec_ = time;
}

void GameplaySession::updateBlocks(double time, float frameDeltaSec) {
  blockedTouches_.clear();
  // Zone state only feeds the per-finger touch block latch, so with no zone, or with no finger
  // down, nothing can be swallowed and no latch can survive; the renderer keeps its own zone
  // runtime for drawing, so skipping the pass here changes no drawn pixel either.
  if ((blocks_.empty() && (chart_ == nullptr || chart_->rpeNoiseAreas.empty())) || touches_.empty()) {
    blockedTouchIds_.clear();
    blockedTouchPulseSec_ = -1.0;
    publishBlockTouchState(time);
    return;
  }
  const auto view = stage();
  if (!std::isfinite(time)) {
    // Invalid clocks use the full scan; the next finite sample rebuilds the index.
    blockWindowReady_ = false;
    for (auto& block : blocks_) {
      if (time < static_cast<double>(block.appearTime)
          || time >= static_cast<double>(block.disappearTime)) {
        block.resetRuntime();
        continue;
      }
      block.update(static_cast<float>(time), view.left, view.top, view.width, view.height,
          frameDeltaSec);
    }
  } else {
    if (!blockWindowReady_) {
      for (auto& block : blocks_) {
        if (time < static_cast<double>(block.appearTime)
            || time >= static_cast<double>(block.disappearTime)) block.resetRuntime();
      }
      blockWindowActive_.clear();
      blockWindowCursor_ = 0;
      blockWindowTimeSec_ = -1.0e300;
      blockWindowReady_ = true;
    }
    updateBlockWindow(time);
    for (const std::size_t index : blockWindowActive_) {
      blocks_[index].update(static_cast<float>(time), view.left, view.top, view.width, view.height,
          frameDeltaSec);
    }
  }
  if (std::any_of(touches_.begin(), touches_.end(), [&](const auto& touch) {
      return !blockedTouchIds_.contains(touch.first);
    })) {
    for (std::size_t i = 0; i < rpeNoiseRuntimes_.size(); ++i) rpeNoiseSamples_[i] = rpeNoiseRuntimes_[i].sample(time);
  }
  // Re-test only the fingers that are not latched yet: once a zone has swallowed a finger the
  // latch keeps it swallowed for the rest of the press, so dragging out does not restore
  // judging. The position list, in contrast, is rebuilt every frame from the latched ids, which
  // is why the pulse follows a finger that has already left the zone.
  for (auto& [id, touch] : touches_) {
    if (touch == nullptr) continue;
    if (blockedTouchIds_.find(id) == blockedTouchIds_.end()) {
      bool blocked = blockWindowReady_
          ? OfficialBlock::tryGetBlockingBlock(blocks_, blockWindowActive_, touch->x, touch->y,
                view.height)
          : OfficialBlock::tryGetBlockingBlock(blocks_, touch->x, touch->y, view.height);
      if (!blocked && chart_ != nullptr && !chart_->rpeNoiseAreas.empty()) {
        game::RpeNoisePoint point{
            (touch->x - view.left - view.width * 0.5F) * 1350.0 / view.width,
            (view.top + view.height * 0.5F - touch->y) * 900.0 / view.height};
        if (chart_->rpeCamera.available()) {
          const auto camera = chart_->rpeCamera.sample(time);
          const auto projected = camera.planeAt(touch->x, touch->y, viewport_.width,
              viewport_.height, view.height / 900.0F);
          if (projected) point = {(*projected)[0] * 1.5 / view.aspect, (*projected)[1]};
          else continue;
        }
        blocked = game::rpeNoiseTouchBlocked(chart_->rpeNoiseAreas, time, point,
            view.height, chart_->rpeNoiseIgnoreTripleInversion, view.aspect, &rpeNoiseSamples_);
      }
      if (!blocked) continue;
      blockedTouchIds_.insert(id);
    }
    blockedTouches_.push_back({id, touch->x, touch->y});
  }
  std::erase_if(blockedTouchIds_, [this](std::int64_t id) {
    return touches_.find(id) == touches_.end();
  });
  // The touch map is ordered by id, so blocked points stay reproducible without a per-frame sort.
  // The pulse expands from the last frame a finger was confirmed inside a zone. It is stamped
  // every such frame rather than only on entry, because the dwell itself is what the feedback
  // shows; releasing every finger clears it instead of leaving a stale timestamp behind.
  if (blockedTouches_.empty()) {
    blockedTouchPulseSec_ = -1.0;
  } else {
    blockedTouchPulseSec_ = time;
  }
  publishBlockTouchState(time);
}

void GameplaySession::updateChallengeTiming(float delta) noexcept {
  if (!challengeMode_) return;
  // The first frame only establishes the reference instant: there is no previous frame to
  // measure against, so it contributes no sample to the average.
  if (!challengeTimingStarted_) {
    challengeTimingStarted_ = true;
    return;
  }
  if (!std::isfinite(delta) || delta <= 0.0F) delta = 1.0F / 60.0F;
  frameTimes_[frameTimeIndex_] = static_cast<double>(delta);
  frameTimeIndex_ = (frameTimeIndex_ + 1) % frameTimes_.size();
  frameTimeCount_ = std::min(frameTimeCount_ + 1, frameTimes_.size());
  double sum{};
  for (std::size_t i = 0; i < frameTimeCount_; ++i) sum += frameTimes_[i];
  if (frameTimeCount_ > 0) challengeTimeSum_ = sum / static_cast<double>(frameTimeCount_) * 0.5;
}

void GameplaySession::update(double time, float frameDelta, std::uint64_t soundEpoch) {
  if (!chart_) return;
  if (soundEpoch_ != soundEpoch) {
    soundEpoch_ = soundEpoch;
    std::fill(scheduledSounds_.begin(), scheduledSounds_.end(), false);
    // A new output epoch drops the reservations it carried, so the notes still ahead of the
    // judgement are handed to the new timeline again.
    autoSoundIndex_ = autoNoteIndex_;
  }
  // Frame time on the chart clock. The hold-body feedback timer runs on this value so a hold
  // produces the same number of bursts at 1.0x, 0.5x or 0.2x. The audio cursor is a
  // staircase: it only moves when a new callback anchor is published, so some frames advance
  // the chart clock by nothing. Those frames must contribute nothing - adding a nominal
  // frame made the timer run at roughly the display rate instead of the chart rate, and how
  // many frames fall between two anchors depends on the frame cost, which a skin changes.
  // An overlong jump still falls back to the nominal frame so a stall or a seek does not
  // release a burst for the whole gap at once.
  double chartDelta = 0.0;
  if (hasUpdateTime_) {
    const double elapsed = time - lastUpdateTimeSec_;
    if (std::isfinite(elapsed) && elapsed > 0.0) {
      chartDelta = elapsed <= 0.1 ? elapsed : 1.0 / 60.0;
    }
  }
  lastUpdateTimeSec_ = time;
  hasUpdateTime_ = true;
  // The challenge window tracks recent frame durations to absorb jitter in a human press.
  // Autoplay and replay do not judge from input, so they leave the window at its base value.
  const bool manualJudging = !replayPlayback_ && !autoplay_;
  if (manualJudging) updateChallengeTiming(frameDelta);
  updateBlocks(time, frameDelta);
  judgement_.setChallengeTimeSum(challengeTimeSum_);
  judgement_.setVisualTime(time);

  const auto flickSpeed = JudgementEngine::flickJudgeSpeed(viewport_.dpi);
  for (auto& [id, touch] : touches_) {
    (void)id;
    touch->flick.advanceFrame(frameDelta, flickSpeed);
  }

  if (replayPlayback_) {
    // A replay re-applies its recorded judgements; it never synthesises touches, so the
    // viewer's window, speed and input path cannot change the outcome.
    applyReplayEntries(time);
  } else if (autoplay_) {
    auto& notes = chart_->allNotesSorted;
    // The mixer starts a scheduled sound on the note's own frame, so each note reaches the
    // audio timeline before that frame is written. A note whose slot was refused keeps the
    // ordinary live path at its judgement.
    while (autoSoundIndex_ < notes.size()
        && notes[autoSoundIndex_]->sect <= time + AUTOPLAY_SOUND_LEAD_SEC) {
      auto& note = *notes[autoSoundIndex_];
      if (note.judgeResult < 0) schedulePrimedSound(note);
      ++autoSoundIndex_;
    }
    while (autoNoteIndex_ < notes.size() && notes[autoNoteIndex_]->sect <= time) {
      auto& note = *notes[autoNoteIndex_];
      if (note.judgeResult < 0) {
        // Every note is hit at its own note time, not at the frame that noticed it, so the
        // burst sits where the note is drawn and the recorded delta is zero.
        if (note.type == NOTE_HOLD) {
          activateHold(note, true, note.sect, 0.0, false);
        } else {
          commitNote(note, JudgementEngine::Judgement::Perfect, 0.0, note.sect);
        }
      }
      ++autoNoteIndex_;
    }
    if (replayRecording_) recordMissingHoldPresses();
  } else {
    const auto view = stage();
    judgeNewTouches(time, view);
    judgeDrags(time, view);
    judgeFlicks(time, view);
    judgeTapHold(time, view);
    if (replayRecording_) recordMissingHoldPresses();
  }
  pendingKeyPresses_ = 0;

  // Hold body feedback and tail settlement run on every judgement source, so a replay
  // shows the same hold feedback a live run did.
  updateHoldBodyBursts(time, static_cast<float>(chartDelta));
  settleHoldTails(time);
  detectMisses(time);
}

void GameplaySession::setReplayRecording(bool enabled) noexcept {
  replayRecording_ = enabled;
  if (!enabled) {
    recordedReplay_.clear();
    recordedHoldPressNotes_.clear();
  }
}

void GameplaySession::clearRecordedReplay() noexcept {
  recordedReplay_.clear();
  recordedHoldPressNotes_.clear();
}

void GameplaySession::setReplayPlayback(std::vector<ReplayJudgement> entries) {
  clearKeyPresses();
  replayEntries_ = std::move(entries);
  std::stable_sort(replayEntries_.begin(), replayEntries_.end(),
      [](const ReplayJudgement& first, const ReplayJudgement& second) {
        return first.timeSec < second.timeSec;
      });
  replayPlayback_ = !replayEntries_.empty();
  replayCursor_ = 0;
  judgement_.setReplayPlayback(replayPlayback_);
}

void GameplaySession::clearReplayPlayback() noexcept {
  clearKeyPresses();
  replayEntries_.clear();
  replayPlayback_ = false;
  replayCursor_ = 0;
  judgement_.setReplayPlayback(false);
}

std::vector<HoldBodyBurst> GameplaySession::takeHoldBodyBursts() {
  std::vector<HoldBodyBurst> bursts;
  bursts.swap(holdBodyBursts_);
  return bursts;
}

std::vector<HoldHeadBurst> GameplaySession::takeHoldHeadBursts() {
  std::vector<HoldHeadBurst> bursts;
  bursts.swap(holdHeadBursts_);
  return bursts;
}

void GameplaySession::applyReplayEntries(double time) {
  auto& notes = chart_->allNotesSorted;
  while (replayCursor_ < replayEntries_.size()) {
    const auto& entry = replayEntries_[replayCursor_];
    if (!(entry.timeSec <= time)) break;
    if (entry.noteIndex >= 0 && entry.noteIndex < static_cast<int>(notes.size())) {
      Note& note = *notes[static_cast<std::size_t>(entry.noteIndex)];
      if (note.judgeResult < 0) {
        const auto judgement = static_cast<JudgementEngine::Judgement>(
            std::clamp(entry.judgement, 0, 3));
        if (note.type == NOTE_HOLD) {
          if (entry.type == ReplayJudgement::Type::HoldPress) {
            if (!note.holdActive && JudgementEngine::isHit(judgement)) {
              // The recorded press time is the effect time, exactly like a manual head hit.
              activateHold(note, judgement == JudgementEngine::Judgement::Perfect,
                  entry.timeSec, note.sect - entry.timeSec, false);
            }
          } else if (JudgementEngine::isHit(judgement)) {
            // A good hold release only arms the tail; the official settlement window then
            // commits it with the head's judgement.
            note.holdPreJudge = true;
          } else {
            note.holdActive = false;
            note.holdPreJudge = false;
            commitNote(note, judgement, note.sect - entry.timeSec, entry.timeSec);
          }
        } else {
          commitNote(note, judgement, note.sect - entry.timeSec, entry.timeSec);
        }
      }
    }
    ++replayCursor_;
  }
}

double GameplaySession::holdBodyIntervalSec(const Note& note) noexcept {
  const double bpm = note.master != nullptr && note.master->bpm > 0.0 ? note.master->bpm : 120.0;
  return 0.5 * 60.0 / bpm;
}

void GameplaySession::updateHoldBodyBursts(double time, float chartDeltaSec) {
  if (holdFxNotes_.empty()) return;
  std::size_t retained = 0;
  for (std::size_t index = 0; index < holdFxNotes_.size(); ++index) {
    Note* note = holdFxNotes_[index];
    if (note == nullptr || !note->holdFxActive
        || note->judgeResult == static_cast<int>(JudgementEngine::Judgement::Miss)
        || note->holdBroken || time >= note->holdEndTime) {
      if (note != nullptr) note->holdFxActive = false;
      continue;
    }
    if (time <= note->sect) {
      note->holdFxTimerSec = 0.0;
      holdFxNotes_[retained++] = note;
      continue;
    }
    const double interval = holdBodyIntervalSec(*note);
    if (!std::isfinite(interval) || interval <= 0.0) {
      note->holdFxActive = false;
      continue;
    }
    note->holdFxTimerSec += chartDeltaSec;
    if (note->holdFxTimerSec >= interval - 1.0e-5) {
      holdBodyBursts_.push_back({note->sortedIndex, time, note->holdPerfect});
      note->holdFxTimerSec = 0.0;
      constexpr std::size_t kMaxPendingHoldBursts = 64;
      if (holdBodyBursts_.size() > kMaxPendingHoldBursts) {
        holdBodyBursts_.erase(holdBodyBursts_.begin(),
            holdBodyBursts_.begin()
                + static_cast<std::ptrdiff_t>(holdBodyBursts_.size() - kMaxPendingHoldBursts));
      }
    }
    holdFxNotes_[retained++] = note;
  }
  holdFxNotes_.resize(retained);
}

void GameplaySession::judgeNewTouches(double time, const Stage& view) {
  auto& notes = chart_->allNotesSorted;
  const auto range = judgement_.windows();
  const auto horizon = time + HORIZON_SEC;
  (void)view;

  const auto judgePress = [&](const Touch* touch) {
    Note* best{};
    double bestDelta{};
    auto bestAbsolute = std::numeric_limits<double>::max();
    auto bestDistance = std::numeric_limits<float>::max();
    auto expiredHeadDistance = std::numeric_limits<double>::max();
    const auto goodWindow = judgement_.tapGoodWindow();

    for (std::size_t i = judgeCursor_; i < notes.size(); ++i) {
      auto& note = *notes[i];
      if (note.judgeResult >= 0 || note.isJudged || note.holdActive) continue;
      if (note.sect > horizon) break;
      if (note.type != NOTE_TAP && note.type != NOTE_HOLD && note.type != NOTE_DRAG
          && note.type != NOTE_FLICK) {
        continue;
      }
      const auto delta = note.sect - time;
      const bool tapOrHold = note.type == NOTE_TAP || note.type == NOTE_HOLD;
      // A just-expired keyboard head can guard an early BAD, but cannot claim a strike
      // that belongs to a head still inside its hit window.
      if (!touch && tapOrHold && delta <= -goodWindow) {
        if (delta > -range.bad) expiredHeadDistance = std::min(expiredHeadDistance, -delta);
        continue;
      }
      if (delta <= -range.good) continue;
      if (delta >= range.bad) continue;

      const auto position = touch ? touchPosition(note, touch->x, touch->y, time) : 0.0F;
      if (position >= RADIUS_SPATIAL_LIMIT) continue;
      // Practice window overrides shrink or widen the spatial falloff for taps and holds,
      // exactly like the classification that follows.
      const double perfectWindow =
          tapOrHold ? judgement_.tapPerfectWindow() : range.perfect;
      if (delta > JudgementEngine::spatialJudgeWindow(perfectWindow, range.bad, position)) {
        continue;
      }
      const auto absolute = std::abs(delta);
      auto distance = touch
          ? judgeDistanceFromPosition(note, touch->x, touch->y, time, position) : 0.0F;
      if (!std::isfinite(distance)) distance = position;
      if (JudgementEngine::checkNoteCandidateReplaces(best != nullptr, best ? best->type : 0,
          bestDelta, bestAbsolute, note.type, delta, absolute, bestDistance, distance)) {
        best = &note;
        bestDelta = delta;
        bestAbsolute = absolute;
        bestDistance = distance;
      }
    }
    if (!touch && best) {
      if (best->type == NOTE_TAP && bestDelta >= goodWindow
          && expiredHeadDistance <= bestAbsolute) return;
      if (best->type == NOTE_HOLD && bestAbsolute >= goodWindow) return;
      if (best->type == NOTE_TAP || best->type == NOTE_HOLD) {
        // Use the chart's 10 ms near-note tolerance on either side of a chord. Anchor
        // the burst at its first strike so stray keys cannot keep extending it.
        constexpr double nearSec = 0.010;
        const double elapsed = time - keyChord_.pressedAt;
        const bool sameBurst = keyChord_.active && elapsed >= 0.0 && elapsed <= 2.0 * nearSec;
        if (!sameBurst || best->sect > keyChord_.headTime + nearSec) {
          // A late catch-up may be followed by an equally close or closer Perfect.
          // Otherwise consume the surplus edge without reserving a future head.
          if (sameBurst && bestDelta > 0.0 && (bestDelta >= judgement_.tapPerfectWindow()
              || bestDelta > time - keyChord_.headTime)) return;
          keyChord_ = {time, best->sect, true};
        }
      }
    }
    if (best && best->type != NOTE_FLICK) best->isJudged = true;
  };

  for (auto& [id, touch] : touches_) {
    // A finger that went down inside a block zone never judges anything: it is taken
    // it out of the judge list for the whole press. Without this the zone behaves like an
    // ordinary part of the play field, which is exactly the wrong behaviour the zones exist
    // to prevent.
    if (blockedTouchIds_.find(id) != blockedTouchIds_.end()) continue;
    if (!touch->started) continue;
    judgePress(touch.get());
    touch->started = false;
  }
  // Keyboard presses use the same claim order without a spatial component.
  const auto keyPresses = std::exchange(pendingKeyPresses_, 0);
  for (std::size_t press = 0; press < keyPresses; ++press) judgePress(nullptr);
}

void GameplaySession::judgeDrags(double time, const Stage& view) {
  auto& notes = chart_->allNotesSorted;
  const auto range = judgement_.windows();
  const auto horizon = time + HORIZON_SEC;
  (void)view;

  for (std::size_t i = judgeCursor_; i < notes.size(); ++i) {
    auto& note = *notes[i];
    if (note.judgeResult >= 0) continue;
    if (note.sect > horizon) break;
    if (note.type != NOTE_DRAG || note.holdActive) continue;
    const auto delta = note.sect - time;
    if (delta > range.bad) continue;

    note.preJudge = JudgementEngine::dragLocalJudged(note.preJudge || note.dragPrimed, note.isJudged);
    if (!note.preJudge && std::abs(delta) <= DRAG_MISS_THRESHOLD) {
      bool held = heldKeys_.any();
      if (!held) {
        for (const auto& [id, touch] : touches_) {
          if (blockedTouchIds_.find(id) != blockedTouchIds_.end()) continue;
          if (touchPosition(note, touch->x, touch->y, time) < RADIUS_DRAG_PRIME) {
            held = true;
            break;
          }
        }
      }
      if (held) {
        note.preJudge = true;
        note.dragPrimed = true;
      }
    }
    if (note.preJudge && delta < 0.005) {
      note.preJudge = false;
      commitNote(note, JudgementEngine::Judgement::Perfect, 0.0, time);
      continue;
    }
    if (note.preJudge) {
      schedulePrimedSound(note);
    } else if (delta < -DRAG_MISS_THRESHOLD) {
      commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
    }
  }
}

void GameplaySession::judgeFlicks(double time, const Stage& view) {
  auto& notes = chart_->allNotesSorted;
  const auto range = judgement_.windows();
  const auto horizon = time + HORIZON_SEC;
  const auto flickMissLimit = range.perfect * 1.75;
  (void)view;

  for (std::size_t i = judgeCursor_; i < notes.size(); ++i) {
    auto& note = *notes[i];
    if (note.judgeResult >= 0) continue;
    if (note.sect > horizon) break;
    if (note.type != NOTE_FLICK || note.holdActive) continue;
    const auto delta = note.sect - time;

    // A primed flick confirms before the late-miss branch is considered.
    if (note.preJudge && delta < 0.005) {
      note.preJudge = false;
      commitNote(note, JudgementEngine::Judgement::Perfect, 0.0, time);
      continue;
    }
    if (delta < -flickMissLimit) {
      commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
      continue;
    }
    if (delta >= flickMissLimit || delta <= -flickMissLimit) continue;

    if (heldKeys_.any()) note.preJudge = true;
    if (!note.preJudge) {
      for (auto& [id, touch] : touches_) {
        if (blockedTouchIds_.find(id) != blockedTouchIds_.end()) continue;
        if (!touch->flick.newFlick() || touch->flick.flicked()) continue;
        if (touchPosition(note, touch->x, touch->y, time) >= RADIUS_FLICK_PRIME) continue;

        auto distance = judgeDistance(note, touch->x, touch->y, time);
        if (!std::isfinite(distance)) distance = touchPosition(note, touch->x, touch->y, time);
        Note* selected = &note;
        auto selectedDelta = delta;
        auto selectedAbsolute = std::abs(delta);
        bool nearSelected = false;

        // A flick can snap to a neighbouring flick within the same 0.01s cluster when
        // that neighbour is the better spatial match.
        for (auto* near : note.nearNotes) {
          if (!near || near->judgeResult >= 0 || near->preJudge) continue;
          const auto nearDelta = near->sect - time;
          if (nearDelta >= flickMissLimit) break;
          const auto nearPosition = touchPosition(*near, touch->x, touch->y, time);
          if (nearPosition >= RADIUS_FLICK_PRIME) continue;
          auto nearDistance = judgeDistance(*near, touch->x, touch->y, time);
          if (!std::isfinite(nearDistance)) nearDistance = nearPosition;
          if (JudgementEngine::checkFlickCandidateReplaces(true, selectedDelta, selectedAbsolute,
              nearDelta, distance, nearDistance)) {
            distance = nearDistance;
            selected = near;
            selectedDelta = nearDelta;
            selectedAbsolute = std::abs(nearDelta);
            nearSelected = true;
          }
        }

        selected->preJudge = true;
        touch->flick.consumeFlick();
        if (!nearSelected) break;
      }
    }
    if (note.preJudge && delta < 0.005) {
      note.preJudge = false;
      commitNote(note, JudgementEngine::Judgement::Perfect, 0.0, time);
    } else if (note.preJudge) {
      schedulePrimedSound(note);
    }
  }
}

void GameplaySession::judgeTapHold(double time, const Stage& view) {
  auto& notes = chart_->allNotesSorted;
  const auto range = judgement_.windows();
  const auto horizon = time + HORIZON_SEC;
  (void)view;

  for (std::size_t i = judgeCursor_; i < notes.size(); ++i) {
    auto& note = *notes[i];
    if (note.judgeResult >= 0) continue;
    if (note.sect > horizon) break;

    // A primed drag settles on its own branch so it cannot fall into the tap path.
    if (note.dragPrimed && note.type == NOTE_DRAG) {
      const auto delta = note.sect - time;
      if (delta < 0.005) {
        commitNote(note, JudgementEngine::Judgement::Perfect, 0.0, time);
      } else if (delta < -DRAG_MISS_THRESHOLD) {
        commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
      }
      continue;
    }
    if (note.type != NOTE_TAP && note.type != NOTE_HOLD) continue;

    const auto delta = note.sect - time;
    // The settlement limits use the same practice-aware windows as the classification.
    const double perfectWindow = judgement_.tapPerfectWindow();
    const double goodWindow = judgement_.tapGoodWindow();

    if (note.type == NOTE_HOLD && note.holdActive) {
      if (heldKeys_.any()) {
        note.holdBroken = false;
        note.safeFrame = HOLD_SAFE_FRAME_INIT;
        continue;
      }
      // The body is held while any continuous touch is close enough; a small frame budget
      // absorbs momentary finger jitter before the hold actually breaks.
      note.holdBroken = true;
      for (const auto& [id, touch] : touches_) {
        // A blocked finger cannot hold a body either: it is kept out of the
        // judge list, so a hold under a zone breaks the same way it would with no finger.
        if (blockedTouchIds_.find(id) != blockedTouchIds_.end()) continue;
        if (touchPosition(note, touch->x, touch->y, time) < RADIUS_HOLD_BODY) {
          note.holdBroken = false;
          note.safeFrame = HOLD_SAFE_FRAME_INIT;
          break;
        }
      }
      if (note.holdBroken) {
        if (note.safeFrame < 0) {
          note.holdActive = false;
          note.clicked = false;
          commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
        } else {
          --note.safeFrame;
          note.holdBroken = false;
        }
      }
      continue;
    }

    if (note.isJudged) {
      const auto absolute = std::abs(delta);
      if (absolute < perfectWindow) {
        if (note.type == NOTE_TAP) {
          commitNote(note, JudgementEngine::Judgement::Perfect, delta, time);
        } else {
          activateHold(note, true, time, delta, true);
        }
        note.statOffset = delta;
      } else if (absolute < goodWindow) {
        if (note.type == NOTE_TAP) {
          commitNote(note, JudgementEngine::Judgement::Good, delta, time);
        } else {
          activateHold(note, false, time, delta, true);
        }
        note.statOffset = delta;
      } else if (note.type != NOTE_HOLD) {
        commitNote(note, JudgementEngine::Judgement::Bad, delta, time);
        note.statOffset = delta;
      } else {
        // Hold heads have no BAD judgement: release the claim and keep waiting.
        note.isJudged = false;
      }
    }

    if (!note.isJudged && !note.holdActive && note.judgeResult < 0
        && delta < -judgement_.lateMissLimitForNote(note.type)) {
      commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
    }
  }
}

void GameplaySession::settleHoldTails(double time) {
  for (auto* note : activeHolds_) {
    if (!note->holdActive || note->judgeResult >= 0) continue;
    if (!note->clicked && time >= note->sect) note->clicked = true;
    if (time > note->holdEndTime - HOLD_TAIL_EARLY_SETTLE) note->holdPreJudge = true;
  }
  for (auto* note : activeHolds_) {
    if (!note->holdActive || !note->holdPreJudge || note->judgeResult >= 0) continue;
    if (time > note->holdEndTime - HOLD_TAIL_EARLY_SETTLE) {
      const auto judgement = note->holdPerfect ? JudgementEngine::Judgement::Perfect
                                              : JudgementEngine::Judgement::Good;
      note->holdActive = false;
      note->holdPreJudge = false;
      commitNote(*note, judgement, note->holdDiffSec, time);
    }
  }
  std::erase_if(activeHolds_, [](const Note* note) {
    return !note->holdActive || note->judgeResult >= 0;
  });
}

void GameplaySession::detectMisses(double time) {
  auto& notes = chart_->allNotesSorted;
  const auto range = judgement_.windows();
  while (judgeCursor_ < notes.size()) {
    auto& note = *notes[judgeCursor_];
    if (note.isFake) { ++judgeCursor_; continue; }
    if (note.judgeResult >= 0) { ++judgeCursor_; continue; }
    if (note.holdActive) break;
    if (time - note.sect > judgement_.lateMissLimitForNote(note.type)) {
      commitNote(note, JudgementEngine::Judgement::Miss, 0.25, time);
      ++judgeCursor_;
      continue;
    }
    break;
  }
}

std::vector<int> GameplaySession::takeSoundEvents() {
  std::vector<int> events;
  for (const auto& event : takeDetailedSoundEvents()) events.push_back(event.type);
  return events;
}

std::vector<GameplaySession::SoundEvent> GameplaySession::takeDetailedSoundEvents() {
  std::vector<SoundEvent> events;
  events.swap(soundEvents_);
  return events;
}

std::vector<JudgementEvent> GameplaySession::takeJudgementEvents() {
  std::vector<JudgementEvent> events;
  events.swap(judgementEvents_);
  return events;
}
} // namespace rechigros::game
