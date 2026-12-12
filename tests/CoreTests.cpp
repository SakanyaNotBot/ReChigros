#include "rechigros/game/BpmTimeline.hpp"
#include "rechigros/game/Easing.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/game/EventUtils.hpp"
#include "rechigros/game/HitOffsetIndicator.hpp"
#include "rechigros/game/JudgeLine.hpp"
#include "rechigros/game/JudgementEngine.hpp"
#include "rechigros/game/PracticeJudgeWindows.hpp"
#include "rechigros/game/GameplaySession.hpp"
#include "rechigros/game/NoteGeometry.hpp"
#include "rechigros/game/RpeTrajectory.hpp"
#include "rechigros/chart/PecChartParser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <thread>
#include <vector>

namespace {
void require(bool condition,const char* message){if(!condition){std::cerr<<"FAIL: "<<message<<'\n';std::exit(1);}}
bool close(double a,double b,double epsilon=1e-5){return std::abs(a-b)<=epsilon;}

template <typename Number>
bool exactlyEqual(Number a, Number b) {
  return std::bit_cast<std::array<unsigned char, sizeof(Number)>>(a)
      == std::bit_cast<std::array<unsigned char, sizeof(Number)>>(b);
}

bool exactlyEqual(const rechigros::game::RpeTrajectorySample& a,
    const rechigros::game::RpeTrajectorySample& b) {
  return exactlyEqual(a.x, b.x) && exactlyEqual(a.y, b.y)
      && exactlyEqual(a.rotation, b.rotation);
}

void testEventCursors() {
  using namespace rechigros::game;
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();
  EventCursor initial;
  require(initial.index == -1 && std::isnan(initial.lastTime), "an event cursor starts unprimed");
  initial.index = 3;
  initial.lastTime = 7.0;
  initial.reset();
  require(initial.index == -1 && std::isnan(initial.lastTime), "reset clears both cursor fields");

  const auto checkSequence = [&](const std::vector<std::array<double, 2>>& intervals) {
    std::vector<LineEvent> lines;
    std::vector<MoveEvent> moves;
    std::vector<ColorEvent> colors;
    std::vector<TextEvent> texts;
    std::vector<GifEvent> gifs;
    for (std::size_t i = 0; i < intervals.size(); ++i) {
      const double value = static_cast<double>(i + 1);
      EasingSpec easing;
      easing.type = static_cast<int>(i % 29);
      easing.left = 0.125F;
      easing.right = 0.875F;
      if (i % 3 == 1) {
        easing.bezier = true;
        easing.bezierPoints = {0.42F, 0.0F, 0.58F, 1.0F};
      } else if (i % 3 == 2) {
        easing.bezier = true;
        easing.bezierLut = {0.0F, 0.125F, 0.75F, 1.0F};
      }
      LineEvent line;
      static_cast<EasingSpec&>(line) = easing;
      line.startTime = intervals[i][0];
      line.endTime = intervals[i][1];
      line.start = i % 4 == 1 || i % 4 == 2 ? nan : -value;
      line.end = i % 4 == 1 || i % 4 == 3 ? nan : value * 2.0;
      lines.push_back(line);
      MoveEvent move;
      static_cast<EasingSpec&>(move) = easing;
      move.startTime = line.startTime;
      move.endTime = line.endTime;
      move.start = line.start;
      move.end = line.end;
      move.start2 = i % 4 == 0 ? infinity : value * 3.0;
      move.end2 = i % 4 == 0 || i % 4 == 2 ? nan : -value;
      moves.push_back(move);
      ColorEvent color;
      static_cast<EasingSpec&>(color) = easing;
      color.startTime = line.startTime;
      color.endTime = line.endTime;
      color.startR = static_cast<float>(value * 0.125);
      color.startG = -0.0F;
      color.startB = i % 4 == 1 ? std::numeric_limits<float>::quiet_NaN() : 0.5F;
      color.endR = -color.startR;
      color.endG = i % 4 == 2 ? std::numeric_limits<float>::infinity() : 0.75F;
      color.endB = 1.0F;
      colors.push_back(color);
      TextEvent text;
      static_cast<EasingSpec&>(text) = easing;
      text.startTime = line.startTime;
      text.endTime = line.endTime;
      text.hasEndText = i % 4 != 3;
      text.text = i % 4 == 0 ? "10%P%" : i % 4 == 1 ? "a%T%" : "a";
      text.endText = i % 4 == 0 ? "30%P%" : i % 4 == 1 ? "xyz%T%" : "abcd";
      texts.push_back(text);
      GifEvent gif;
      static_cast<EasingSpec&>(gif) = easing;
      gif.startTime = line.startTime;
      gif.endTime = line.endTime;
      gif.start = line.start;
      gif.end = line.end;
      gifs.push_back(gif);
    }

    std::vector<double> queries;
    for (int step = -16; step <= 160; ++step) queries.push_back(step * 0.125);
    queries.insert(queries.end(), {20.0, 3.0, 3.0, 7.0, -0.0, 0.0, nan, 0.5,
        12.0, infinity, 1.5, -infinity, 9.0, nan, nan, 0.0});
    std::array<EventCursor, 6> cursors;
    const auto checkPosition = [](const EventCursor& cursor, const EventCursor& fresh) {
      require(fresh.index >= 0 && cursor.index == fresh.index,
          "a reused cursor stores the same position as a fresh lookup");
      require(exactlyEqual(cursor.lastTime, fresh.lastTime),
          "a cursor stores the original query time");
    };
    std::size_t queryIndex = 0;
    for (const double time : queries) {
      if (queryIndex == 40) {
        for (auto& cursor : cursors) cursor.reset();
      } else if (queryIndex == 80 || queryIndex == 120) {
        for (auto& cursor : cursors) {
          cursor.index = queryIndex == 80 ? -7 : static_cast<int>(intervals.size()) + 7;
          cursor.lastTime = time - 1.0;
        }
      }
      ++queryIndex;
      std::array<EventCursor, 6> fresh;
      require(exactlyEqual(EventUtils::getEventVal(time, lines, cursors[0]),
          EventUtils::getEventVal(time, lines, fresh[0])), "line cursor matches a fresh lookup exactly");
      require(exactlyEqual(EventUtils::getMoveEventVal1(time, moves, cursors[1]),
          EventUtils::getMoveEventVal1(time, moves, fresh[1])), "move X cursor matches a fresh lookup exactly");
      require(exactlyEqual(EventUtils::getMoveEventVal2(time, moves, cursors[2]),
          EventUtils::getMoveEventVal2(time, moves, fresh[2])), "move Y cursor matches a fresh lookup exactly");
      std::array<float, 3> actualColor{-7.0F, -8.0F, -9.0F};
      auto expectedColor = actualColor;
      require(EventUtils::getColorVal(time, colors, cursors[3], actualColor)
          == EventUtils::getColorVal(time, colors, fresh[3], expectedColor),
          "color cursor matches a fresh lookup status");
      for (std::size_t channel = 0; channel < actualColor.size(); ++channel) {
        require(exactlyEqual(actualColor[channel], expectedColor[channel]),
            "color cursor matches every fresh channel exactly");
      }
      std::string actualText = "initial";
      auto expectedText = actualText;
      require(EventUtils::getTextVal(time, texts, cursors[4], actualText)
          == EventUtils::getTextVal(time, texts, fresh[4], expectedText),
          "text cursor matches a fresh lookup status");
      require(actualText == expectedText, "text cursor matches fresh text exactly");
      require(exactlyEqual(EventUtils::getGifVal(time, gifs, cursors[5]),
          EventUtils::getGifVal(time, gifs, fresh[5])), "GIF cursor matches a fresh lookup exactly");
      if (!intervals.empty()) {
        for (std::size_t kind = 0; kind < cursors.size(); ++kind) {
          if (kind == 3 && time < intervals.front()[0]) continue;
          checkPosition(cursors[kind], fresh[kind]);
        }
      }
    }
  };

  // Each fresh cursor uses the established double-while lookup and previous-event fallback.
  checkSequence({});
  checkSequence({{1.0, 2.0}});
  checkSequence({{nan, nan}});
  checkSequence({{1.0, 2.0}, {3.0, 6.0}, {3.0, 4.0}, {5.0, 5.0},
      {7.0, nan}, {9.0, 8.0}, {12.0, 14.0}});
  checkSequence({{0.0, 1.0}, {10.0, 11.0}, {nan, 12.0}, {20.0, 21.0}});
  checkSequence({{nan, 1.0}, {nan, 3.0}, {4.0, infinity}, {nan, 5.0}, {8.0, 9.0}});
  checkSequence({{infinity, 2.0}, {1.0, 3.0}, {-infinity, 4.0}, {nan, 5.0}, {8.0, 9.0}});
  checkSequence({{1.0, 2.0}, {8.0, 9.0}, {3.0, 6.0}, {4.0, 7.0}, {12.0, 13.0}});
  std::vector<std::array<double, 2>> dense;
  for (int i = 0; i < 96; ++i) dense.push_back({i * 0.125, (i + 1) * 0.125});
  checkSequence(dense);
}

void testTrajectoryCache() {
  using namespace rechigros::game;
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();
  const auto checkSamples = [&](const RpeTrajectoryOptions& options) {
    RpeTrajectory trajectory(options);
    const RpeTrajectory shared = trajectory;
    RpeTrajectory baseline(options);
    std::vector<double> progress{-2.0, -0.0, 0.0, 0.125, 0.25, 0.25,
        std::nextafter(0.25, 1.0), 0.5, 0.999, 1.0, 2.0, 0.125,
        infinity, -infinity, 0.5};
    if (!options.tangentRotation) progress.push_back(nan);
    for (const double value : progress) {
      // A separate instance owns its own implementation and replaces the thread's cache entry.
      const auto expected = baseline.sample(value);
      const auto actual = trajectory.sample(value);
      require(exactlyEqual(actual, expected), "a trajectory cache miss matches a separate implementation exactly");
      require(exactlyEqual(trajectory.sample(value), expected), "a repeated trajectory sample matches exactly");
      require(exactlyEqual(shared.sample(value), expected), "a shared implementation returns the same cached sample");
    }
  };

  RpeTrajectoryOptions circle;
  circle.tangentRotation = true;
  checkSamples(circle);
  RpeTrajectoryOptions transformed;
  transformed.xExpression = "amplitude*cos(t)+u";
  transformed.yExpression = "amplitude*sin(t)-u*u";
  transformed.rotationExpression = "45*u-10*t";
  transformed.parameterStart = "-pi";
  transformed.parameterEnd = "2*pi";
  transformed.parameters["amplitude"] = 137.0;
  transformed.easingX = 6;
  transformed.easingY = 4;
  transformed.trimStart = 0.125;
  transformed.trimEnd = 0.875;
  transformed.rotation = 31.0;
  transformed.scaleX = -1.25;
  transformed.scaleY = 0.75;
  transformed.alignStart = true;
  transformed.startX = 14.0;
  transformed.startY = -23.0;
  checkSamples(transformed);
  RpeTrajectoryOptions polar;
  polar.mode = "polar";
  polar.radiusExpression = "100+20*sin(theta)";
  polar.rotationExpression = "theta*180/pi";
  polar.angleStart = "-pi";
  polar.angleEnd = "3*pi";
  checkSamples(polar);
  auto polygon = circle;
  polygon.shape = "random-polygon";
  polygon.seed = 7.0;
  polygon.randomness = 0.65;
  polygon.parameters["points"] = 7.0;
  polygon.parameters["radius"] = 173.0;
  checkSamples(polygon);
  polygon.shape = "star";
  polygon.parameters["inner"] = 0.3;
  checkSamples(polygon);
  auto stationary = circle;
  stationary.xExpression = "3";
  stationary.yExpression = "4";
  checkSamples(stationary);

  RpeTrajectoryOptions signedProgress;
  signedProgress.xExpression = "u";
  signedProgress.yExpression = "u*u";
  signedProgress.rotationExpression = "u";
  RpeTrajectory signedTrajectory(signedProgress);
  for (const double value : {0.0, -0.0, 0.0, -0.0, 0.25, std::nextafter(0.25, 1.0), 0.25}) {
    const auto point = signedTrajectory.sample(value);
    require(exactlyEqual(point.rotation, value), "trajectory cache keys preserve every progress bit including signed zero");
  }
  const auto first = signedTrajectory.sample(-2.0);
  require(exactlyEqual(first, signedTrajectory.sample(0.0)), "finite progress below zero keeps the original clamp");
  const auto last = signedTrajectory.sample(2.0);
  require(exactlyEqual(last, signedTrajectory.sample(1.0)), "finite progress above one keeps the original clamp");

  RpeTrajectoryOptions exceptional;
  exceptional.xExpression = "u < 0.5 ? 100+u : sqrt(-1)";
  exceptional.yExpression = "u";
  RpeTrajectory throwingTrajectory(exceptional);
  for (const double value : {0.25, 0.75, 0.75, 0.25, nan, 0.75, infinity, 0.25}) {
    const auto point = throwingTrajectory.sample(value);
    if (value < 0.5) {
      require(exactlyEqual(point.x, 100.0 + value) && exactlyEqual(point.y, value),
          "successful trajectory samples remain stable around expression failures");
    } else {
      require(exactlyEqual(point, RpeTrajectorySample{}), "expression failures keep the empty sample fallback");
    }
  }
  auto nonfinite = signedProgress;
  nonfinite.scaleX = infinity;
  RpeTrajectory nonfiniteTrajectory(nonfinite);
  require(exactlyEqual(nonfiniteTrajectory.sample(0.25), RpeTrajectorySample{})
      && exactlyEqual(nonfiniteTrajectory.sample(0.25), RpeTrajectorySample{}),
      "nonfinite coordinates keep the empty sample fallback");
  RpeTrajectoryOptions constant;
  constant.xExpression = "3";
  constant.yExpression = "4";
  RpeTrajectory constantTrajectory(constant);
  require(exactlyEqual(constantTrajectory.sample(nan), RpeTrajectorySample{3.0, 4.0, 0.0}),
      "a nonfinite query preserves constant-expression sampling");

  // Reusing the wrapper's storage installs a new implementation with independent options.
  std::optional<RpeTrajectory> replacement;
  for (int generation = 1; generation <= 24; ++generation) {
    auto options = signedProgress;
    options.xExpression = std::to_string(generation) + "+u";
    replacement.emplace(options);
    const auto point = replacement->sample(0.25);
    require(exactlyEqual(point.x, generation + 0.25), "a replacement trajectory owns a distinct cached sample");
    replacement.reset();
  }

  // Each worker samples the same immutable implementation with a different query order.
  RpeTrajectory concurrent(circle);
  RpeTrajectory serialTrajectory(circle);
  constexpr std::array<double, 6> progress{0.0, 0.125, 0.25, 0.5, 0.875, 1.0};
  std::array<RpeTrajectorySample, progress.size()> expected;
  for (std::size_t i = 0; i < progress.size(); ++i) expected[i] = serialTrajectory.sample(progress[i]);
  std::array<std::thread, 4> workers;
  std::array<int, 4> correct{1, 1, 1, 1};
  for (std::size_t worker = 0; worker < workers.size(); ++worker) {
    workers[worker] = std::thread([&, worker] {
      const RpeTrajectory shared = concurrent;
      for (std::size_t step = 0; step < 48; ++step) {
        const auto index = (step + worker) % progress.size();
        if (!exactlyEqual(shared.sample(progress[index]), expected[index])
            || !exactlyEqual(shared.sample(progress[index]), expected[index])) {
          correct[worker] = 0;
          break;
        }
      }
    });
  }
  for (auto& worker : workers) worker.join();
  require(std::all_of(correct.begin(), correct.end(), [](int value) { return value == 1; }),
      "concurrent trajectory samples match the serial results exactly");

  auto trajectory = std::make_shared<RpeTrajectory>(circle);
  LineEvent axis;
  axis.startTime = 0.0;
  axis.endTime = 8.0;
  axis.trajectory = trajectory;
  std::array<std::vector<LineEvent>, 3> tracks;
  std::array<EventCursor, 3> cursors;
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    axis.trajectoryAxis = static_cast<int>(i);
    axis.trajectoryScale = i == 0 ? 1.0 / 1350.0 : i == 1 ? 1.0 / 900.0 : 1.0;
    tracks[i].push_back(axis);
  }
  for (const double time : {0.0, 1.0, 2.0, 4.0, 2.0, 8.0}) {
    const auto point = serialTrajectory.sample(time / 8.0);
    const std::array<double, 3> values{point.x, point.y, point.rotation};
    for (const std::size_t i : {2U, 0U, 1U}) {
      require(exactlyEqual(EventUtils::getEventVal(time, tracks[i], cursors[i]),
          values[i] * tracks[i][0].trajectoryScale), "shared X Y and rotation events preserve the sampled axis and scale exactly");
    }
  }
}

void testKeyboardJudgement() {
  using namespace rechigros::game;
  constexpr float delta = 1.0F / 60.0F;
  const GameplaySession::Viewport viewport{1600, 900, 16.0F / 9.0F, 1, 380};
  const auto makeChart = [](std::vector<Note> notes) {
    Chart chart;
    chart.formatVersion = 3;
    auto line = std::make_unique<JudgeLine>();
    line->bpm = 120;
    SpeedEvent speed;
    speed.endTime = 1e9;
    speed.value = speed.endValue = 1;
    line->speedEvents.push_back(speed);
    line->notesAbove = std::move(notes);
    chart.judgeLineList.push_back(std::move(line));
    chart.prepareRuntime();
    return chart;
  };
  const auto heads = [](const Chart& chart) {
    return std::count_if(chart.allNotesSorted.begin(), chart.allNotesSorted.end(), [](const Note* note) {
      return note->holdActive || note->judgeResult >= 0;
    });
  };

  for (int key = 0; key < GameplaySession::KEY_COUNT; ++key) {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=64, .positionX=20}});
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    session.keyDown(-1);
    session.keyDown(GameplaySession::KEY_COUNT);
    session.update(0.95, delta);
    require(!session.keyboardHeld() && heads(chart) == 0, "out-of-range keys cannot judge");
    session.keyDown(key);
    session.update(0.95, delta);
    require(chart.allNotesSorted[0]->judgeResult == 0, "every letter can hit a tap without coordinates");
    require(session.liveTouches().empty() && session.blockedTouches().empty(),
        "keyboard contact does not create a finger or a blocked-touch effect");
    require(session.takeSoundEvents() == std::vector<int>{NOTE_TAP}, "a keyboard tap emits the normal hit sound");
    session.keyUp(key);
    require(!session.keyboardHeld(), "each letter releases its own held state");
  }

  for (const int first : {NOTE_TAP, NOTE_HOLD}) {
    for (const int second : {NOTE_TAP, NOTE_HOLD}) {
      auto chart = makeChart({Note{.type=first, .time=64, .holdTime=128, .positionX=-10},
          Note{.type=second, .time=64, .holdTime=128, .positionX=10}});
      GameplaySession session;
      session.setChart(&chart);
      session.keyDown(0);
      session.keyDown(0);
      session.update(0.95, delta);
      require(heads(chart) == 1, "one press claims only one tap or hold head in a chord");
      session.keyDown(0);
      session.update(0.96, delta);
      require(heads(chart) == 1, "a repeated key-down cannot claim another head");
      session.keyDown(25);
      session.update(0.97, delta);
      require(heads(chart) == 2, "a second letter claims the other head independently");
    }
  }
  {
    std::vector<Note> notes(GameplaySession::KEY_COUNT);
    for (std::size_t i = 0; i < notes.size(); ++i) {
      notes[i].type = i % 2 == 0 ? NOTE_TAP : NOTE_HOLD;
      notes[i].time = 64;
      notes[i].holdTime = 128;
      notes[i].positionX = static_cast<double>(i) * 2.0;
    }
    auto chart = makeChart(std::move(notes));
    GameplaySession session;
    session.setChart(&chart);
    for (int key = 0; key < GameplaySession::KEY_COUNT; ++key) session.keyDown(key);
    session.update(0.95, delta);
    require(heads(chart) == GameplaySession::KEY_COUNT, "all 26 simultaneous presses have separate head claims");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=64}, Note{.type=NOTE_TAP, .time=64},
        Note{.type=NOTE_TAP, .time=64}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.keyUp(0);
    session.update(0.95, delta);
    require(heads(chart) == 1 && !session.keyboardHeld(), "a short tap survives a release in the same frame");
    session.keyDown(0);
    session.keyUp(0);
    session.keyDown(0);
    session.keyUp(0);
    session.update(0.96, delta);
    require(heads(chart) == 3 && !session.keyboardHeld(), "separate short strikes in one frame keep separate claims");
  }
  for (const int type : {NOTE_TAP, NOTE_HOLD}) {
    auto chart = makeChart({Note{.type=type, .time=64, .holdTime=128}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.update(0.5, delta);
    session.update(0.95, delta);
    require(heads(chart) == 0, "a held letter does not automatically hit a later tap or hold head");
    session.keyUp(0);
    session.keyDown(0);
    session.update(0.96, delta);
    require(heads(chart) == 1, "releasing and pressing the same letter produces a new strike");
  }

  for (const bool challenge : {false, true}) {
    for (const int nextType : {NOTE_TAP, NOTE_HOLD}) {
      auto chart = makeChart({Note{.type=NOTE_HOLD, .time=64, .holdTime=256},
          Note{.type=NOTE_TAP, .time=68, .positionX=-10},
          Note{.type=nextType, .time=72, .holdTime=256, .positionX=10}});
      GameplaySession session;
      session.setChart(&chart, challenge);
      session.keyDown(0);
      session.update(0.98, delta);
      require(chart.allNotesSorted[0]->holdActive && !chart.allNotesSorted[1]->isJudged,
          "the initial hold head activates without claiming its following tap");
      session.keyDown(1);
      session.update(1.10, delta);
      require(chart.allNotesSorted[0]->holdActive && chart.allNotesSorted[1]->judgeResult == 0,
          "a tap beside an active hold is not stolen by a closer future head");
      require(chart.allNotesSorted[2]->judgeResult < 0 && !chart.allNotesSorted[2]->holdActive,
          "the future head waits for its own keyboard strike");
      session.keyDown(2);
      session.update(1.13, delta);
      const auto& next = *chart.allNotesSorted[2];
      require(nextType == NOTE_HOLD ? next.holdActive && next.holdPerfect : next.judgeResult == 0,
          "the next keyboard strike hits the following head while the original hold stays active");
      session.update(5.0, delta);
      session.update(5.2, delta);
      require(session.judgement().counts()[0] == 3 && session.judgement().counts()[3] == 0,
          "a hold with nearby tap and hold heads finishes without a dropped note");
    }
  }

  for (const bool challenge : {false, true}) {
    std::vector<Note> notes{Note{.type=NOTE_HOLD, .time=64, .holdTime=256}};
    for (int index = 1; index <= 24; ++index) {
      notes.push_back(Note{.type=index % 4 == 0 ? NOTE_HOLD : NOTE_TAP,
          .time=64.0 + index * 4.0, .holdTime=256, .positionX=index % 2 == 0 ? -10.0 : 10.0});
    }
    auto chart = makeChart(std::move(notes));
    GameplaySession session;
    session.setChart(&chart, challenge);
    session.setReplayRecording(true);
    session.keyDown(0);
    session.update(0.98, delta);
    for (std::size_t index = 1; index < chart.allNotesSorted.size(); ++index) {
      const auto* note = chart.allNotesSorted[index];
      session.keyDown(1);
      session.keyUp(1);
      session.update(note->sect + 0.04, delta);
      require(note->type == NOTE_HOLD ? note->holdActive : note->judgeResult == 0,
          "dense taps and hold heads stay in order while one letter sustains the active holds");
      require(session.recordedReplay().size() == index + 1
              && session.recordedReplay().back().noteIndex == static_cast<int>(index),
          "each dense keyboard strike records the intended next head instead of a closer future head");
    }
    session.update(chart.chartEndTimeSec + 0.1, delta);
    require(session.judgement().counts()[0] == static_cast<int>(chart.allNotesSorted.size())
            && session.judgement().counts()[3] == 0,
        "a held keyboard contact and repeated tap strikes finish a dense mixed sequence without misses");
    const auto entries = session.recordedReplay();
    const auto result = session.judgement().counts();
    GameplaySession player;
    player.setChart(&chart, challenge);
    player.setReplayPlayback(entries);
    for (const auto& entry : entries) player.update(entry.timeSec, delta);
    require(player.judgement().counts() == result,
        "the dense hold and tap keyboard sequence replays with the same judgements");
  }

  for (const bool challenge : {false, true}) {
    const auto windows = JudgementEngine(0, challenge).windows();
    for (const int type : {NOTE_TAP, NOTE_HOLD}) {
      for (const double late : {windows.perfect * 0.5, windows.good - 0.0001}) {
        auto chart = makeChart({Note{.type=type, .time=(1.0 - late) * 64.0, .holdTime=128, .positionX=-10},
            Note{.type=NOTE_TAP, .time=(1.0 + (windows.good + windows.bad) * 0.5) * 64.0, .positionX=10}});
        GameplaySession session;
        session.setChart(&chart, challenge);
        session.keyDown(0);
        session.update(1.0, delta);
        const auto& lateNote = *chart.allNotesSorted[0];
        const int expected = late < windows.perfect ? 0 : 1;
        require(type == NOTE_HOLD ? lateNote.holdActive && lateNote.holdPerfect == (expected == 0)
                                 : lateNote.judgeResult == expected,
            "a still-hittable late head wins over a distant early bad tap");
        require(chart.allNotesSorted[1]->judgeResult < 0 && !chart.allNotesSorted[1]->isJudged,
            "a distant early bad tap does not steal a late keyboard hit");
      }
    }
    for (const int type : {NOTE_TAP, NOTE_HOLD}) {
      auto chart = makeChart({Note{.type=type, .time=(1.0 - windows.good - 0.0001) * 64.0, .holdTime=128},
          Note{.type=NOTE_TAP, .time=(1.0 + (windows.good + windows.bad) * 0.5) * 64.0}});
      GameplaySession session;
      session.setChart(&chart, challenge);
      session.keyDown(0);
      session.update(1.0, delta);
      require(chart.allNotesSorted[0]->judgeResult == 3,
          "a keyboard press cannot rescue a head past the existing late miss limit");
      require(chart.allNotesSorted[1]->judgeResult < 0 && !chart.allNotesSorted[1]->isJudged,
          "a just-expired closer head does not redirect a keyboard strike into a distant early bad");
    }
    for (const int first : {NOTE_TAP, NOTE_HOLD}) {
      for (const int second : {NOTE_TAP, NOTE_HOLD}) {
        auto chart = makeChart({Note{.type=first, .time=(1.0 - windows.good * 0.9) * 64.0, .holdTime=128},
            Note{.type=second, .time=(1.0 + windows.perfect * 0.25) * 64.0, .holdTime=128}});
        GameplaySession session;
        session.setChart(&chart, challenge);
        session.keyDown(0);
        session.update(1.0, delta);
        const auto& older = *chart.allNotesSorted[0];
        require(first == NOTE_HOLD ? older.holdActive && !older.holdPerfect : older.judgeResult == 1,
            "an older valid head keeps priority over a closer future keyboard candidate");
        require(chart.allNotesSorted[1]->judgeResult < 0 && !chart.allNotesSorted[1]->holdActive,
            "a future head cannot leave an earlier hittable head behind");
      }
    }
  }

  {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=60, .positionX=-10},
        Note{.type=NOTE_TAP, .time=68, .positionX=10}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.update(1.0, delta);
    require(chart.allNotesSorted[0]->judgeResult == 0 && chart.allNotesSorted[1]->judgeResult < 0,
        "equal keyboard timing distances keep stable chronological priority");
    session.keyDown(1);
    session.update(1.0, delta);
    require(session.judgement().counts()[0] == 2,
        "another letter independently claims the remaining equally close head");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=0.84 * 64.0},
        Note{.type=NOTE_TAP, .time=1.02 * 64.0, .positionX=10}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.keyDown(1);
    session.update(1.0, delta);
    require(chart.allNotesSorted[0]->judgeResult == 1 && chart.allNotesSorted[1]->judgeResult == 0,
        "simultaneous letter strikes claim both the closest head and the remaining late head");
  }
  for (const bool challenge : {false, true}) {
    const auto windows = JudgementEngine(0, challenge).windows();
    for (const int first : {NOTE_TAP, NOTE_HOLD}) {
      for (const int second : {NOTE_TAP, NOTE_HOLD}) {
        auto chart = makeChart({Note{.type=first, .time=(1.0 - windows.good - 0.0001) * 64.0, .holdTime=128},
            Note{.type=second, .time=(1.0 + windows.perfect * 0.25) * 64.0, .holdTime=128}});
        GameplaySession session;
        session.setChart(&chart, challenge);
        session.keyDown(0);
        session.update(1.0, delta);
        require(chart.allNotesSorted[0]->judgeResult == 3,
            "an expired head keeps its normal miss even when a valid new head is closer");
        const auto& valid = *chart.allNotesSorted[1];
        require(second == NOTE_HOLD ? valid.holdActive && valid.holdPerfect : valid.judgeResult == 0,
            "an expired head never swallows a valid closer keyboard hit");
      }
    }
    {
      auto chart = makeChart({Note{.type=NOTE_TAP, .time=(1.0 - windows.bad - 0.0001) * 64.0},
          Note{.type=NOTE_TAP, .time=(1.0 + (windows.good + windows.bad) * 0.5) * 64.0}});
      GameplaySession session;
      session.setChart(&chart, challenge);
      session.keyDown(0);
      session.update(1.0, delta);
      require(chart.allNotesSorted[0]->judgeResult == 3 && chart.allNotesSorted[1]->judgeResult == 2,
          "a far expired head does not suppress the existing early bad judgement");
    }
    {
      auto chart = makeChart({Note{.type=NOTE_TAP, .time=(1.0 - windows.good - 0.0001) * 64.0},
          Note{.type=NOTE_TAP, .time=(1.0 + (windows.good + windows.bad) * 0.5) * 64.0}});
      GameplaySession session;
      session.setChart(&chart, challenge);
      session.update(1.0, delta);
      session.keyDown(0);
      session.update(1.001, delta);
      require(chart.allNotesSorted[1]->judgeResult == 2,
          "an already settled miss does not block the next keyboard candidate");
    }
  }
  {
    auto touchChart = makeChart({Note{.type=NOTE_TAP, .time=0.84 * 64.0},
        Note{.type=NOTE_TAP, .time=1.02 * 64.0}});
    auto keyboardChart = makeChart({Note{.type=NOTE_TAP, .time=0.84 * 64.0},
        Note{.type=NOTE_TAP, .time=1.02 * 64.0}});
    GameplaySession touch, keyboard;
    touch.setViewport(viewport);
    touch.setChart(&touchChart);
    keyboard.setChart(&keyboardChart);
    touch.touchDown(1, 800, 450);
    keyboard.keyDown(0);
    touch.update(1.0, delta);
    keyboard.update(1.0, delta);
    require(touchChart.allNotesSorted[0]->judgeResult == 1 && touchChart.allNotesSorted[1]->judgeResult < 0,
        "touch candidate priority keeps its original spatial and chronological rules");
    require(keyboardChart.allNotesSorted[0]->judgeResult == 1 && keyboardChart.allNotesSorted[1]->judgeResult < 0,
        "keyboard candidates also keep an older valid head ahead of a closer future head");
  }

  for (const bool challenge : {false, true}) {
    for (const int type : {NOTE_TAP, NOTE_HOLD}) {
      for (const double time : {0.75, 0.79, 0.85, 0.95, 1.0, 1.05, 1.10, 1.17, 1.19, 1.23}) {
        auto keyboardChart = makeChart({Note{.type=type, .time=64, .holdTime=128}});
        auto touchChart = makeChart({Note{.type=type, .time=64, .holdTime=128}});
        GameplaySession keyboard, touch;
        keyboard.setViewport(viewport);
        touch.setViewport(viewport);
        keyboard.setChart(&keyboardChart, challenge);
        touch.setChart(&touchChart, challenge);
        keyboard.keyDown(0);
        touch.touchDown(1, 800, 450);
        keyboard.update(time, delta);
        touch.update(time, delta);
        const auto& keyNote = *keyboardChart.allNotesSorted[0];
        const auto& touchNote = *touchChart.allNotesSorted[0];
        require(keyNote.judgeResult == touchNote.judgeResult && keyNote.holdActive == touchNote.holdActive
                && keyNote.holdPerfect == touchNote.holdPerfect,
            "keyboard and central touches share timing windows and hold-head classification");
      }
    }
  }
  {
    PracticeJudgeWindows windows;
    windows.setPerfectMs(20);
    windows.setGoodMs(40);
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=64}});
    GameplaySession session;
    session.setChart(&chart);
    session.judgement().setPracticeEnabled(true);
    session.judgement().setPracticeWindows(&windows);
    session.keyDown(0);
    session.update(0.95, delta);
    require(chart.allNotesSorted[0]->judgeResult == 2, "keyboard strikes retain practice window overrides");
    for (const bool validNext : {false, true}) {
      auto competing = makeChart({Note{.type=NOTE_HOLD, .time=(1.0 - windows.goodSec() - 0.0001) * 64.0, .holdTime=128},
          Note{.type=NOTE_TAP, .time=(1.0 + (validNext ? windows.perfectSec() * 0.5 : 0.15)) * 64.0}});
      GameplaySession practice;
      practice.setChart(&competing);
      practice.judgement().setPracticeEnabled(true);
      practice.judgement().setPracticeWindows(&windows);
      practice.keyDown(0);
      practice.update(1.0, delta);
      require(competing.allNotesSorted[0]->judgeResult == 3,
          "keyboard candidate comparison does not extend a practice hold's late miss window");
      require(competing.allNotesSorted[1]->judgeResult == (validNext ? 0 : -1),
          "practice windows distinguish a valid closer head from a distant early bad candidate");
    }
  }

  for (const int type : {NOTE_DRAG, NOTE_FLICK}) {
    for (const bool releaseAfterPrime : {false, true}) {
      auto chart = makeChart({Note{.type=type, .time=64, .positionX=-10},
          Note{.type=type, .time=64, .positionX=10}, Note{.type=type, .time=96, .positionX=20}});
      GameplaySession session;
      session.setChart(&chart);
      session.keyDown(0);
      session.update(0.5, delta);
      session.update(0.8, delta);
      require(!chart.allNotesSorted[0]->preJudge && !chart.allNotesSorted[1]->preJudge,
          "held keyboard contact waits for the drag or flick priming window");
      session.update(0.95, delta);
      require(chart.allNotesSorted[0]->preJudge && chart.allNotesSorted[1]->preJudge && heads(chart) == 0,
          "one held letter primes every eligible drag or flick without settling early");
      if (releaseAfterPrime) session.keyUp(0);
      session.update(1.0, delta);
      require(session.judgement().counts()[0] == 2, "primed drag and flick judgements survive a release");
      session.update(1.45, delta);
      require(chart.allNotesSorted[2]->preJudge == !releaseAfterPrime,
          "only continuous keyboard contact primes the next drag or flick");
      session.update(1.5, delta);
      if (releaseAfterPrime) session.update(1.7, delta);
      require(chart.allNotesSorted[2]->judgeResult == (releaseAfterPrime ? 3 : 0),
          "held contact catches successive drag and flick notes without a new strike");
    }
    const double window = type == NOTE_DRAG ? 0.1 : 0.14;
    auto chart = makeChart({Note{.type=type, .time=64}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0, false);
    session.update(1.0 - window - 0.0001, delta);
    require(!chart.allNotesSorted[0]->preJudge, "continuous keyboard contact cannot prime outside the window");
    session.update(1.0 - window + 0.0001, delta);
    require(chart.allNotesSorted[0]->preJudge, "continuous keyboard contact primes inside the existing window");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_DRAG, .time=64}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.update(0.81, delta);
    require(chart.allNotesSorted[0]->preJudge && !chart.allNotesSorted[0]->dragPrimed,
        "a new keyboard press retains the existing early drag claim path");
    session.keyUp(0);
    session.update(1.0, delta);
    require(chart.allNotesSorted[0]->judgeResult == 0, "an early claimed drag settles through the normal branch");
  }

  {
    auto chart = makeChart({Note{.type=NOTE_HOLD, .time=64, .holdTime=128, .positionX=-10},
        Note{.type=NOTE_HOLD, .time=64, .holdTime=128, .positionX=10}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.keyDown(1);
    session.update(0.95, delta);
    require(heads(chart) == 2, "two letters activate two separate hold heads");
    session.keyUp(0);
    session.update(1.1, delta);
    session.keyDown(25);
    session.keyUp(1);
    session.update(1.2, delta);
    require(chart.allNotesSorted[0]->holdActive && chart.allNotesSorted[1]->holdActive,
        "one different letter sustains multiple active holds after the starting keys release");
    session.keyUp(25);
    for (int frame = 0; frame < 3; ++frame) session.update(1.22 + frame * 0.02, delta);
    require(chart.allNotesSorted[0]->holdActive && chart.allNotesSorted[1]->holdActive,
        "keyboard hold releases retain the normal safe-frame budget");
    session.update(1.28, delta);
    require(session.judgement().counts()[3] == 2, "all active holds break after every key releases beyond the safe frames");
  }
  for (const double hit : {0.88, 0.95}) {
    auto chart = makeChart({Note{.type=NOTE_HOLD, .time=64, .holdTime=128}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.update(hit, delta);
    session.update(2.77, delta);
    require(chart.allNotesSorted[0]->holdActive, "a keyboard hold waits for the existing tail settlement window");
    session.update(2.79, delta);
    require(chart.allNotesSorted[0]->judgeResult == (hit == 0.88 ? 1 : 0),
        "keyboard hold tails retain the head grade and early settlement rule");
    session.keyUp(0);
    session.update(3.0, delta);
    require(session.takeSoundEvents() == std::vector<int>{NOTE_TAP}, "hold tail settlement does not repeat its head sound");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=64}, Note{.type=NOTE_TAP, .time=64, .positionX=10}});
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    session.touchDown(-1, 800, 450);
    session.keyDown(0);
    session.update(0.95, delta);
    require(session.judgement().counts()[0] == 2 && session.liveTouches().size() == 1,
        "mouse or touch and keyboard presses keep separate identities and head claims");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_HOLD, .time=64, .holdTime=128}});
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    session.touchDown(1, 800, 450);
    session.update(0.95, delta);
    session.keyDown(0, false);
    session.touchUp(1);
    session.update(1.1, delta);
    session.touchDown(2, 800, 450, false);
    session.keyUp(0);
    session.update(1.2, delta);
    require(chart.allNotesSorted[0]->holdActive && session.takeSoundEvents().size() == 1,
        "continuous hold contact can hand off between a touch and a letter without another head strike");
  }
  {
    auto chart = makeChart({Note{.type=NOTE_TAP, .time=64}});
    GameplaySession session;
    session.setChart(&chart);
    session.keyDown(0);
    session.settleInputs();
    session.update(0.95, delta);
    require(session.keyboardHeld() && heads(chart) == 0, "settling input retains held keys but discards press edges");
    session.cancelInputs();
    session.update(0.96, delta);
    require(!session.keyboardHeld() && heads(chart) == 0, "cancelled keys cannot judge after focus loss");
    session.keyDown(0);
    session.setChart(&chart);
    session.update(0.97, delta);
    require(!session.keyboardHeld() && heads(chart) == 0, "a new chart drops both keyboard contact and queued strikes");
    session.setAutoplay(true);
    session.keyDown(0);
    session.update(0.95, delta);
    require(heads(chart) == 0, "keyboard input cannot hit a note early during autoplay");
    session.setAutoplay(false);
    session.update(0.96, delta);
    require(heads(chart) == 0, "autoplay does not retain keyboard strikes for manual judging");
  }
  {
    const std::vector<Note> notes{Note{.type=NOTE_TAP, .time=64, .positionX=10},
        Note{.type=NOTE_HOLD, .time=96, .holdTime=128, .positionX=-10},
        Note{.type=NOTE_DRAG, .time=128, .positionX=20}, Note{.type=NOTE_FLICK, .time=160, .positionX=-20}};
    auto chart = makeChart(notes);
    GameplaySession recorder;
    recorder.setChart(&chart);
    recorder.setReplayRecording(true);
    recorder.keyDown(0);
    recorder.update(0.95, delta);
    recorder.keyDown(1);
    recorder.keyUp(0);
    for (const double time : {1.45, 1.95, 2.0, 2.4, 2.5, 3.29}) recorder.update(time, delta);
    require(recorder.judgement().counts()[0] == 4 && recorder.recordedReplay().size() == 5,
        "keyboard play records normal tap, hold press/release, drag and flick entries");
    auto playbackChart = makeChart(notes);
    GameplaySession player;
    player.setChart(&playbackChart);
    player.setReplayPlayback(recorder.recordedReplay());
    player.keyDown(25);
    player.update(0.9, delta);
    require(heads(playbackChart) == 0, "live keyboard input cannot alter replay judgements");
    for (const double time : {0.95, 1.45, 1.95, 2.0, 2.4, 2.5, 3.29}) player.update(time, delta);
    require(player.judgement().counts() == recorder.judgement().counts()
            && player.judgement().score() == recorder.judgement().score(),
        "judgement-entry playback reproduces the keyboard run without keyboard input");
  }
}
}

int main(){
  using namespace rechigros::game;
  testEventCursors();
  testTrajectoryCache();
  testKeyboardJudgement();
  const auto singleNoteChart=[](int type,double holdSeconds=0.0){Chart chart;chart.formatVersion=3;auto line=std::make_unique<JudgeLine>();line->bpm=120;SpeedEvent speed;speed.endTime=1e9;speed.value=speed.endValue=1;line->speedEvents.push_back(speed);Note note;note.type=type;note.time=64;note.holdTime=holdSeconds/(PGR_BEAT/120.0);note.positionX=0;line->notesAbove.push_back(note);chart.judgeLineList.push_back(std::move(line));chart.prepareRuntime();return chart;};
  require(close(HitOffsetIndicator::angleForDiff(-0.220,0.220),-60.0),"early offset angle");
  require(close(HitOffsetIndicator::angleForDiff(0.040,0.140),60.0*0.040/0.140),"challenge offset angle");
  require(HitOffsetIndicator::judgementForOffset(0.080,0.080,0.180,0.220)==HitOffsetIndicator::Judgement::Perfect,"perfect boundary");
  require(!HitOffsetIndicator::shouldShowCommitMark(NOTE_HOLD,false,HitOffsetIndicator::Judgement::Perfect),"hold tail mark suppression");
  require(HitOffsetIndicator::formatOffsetMs(-0.008)=="-008ms","offset formatting");
  // Rounding is floor(x + 0.5): a value sitting exactly on a half moves towards positive
  // infinity. Rounding a half away from zero instead would print -001ms where this rule
  // prints -000ms, so these boundaries pin the rule.
  require(HitOffsetIndicator::formatOffsetMs(-0.0005)=="+000ms","negative half rounds up to zero");
  require(HitOffsetIndicator::formatOffsetMs(0.0005)=="+001ms","positive half rounds up");
  require(HitOffsetIndicator::formatOffsetMs(-0.0015)=="-001ms","negative half at two ms rounds up");
  require(HitOffsetIndicator::formatOffsetMs(-0.0085)=="-008ms","negative half at nine ms rounds up");
  require(HitOffsetIndicator::formatOffsetMs(0.9999)=="+999ms","the readout clamps at the top");
  require(HitOffsetIndicator::formatOffsetMs(-0.9999)=="-999ms","the readout clamps at the bottom");

  BpmTimeline timeline({0,32},{120,240},{0,0.5});
  require(close(timeline.beatToSec(16),0.25),"beat to second");
  require(close(timeline.beatToSec(64),0.75),"BPM segment conversion");
  require(close(timeline.secToBeat(0.75),64),"second to beat");
  require(close(Easing::applyTween(2,0.25),0.25),"linear easing");
  require(close(Easing::cubicBezierYForX(0.5,0,0,1,1),0.5),"linear bezier");

  JudgeLine line;line.bpm=120;line.notesAbove.push_back(Note{.type=NOTE_TAP,.time=32});line.notesBelow.push_back(Note{.type=NOTE_FLICK,.time=16});line.mergeNotes();
  require(line.notes.size()==2&&line.notes.front().time==16&&!line.notes.front().isAbove,"note merge ordering");
  line.judgeLineMoveEvents.push_back(MoveEvent{.startTime=0,.endTime=32,.start=0.5,.end=1,.start2=0.5,.end2=0});
  line.judgeLineDisappearEvents.push_back(LineEvent{.startTime=0,.endTime=32,.start=0,.end=1});line.normalize();
  const auto state=line.fillState(0.25,16.0F/9.0F);require(close(state.xNorm,0.75),"line X interpolation");require(close(state.yNorm,0.75),"line Y interpolation");require(close(state.alpha,0.5),"line alpha interpolation");
  JudgeLine hidden;hidden.invertRotation=false;LineEvent alpha;alpha.startTime=0;alpha.endTime=100;alpha.start=-1;alpha.end=-1;hidden.judgeLineDisappearEvents.push_back(alpha);hidden.normalize();const auto hiddenState=hidden.fillState(0,16.0F/9.0F);require(hiddenState.hideLine&&hiddenState.hideNotes,"negative alpha extension");
  std::vector<SpeedEvent> speed(1);speed[0].startTime=0;speed[0].endTime=10;speed[0].value=1;speed[0].endValue=1;EventUtils::initSpeedEvents(speed);require(close(EventUtils::getFloorPosition(4,speed),4),"constant speed integral");
  // A linear speed ramp integrates straight through zero: the rate is zero at the midpoint
  // while the floor position still carries the area of the negative half.
  {SpeedEvent ramp;ramp.startTime=0;ramp.endTime=32;ramp.value=-1;ramp.endValue=1;ramp.type=1;std::vector<SpeedEvent> rampList{ramp};EventUtils::initSpeedEvents(rampList);require(close(EventUtils::speedAt(rampList,8),-0.5),"cross-zero ramp rate before the crossing");require(close(EventUtils::speedAt(rampList,16),0),"cross-zero ramp rate at the crossing");require(close(EventUtils::getFloorPosition(16,rampList),-8),"cross-zero ramp integral at the crossing");require(close(EventUtils::getFloorPosition(32,rampList),0),"cross-zero ramp integral over the whole segment");require(close(EventUtils::getFloorPosition(40,rampList),8),"cross-zero ramp extrapolates at its end rate");}
  // A hold authored with a negative duration keeps it: the tail sits before the head, the
  // drawn length is negative, and the chart still ends at the later of the two instants.
  {Chart chart;chart.formatVersion=0;auto holdLine=std::make_unique<JudgeLine>();holdLine->bpm=120;SpeedEvent holdSpeed;holdSpeed.endTime=1e9;holdSpeed.value=holdSpeed.endValue=1;holdLine->speedEvents.push_back(holdSpeed);Note holdNote;holdNote.type=NOTE_HOLD;holdNote.time=64;holdNote.holdTime=-32;holdNote.positionX=0;holdLine->notesAbove.push_back(holdNote);chart.judgeLineList.push_back(std::move(holdLine));chart.prepareRuntime();const auto* hold=chart.allNotesSorted.at(0);require(close(hold->sect,1)&&close(hold->secht,-0.5),"negative hold keeps its negative duration");require(close(hold->holdEndTime,0.5),"negative hold ends before it starts");require(close(hold->holdLength,-0.3),"negative hold length stays negative");require(close(chart.chartEndTimeSec,1),"chart end covers the later hold instant");}
  const auto pec=rechigros::chart::PecChartParser::parse("0\nbp 0 120\nn1 0 1 128 1 0\n# 2\n& 1.5\nn2 0 2 3 0 0 0\ncv 0 0 7\ncp 0 0 1024 700\nca 0 0 255\n");
  require(close(pec.offset,-0.15),"PEC offset");require(pec.judgeLineList.size()==1,"PEC line count");require(pec.allNotesSorted.size()==2,"PEC note count");require(pec.allNotesSorted[0]->type==NOTE_TAP&&close(pec.allNotesSorted[0]->speed,2),"PEC note modifier");require(close(pec.allNotesSorted[0]->xScale,1.5),"PEC X scale modifier");require(close(pec.judgeLineList[0]->speedEvents[0].value,1),"PEC speed normalization");
  const auto pecVisible=rechigros::chart::PecChartParser::parse("0\nbp 0 120\nn1 0 1.125 0 1 0\ncf 0 1 1.125 -120\n");require(pecVisible.allNotesSorted.size()==1&&close(pecVisible.allNotesSorted[0]->visibleTime,1),"PEC visibleTime encoding");
  const auto pecHidden=rechigros::chart::PecChartParser::parse("0\nbp 0 120\ncf 0 0 1 -1\n");const auto pecHiddenState=pecHidden.judgeLineList[0]->fillState(0.5,16.0F/9.0F);require(close(pecHiddenState.alpha,-1)&&pecHiddenState.hideLine,"PEC negative alpha encoding");
  Chart runtime;runtime.formatVersion=3;auto runtimeLine1=std::make_unique<JudgeLine>();runtimeLine1->bpm=120;SpeedEvent runtimeSpeed;runtimeSpeed.endTime=1e9;runtimeSpeed.value=runtimeSpeed.endValue=1;runtimeLine1->speedEvents.push_back(runtimeSpeed);Note runtimeHold;runtimeHold.type=NOTE_HOLD;runtimeHold.time=32;runtimeHold.holdTime=32;runtimeHold.speed=2;runtimeLine1->notesAbove.push_back(runtimeHold);Note runtimeTap;runtimeTap.type=NOTE_TAP;runtimeTap.time=64;runtimeLine1->notesAbove.push_back(runtimeTap);Note runtimeFake=runtimeTap;runtimeFake.isFake=true;runtimeLine1->notesBelow.push_back(runtimeFake);auto runtimeLine2=std::make_unique<JudgeLine>();runtimeLine2->bpm=120;runtimeLine2->speedEvents.push_back(runtimeSpeed);runtimeLine2->notesAbove.push_back(runtimeTap);runtime.judgeLineList.push_back(std::move(runtimeLine1));runtime.judgeLineList.push_back(std::move(runtimeLine2));runtime.prepareRuntime();
  require(runtime.allNotesSorted.size()==3&&runtime.clickEffectsSorted.size()==3,"fake note runtime exclusion");require(close(runtime.allNotesSorted[0]->sect,0.5)&&close(runtime.allNotesSorted[0]->holdEndTime,1),"runtime note seconds");require(close(runtime.allNotesSorted[0]->holdEndFloorPosition,70.4)&&close(runtime.allNotesSorted[0]->holdLength,0.6),"official hold geometry");require(runtime.allNotesSorted[1]->morebets==1&&runtime.allNotesSorted[2]->morebets==1,"multi press marker");require(runtime.allNotesSorted[1]->nearNotes.size()==1,"near note competition");require(close(runtime.chartEndTimeSec,1),"chart end time");runtime.allNotesSorted[0]->clicked=true;runtime.resetRuntime();require(!runtime.allNotesSorted[0]->clicked,"runtime reset");
  JudgementEngine judge(4);Note jp,jg,jb,jm;jp.type=jg.type=jb.type=jm.type=NOTE_TAP;require(judge.commit(jp,JudgementEngine::Judgement::Perfect,0.010,1),"perfect commit");require(judge.commit(jg,JudgementEngine::Judgement::Good,-0.010,2),"good commit");require(judge.commit(jb,JudgementEngine::Judgement::Bad,0.2,3),"bad commit");require(judge.commit(jm,JudgementEngine::Judgement::Miss,0.25,4),"miss commit");require(!judge.commit(jp,JudgementEngine::Judgement::Miss,0,5),"duplicate commit protection");const auto play=judge.result();require(play.score==421250&&close(play.accuracy,41.25),"the score formula");require(play.maxCombo==2&&play.perfect==1&&play.good==1&&play.bad==1&&play.miss==1,"judgement counts");require(play.goodLate==1&&close(play.stdDevMs,10),"timing statistics");require(!play.isFullCombo()&&!play.isAllPerfect(),"result flags");
  require(JudgementEngine::checkNoteCandidateReplaces(true,NOTE_TAP,0.050,0.050,NOTE_HOLD,0.045,0.045,0.7,0.2),"tap hold candidate distance");require(!JudgementEngine::checkNoteCandidateReplaces(true,NOTE_TAP,0.050,0.050,NOTE_DRAG,-0.001,0.001,0.5,0.1),"drag candidate protection");require(close(JudgementEngine::lateMissLimitSec(NOTE_FLICK,{0.080,0.180,0.220}),0.140),"flick miss window");require(close(JudgementEngine::judgePositionScalePx(900,900,1600),90),"judge position scale");
  JudgementEngine::FlickTracker flick(0,0);const auto flickThreshold=JudgementEngine::flickJudgeSpeed(380);flick.move(0.16F,0);flick.advanceFrame(1.0F/60.0F,flickThreshold);require(!flick.newFlick(),"first flick frame");flick.move(0.32F,0);flick.advanceFrame(1.0F/60.0F,flickThreshold);require(flick.newFlick(),"two frame flick");
  GameplaySession::Viewport viewport{1600,900,16.0F/9.0F,1,380};
  auto tapChart=singleNoteChart(NOTE_TAP);GameplaySession tapSession;tapSession.setViewport(viewport);tapSession.setChart(&tapChart);tapSession.touchDown(1,800,450);tapSession.update(0.95,1.0F/60.0F);require(tapChart.allNotesSorted[0]->judgeResult==0&&tapSession.judgement().score()==1000000,"tap session perfect");const auto tapSounds=tapSession.takeSoundEvents();require(tapSounds.size()==1&&tapSounds[0]==NOTE_TAP,"tap sound event");require(tapSession.takeSoundEvents().empty(),"tap sound event drains once");
  {
    for (const int type : {NOTE_TAP, NOTE_HOLD}) {
      auto manualChart = singleNoteChart(type, 1.0);
      auto autoChart = singleNoteChart(type, 1.0);
      manualChart.allNotesSorted[0]->hitSound = "custom-hit.wav";
      autoChart.allNotesSorted[0]->hitSound = "custom-hit.wav";
      GameplaySession manual;
      manual.setViewport(viewport);
      manual.setChart(&manualChart);
      GameplaySession scheduled;
      scheduled.setViewport(viewport);
      scheduled.setChart(&autoChart);
      scheduled.setAutoplay(true);
      std::vector<GameplaySession::SoundEvent> manualEvents;
      const auto submit = [&](int kind, const std::string& sound) { manualEvents.push_back({kind, sound}); };
      manual.setLiveSoundSink(submit);
      scheduled.setLiveSoundSink(submit);
      manual.update(0.90, 1.0F / 120.0F);
      scheduled.update(0.90, 1.0F / 120.0F);
      require(manual.takeDetailedSoundEvents().empty()
              && scheduled.takeDetailedSoundEvents().empty(),
          "neither play mode emits an unjudged effect");
      manual.touchDown(1, 800, 450);
      manual.update(0.95, 1.0F / 120.0F);
      require(manual.takeDetailedSoundEvents().empty(), "live sound bypasses the end-of-update queue");
      require(manualEvents.size() == 1 && manualEvents[0].type == NOTE_TAP
              && manualEvents[0].hitSound == "custom-hit.wav",
          "a manual tap or hold head submits its complete effect in the hit update");
      scheduled.update(0.95, 1.0F / 120.0F);
      require(scheduled.takeDetailedSoundEvents().empty(),
          "scheduled sound waits for note time instead of predicting a manual press");
      scheduled.update(1.0, 1.0F / 120.0F);
      const auto autoEvents = scheduled.takeDetailedSoundEvents();
      require(autoEvents.size() == 1 && autoEvents[0].type == manualEvents[0].type
              && autoEvents[0].hitSound == manualEvents[0].hitSound,
          "manual and scheduled hits select the same effect and custom PCM");
      manual.update(1.0, 1.0F / 120.0F);
      require(manualEvents.size() == 1 && manual.takeDetailedSoundEvents().empty(),
          "a manual effect is not deferred or replayed at the note's scheduled time");
    }
  }
  for (const int type : {NOTE_DRAG, NOTE_FLICK}) {
    for (const bool accept : {true, false}) {
      auto chart = singleNoteChart(type);
      auto& note = *chart.allNotesSorted[0];
      note.hitSound = "gesture.wav";
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      session.setReplayRecording(true);
      int live = 0;
      std::vector<std::uint64_t> requests;
      session.setLiveSoundSink([&](int kind, const std::string& sound) {
        require(kind == type && sound == note.hitSound, "fallback keeps the custom bank");
        ++live;
      }, [&](const Note& primed, std::uint64_t epoch) {
        require(&primed == &note && primed.preJudge && primed.sect == 1.0,
            "only an input-locked note is submitted at its authored beat");
        requests.push_back(epoch);
        return accept;
      });
      session.update(0.91, 1.0F / 60, 7);
      require(requests.empty() && live == 0, "an approaching unplayed note never sounds");
      session.keyDown(0);
      session.update(0.93, 1.0F / 60, 7);
      require(requests.size() == 1 && note.judgeResult < 0 && session.recordedReplay().empty(),
          "reserving audio does not score, record or present a judgement early");
      session.keyUp(0);
      session.update(0.96, 1.0F / 60, 7);
      if (accept) require(requests.size() == 1, "a latched gesture reserves only once");
      session.update(0.98, 1.0F / 60, 8);
      require(requests.back() == 8, "a still-latched gesture is rearmed on a resumed output");
      session.update(1.0, 1.0F / 60, 8);
      require(note.judgeResult == 0 && session.recordedReplay().size() == 1 && live == (accept ? 0 : 1),
          "the beat commits once, and only a declined reservation needs the live sound");
    }
  }
  for (const int type : {NOTE_TAP, NOTE_HOLD, NOTE_DRAG, NOTE_FLICK}) {
    auto chart = singleNoteChart(type, type == NOTE_HOLD ? 0.4 : 0.0);
    chart.allNotesSorted[0]->hitSound = "only-this-note.wav";
    GameplaySession session;
    session.setViewport(viewport);
    for (int attempt = 0; attempt < 2; ++attempt) {
      session.setChart(&chart);
      session.keyDown(0);
      session.update(.95, 1.F / 120, 21);
      auto events = session.takeDetailedSoundEvents();
      session.settleInputs(); // A resume or route change does not re-arm the same head.
      session.update(1., 1.F / 120, 22);
      auto rest = session.takeDetailedSoundEvents();
      events.insert(events.end(), rest.begin(), rest.end());
      session.update(1.5, 1.F / 120, 22);
      require(events.size() == 1 && events[0].noteIndex == 0 && events[0].hitSound == "only-this-note.wav"
              && session.takeDetailedSoundEvents().empty(),
          "the batched manual path emits each note identity once across a resume and rearms it on restart");
    }
  }
  // A hold's body feedback runs on chart time. Slowing playback must stretch the real
  // interval, not multiply the number of bursts the same hold emits.
  {
    const auto countHoldBursts = [&](double speed) {
      auto holdChart = singleNoteChart(NOTE_HOLD, 2.0);
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&holdChart);
      const double frameReal = 1.0 / 60.0;
      const double step = frameReal * speed;
      const double start = holdChart.allNotesSorted[0]->sect - 0.05;
      const double end = holdChart.allNotesSorted[0]->sect + 2.2;
      session.touchDown(1, 800, 450);
      session.update(start, static_cast<float>(frameReal));
      for (double time = start + step; time < end; time += step) {
        session.update(time, static_cast<float>(frameReal));
      }
      return session.takeHoldBodyBursts().size();
    };
    const auto burstsAt1x = countHoldBursts(1.0);
    const auto burstsAtLowSpeed = countHoldBursts(0.2);
    require(burstsAt1x >= 4, "a hold emits body bursts at the standard interval");
    require(burstsAtLowSpeed + 1 >= burstsAt1x && burstsAt1x + 1 >= burstsAtLowSpeed,
        "the burst count per hold does not grow at low speed");
  }

  // Drag on a fresh touch-down takes the CheckNote claim first: phase 2 sets isJudged for
  // every type except Flick, so the drag phase reads preJudge = isJudged = true and never
  // reaches the priming branch. Expect preJudge true, dragPrimed false, then a Perfect once
  // delta < 0.005. (note.sect = 64 * PGR_BEAT/120 = 1.0s)
  auto dragChart=singleNoteChart(NOTE_DRAG);GameplaySession dragSession;dragSession.setViewport(viewport);dragSession.setChart(&dragChart);dragSession.touchDown(1,800,450);dragSession.update(0.95,1.0F/60.0F);require(dragChart.allNotesSorted[0]->preJudge,"drag claimed via isJudged");require(!dragChart.allNotesSorted[0]->dragPrimed,"dragClaimed touch-down does not prime");dragSession.update(1.0,1.0F/60.0F);require(dragChart.allNotesSorted[0]->judgeResult==0,"drag session perfect");const auto dragSounds=dragSession.takeSoundEvents();require(dragSounds.size()==1&&dragSounds[0]==NOTE_DRAG,"drag sound event");
  // A finger already down when the note enters the priming window is the path that sets
  // dragPrimed: touch-down at 0.5s has delta 0.5 > BAD 0.22 so CheckNote skips the note.
  auto primeChart=singleNoteChart(NOTE_DRAG);GameplaySession primeSession;primeSession.setViewport(viewport);primeSession.setChart(&primeChart);primeSession.touchDown(1,800,450);primeSession.update(0.5,1.0F/60.0F);require(primeChart.allNotesSorted[0]->judgeResult<0,"drag not yet claimed");primeSession.update(0.95,1.0F/60.0F);require(primeChart.allNotesSorted[0]->dragPrimed&&primeChart.allNotesSorted[0]->preJudge,"held finger primes drag");primeSession.update(1.0,1.0F/60.0F);require(primeChart.allNotesSorted[0]->judgeResult==0,"primed drag perfect");
  auto flickChart=singleNoteChart(NOTE_FLICK);GameplaySession flickSession;flickSession.setViewport(viewport);flickSession.setChart(&flickChart);flickSession.touchDown(1,800,450);flickSession.update(0.90,1.0F/60.0F);flickSession.touchMove(1,814.4F,450);flickSession.update(0.92,1.0F/60.0F);flickSession.touchMove(1,828.8F,450);flickSession.update(0.94,1.0F/60.0F);require(flickChart.allNotesSorted[0]->preJudge,"flick prejudge");flickSession.update(1.0,1.0F/60.0F);require(flickChart.allNotesSorted[0]->judgeResult==0,"flick session perfect");const auto flickSounds=flickSession.takeSoundEvents();require(flickSounds.size()==1&&flickSounds[0]==NOTE_FLICK,"flick sound event");
  auto holdChart=singleNoteChart(NOTE_HOLD,1.0);GameplaySession holdSession;holdSession.setViewport(viewport);holdSession.setChart(&holdChart);holdSession.touchDown(1,800,450);holdSession.update(0.95,1.0F/60.0F);require(holdChart.allNotesSorted[0]->holdActive&&holdChart.allNotesSorted[0]->judgeResult<0,"hold head activation");const auto holdHeadSounds=holdSession.takeSoundEvents();require(holdHeadSounds.size()==1&&holdHeadSounds[0]==NOTE_TAP,"hold head tap sound event");holdSession.update(1.79,1.0F/60.0F);require(holdChart.allNotesSorted[0]->judgeResult==0,"hold tail settlement");require(holdSession.takeSoundEvents().empty(),"hold tail has no duplicate sound");
  auto brokenChart=singleNoteChart(NOTE_HOLD,1.0);GameplaySession brokenSession;brokenSession.setViewport(viewport);brokenSession.setChart(&brokenChart);brokenSession.touchDown(1,800,450);brokenSession.update(0.95,1.0F/60.0F);brokenSession.touchUp(1);for(int i=0;i<4;++i)brokenSession.update(1.05+i/60.0,1.0F/60.0F);require(brokenChart.allNotesSorted[0]->judgeResult==3,"hold safe frame miss");
  auto missChart=singleNoteChart(NOTE_TAP);GameplaySession missSession;missSession.setViewport(viewport);missSession.setChart(&missChart);missSession.update(1.19,1.0F/60.0F);require(missChart.allNotesSorted[0]->judgeResult==3,"automatic tap miss");require(missSession.takeSoundEvents().empty(),"miss has no sound event");
  auto areaChart=singleNoteChart(NOTE_TAP);areaChart.allNotesSorted[0]->judgeArea=2;GameplaySession areaSession;areaSession.setViewport(viewport);areaSession.setChart(&areaChart);require(close(areaSession.touchPosition(*areaChart.allNotesSorted[0],890,450,1.0),0.5),"spatial judge area scale");

  // --- Easing: 33 tween functions and their analytic integrals ---
  // Values derived by evaluating the tween formulas directly at the stated x.
  require(close(Easing::applyTween(0,0.5),0.0),"tween 0 is zero");
  require(close(Easing::applyTween(1,0.5),1.0),"tween 1 is one");
  require(close(Easing::applyTween(3,0.5),1.0-std::cos(0.25*3.14159265358979323846)),"sineIn");
  require(close(Easing::applyTween(6,0.5),0.25),"quadIn");
  require(close(Easing::applyTween(7,0.5),1.0-0.25),"quadOut");
  require(close(Easing::applyTween(9,0.5),0.125),"cubicIn");
  require(close(Easing::applyTween(12,0.5),0.0625),"quartIn");
  require(close(Easing::applyTween(15,0.5),0.03125),"quintIn");
  require(close(Easing::applyTween(18,0.5),std::pow(2.0,-5.0)),"expoIn");
  require(close(Easing::applyTween(21,0.5),1.0-std::sqrt(0.75)),"circIn");
  // backIn at 0.5: ((1.70158+1)*0.5 - 1.70158) * 0.25
  require(close(Easing::applyTween(24,0.5),((1.70158+1.0)*0.5-1.70158)*0.25),"backIn");
  require(close(Easing::applyTween(31,0.5),0.765625),"bounceOut");
  require(close(Easing::applyTween(30,0.5),0.234375),"bounceIn");
  require(close(Easing::applyTween(32,0.25),0.1171875),"bounceInOut");
  // inOut halves the argument then maps the two sides.
  require(close(Easing::applyTween(8,0.25),0.125),"quadInOut lower half");
  require(close(Easing::applyTween(8,0.75),1.0-0.125),"quadInOut upper half");
  // Integrals: intQuadIn = x^3/3, intCubicIn = x^4/4, linear = x^2/2.
  require(close(Easing::applyTweenInt(2,0.5),0.125),"linear integral");
  require(close(Easing::applyTweenInt(6,0.5),std::pow(0.5,3)/3.0),"quadIn integral at 0.5 = 0.5^3/3");
  require(close(Easing::applyTweenInt(9,0.5),std::pow(0.5,4)/4.0),"cubicIn integral");
  require(close(Easing::applyTweenInt(1,0.5),0.5),"tween 1 integral is x");
  // Out-variant integral identity: intOut(x) = x + intIn(1-x) - intIn(1).
  require(close(Easing::applyTweenInt(7,0.5),0.5+std::pow(0.5,3)/3.0-std::pow(1.0,3)/3.0),"quadOut integral");
  // RPE easing ids map through the 30-entry table {2,2,4,3,7,6,5,8,10,9,13,12,11,14,16,15,19,18,22,21,...}.
  // rpeEasingToTweenId uses idx = type + 1; rpeRawEasingToTweenId uses idx = max(1, type).
  require(Easing::rpeEasingToTweenId(0)==2,"rpe id 0 -> linear (table[1])");
  require(Easing::rpeEasingToTweenId(1)==4,"rpe id 1 -> sineOut (table[2])");
  require(Easing::rpeEasingToTweenId(2)==3,"rpe id 2 -> sineIn (table[3])");
  require(Easing::rpeEasingToTweenId(28)==29,"rpe id 28 -> elasticInOut (table[29])");
  require(Easing::rpeEasingToTweenId(29)==2,"out-of-range rpe id falls back to linear");
  require(Easing::rpeRawEasingToTweenId(0)==2,"raw rpe id 0 -> linear");
  require(Easing::rpeRawEasingToTweenId(1)==2,"raw rpe id 1 -> linear");
  require(Easing::rpeRawEasingToTweenId(2)==4,"raw rpe id 2 -> sineOut");
  require(Easing::apply(0,0.25)==0.25,"apply(rpe 0) is linear");
  // clampedTween remaps [left,right] onto [0,1]; linear is unaffected by the remap.
  require(close(Easing::clampedTween(2,0.5,0.25,0.75),0.5),"clamped linear midpoint");
  // quadIn over [0,1] restricted to [0,0.5]: y = (E(0.5p)-E(0))/(E(0.5)-E(0)) = p^2.
  require(close(Easing::clampedTween(6,0.5,0.0,0.5),0.25),"clamped quadIn half range");
  require(close(Easing::intClampedTween(2,0.5,0.0,1.0),0.125),"intClampedTween linear");
  // Bezier: the identity control points short-circuit to x.
  require(close(Easing::cubicBezierYForX(0.37,0,0,1,1),0.37),"bezier identity");
  // Symmetric ease-in-out cubic bezier is 0.5 at 0.5.
  require(close(Easing::cubicBezierYForX(0.5,0.42,0.0,0.58,1.0),0.5),"bezier symmetric midpoint");
  {const auto lut=Easing::buildBezierLut(0.42F,0.0F,0.58F,1.0F,128);require(lut.size()==128,"bezier lut size");
   require(close(Easing::lookupBezierLut(lut,0.5),0.5,2e-3),"bezier lut midpoint");}
  require(close(Easing::clamp01(-3.0),0.0)&&close(Easing::clamp01(7.0),1.0),"clamp01 range");

  // --- JudgementEngine windows and per-type rules ---
  {JudgementEngine normal(10,false);const auto w=normal.windows();
   require(close(w.perfect,0.080)&&close(w.good,0.180)&&close(w.bad,0.220),"normal windows");
   require(close(normal.judgeWindowSec(NOTE_TAP),0.220),"tap judge window is bad");
   require(close(normal.judgeWindowSec(NOTE_HOLD),0.180),"hold judge window is good");
   require(close(normal.judgeWindowSec(NOTE_DRAG),0.220),"drag judge window is bad");
   // calculate() bounds: strict < for perfect, strict < for good, <= for bad.
   require(normal.calculate(NOTE_TAP,0.0799)==JudgementEngine::Judgement::Perfect,"tap perfect");
   require(normal.calculate(NOTE_TAP,0.0800)==JudgementEngine::Judgement::Good,"tap good at window edge");
   require(normal.calculate(NOTE_TAP,0.1800)==JudgementEngine::Judgement::Bad,"tap bad at good edge");
   require(normal.calculate(NOTE_TAP,0.2200)==JudgementEngine::Judgement::Bad,"tap bad inclusive");
   require(normal.calculate(NOTE_TAP,0.2201)==JudgementEngine::Judgement::Miss,"tap miss past bad");
   // Drag and Flick have no GOOD or BAD branch at all.
   require(normal.calculate(NOTE_DRAG,0.0800)==JudgementEngine::Judgement::Miss,"drag miss past perfect");
   require(normal.calculate(NOTE_FLICK,0.0800)==JudgementEngine::Judgement::Miss,"flick miss past perfect");
   // Hold has no BAD branch either.
   require(normal.calculate(NOTE_HOLD,0.1800)==JudgementEngine::Judgement::Miss,"hold miss past good");
   // Late-miss limits: drag fixed 0.1, flick perfect*1.75, tap/hold good.
   require(close(JudgementEngine::lateMissLimitSec(NOTE_DRAG,w),0.100),"drag late miss");
   require(close(JudgementEngine::lateMissLimitSec(NOTE_FLICK,w),0.140),"flick late miss");
   require(close(JudgementEngine::lateMissLimitSec(NOTE_TAP,w),0.180),"tap late miss");
   require(close(JudgementEngine::lateMissLimitSec(NOTE_HOLD,w),0.180),"hold late miss");}
  // Challenge windows widen with challengeTimeSum: 0.040/0.090/0.140 + sum.
  {JudgementEngine challenge(10,true);const auto w=challenge.windows(0.010);
   require(close(w.perfect,0.050)&&close(w.good,0.100)&&close(w.bad,0.150),"challenge windows shift");}
  // Score: normal = acc*900000 + maxCombo*100000/n; challenge drops the combo term.
  {JudgementEngine normal(4,false);Note n0,n1,n2,n3;n0.type=n1.type=n2.type=n3.type=NOTE_TAP;
   normal.commit(n0,JudgementEngine::Judgement::Perfect,0.0,1);normal.commit(n1,JudgementEngine::Judgement::Perfect,0.0,2);
   normal.commit(n2,JudgementEngine::Judgement::Good,0.0,3);normal.commit(n3,JudgementEngine::Judgement::Miss,0.25,4);
   // acc = (2 + 0.65)/4 = 0.6625, maxCombo = 3 -> 0.6625*900000 + 3*100000/4 = 596250 + 75000
   require(close(normal.accuracy(),66.25,1e-9),"accuracy 66.25%");
   require(normal.score()==671250,"normal score 671250");}
  // The same tallies in challenge mode drop the combo term: 0.6625*1000000 = 662500.
  // Fresh Note objects are required because commit() refuses an already-judged note.
  {JudgementEngine challenge(4,true);Note c0,c1,c2,c3;c0.type=c1.type=c2.type=c3.type=NOTE_TAP;
   challenge.commit(c0,JudgementEngine::Judgement::Perfect,0.0,1);
   challenge.commit(c1,JudgementEngine::Judgement::Perfect,0.0,2);
   challenge.commit(c2,JudgementEngine::Judgement::Good,0.0,3);
   challenge.commit(c3,JudgementEngine::Judgement::Miss,0.25,4);
   require(close(challenge.accuracy(),66.25,1e-9),"challenge accuracy 66.25%");
   require(challenge.score()==662500,"challenge score 662500");}
  // Detail bins: normal range 180ms, width = 360/18 = 20ms; index = round((ms+180)/20).
  {JudgementEngine detail(2,false);Note n;n.type=NOTE_TAP;detail.commit(n,JudgementEngine::Judgement::Perfect,-0.010,1);
   // displayMs = +10 -> (10+180)/20 = 9.5 -> round-half-up 10.
   require(detail.detailBins()[10]==1,"detail bin index 10");
   Note m;m.type=NOTE_TAP;detail.commit(m,JudgementEngine::Judgement::Miss,0.25,2);
   require(detail.detailBins()[10]==1,"miss records no detail bin");}
  // Autoplay suppresses offset statistics but still counts the judgement.
  {JudgementEngine auto_engine(2,false);auto_engine.setAutoplay(true);Note n;n.type=NOTE_TAP;
   auto_engine.commit(n,JudgementEngine::Judgement::Perfect,-0.010,1);
   require(auto_engine.detailBins()[10]==0,"autoplay records no detail bin");
   require(auto_engine.counts()[0]==1&&auto_engine.combo()==1,"autoplay still counts perfect");}
  require(close(JudgementEngine::judgementDetailRangeMs(false),180)&&close(JudgementEngine::judgementDetailRangeMs(true),90),"detail ranges");
  require(JudgementEngine::judgementDetailBinWidthMs(180)==20&&JudgementEngine::judgementDetailBinWidthMs(90)==10,"detail bin widths");
  // Spatial judge window: full BAD inside 0.9, linear taper to 0 at 1.9.
  require(close(JudgementEngine::spatialJudgeWindow(0.080,0.220,0.5F),0.220),"spatial full window");
  require(close(JudgementEngine::spatialJudgeWindow(0.080,0.220,1.4F),0.220-0.5*0.080*0.5),"spatial taper midpoint");
  require(close(JudgementEngine::spatialJudgeWindow(0.080,0.220,1.9F),0.0),"spatial cutoff");
  require(close(JudgementEngine::flickJudgeSpeed(380),0.06),"flick speed at the default density");
  require(close(JudgementEngine::flickJudgeSpeed(760),0.12),"flick speed scales with dpi");

  // --- NoteGeometry: three distinct speed bases and the incline/integral helpers ---
  {Note n;n.speed=2.0;n.useOfficialSpeed=true;
   // Render and Judge both fall back to 1*scroll when useOfficialSpeed is set; Control only
   // collapses for holds.
   require(close(renderSpeed(n,1.0),1.0),"render speed official");
   require(close(controlSpeed(n,1.0),2.0),"control speed non-hold keeps note speed");
   require(close(judgeSpeed(n,1.0),2.0),"judge speed ignores official flag");
   n.isHold=true;
   require(close(controlSpeed(n,1.0),1.0),"control speed collapses for official hold");
   require(close(renderSpeed(n,1.0),1.0),"render speed unchanged by isHold");}
  // applyYControlScale: NaN control is a no-op.
  require(close(applyYControlScale(100.0F,2.0F),200.0F),"y control scale");
  require(close(applyYControlScale(100.0F,std::numeric_limits<float>::quiet_NaN()),100.0F),"y control NaN passthrough");
  // rpeControlHeightFromBasePx: h = yOffset*RPE_HEIGHT + base*aspect*RPE_HEIGHT/(stageH*speed).
  // base=100, yOffset=0.1, speed=1, aspect=16/9, stageH=900:
  // 90 + 100*(16/9)*900/(900*1) = 90 + 177.777... = 267.777...
  require(close(rpeControlHeightFromBasePx(100.0F,0.1F,1.0,16.0F/9.0F,900.0F),90.0+100.0*(16.0/9.0),1e-3),"control height");
  // Degenerate speed falls back to the yOffset term alone.
  require(close(rpeControlHeightFromBasePx(100.0F,0.1F,0.0,16.0F/9.0F,900.0F),90.0),"control height zero speed");
  // calcInclineValue: 1 - sin * (base*aspect + transY)*RPE_HEIGHT/(stageH*360).
  // base=0 -> param = transY*900/(900*360) = transY/360.
  require(close(calcInclineValue(std::sin(0.5),0.0F,36.0F,16.0F/9.0F,900.0F),1.0-std::sin(0.5)*0.1,1e-5),"incline value");
  require(close(calcInclineValue(0.0F,100.0F,50.0F,16.0F/9.0F,900.0F),1.0),"incline zero sin is identity");
  // combineInclineSinr: both NaN -> NaN; base only -> asin round-trip; skew adds degrees.
  require(std::isnan(combineInclineSinr(std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::quiet_NaN())),"combine NaN");
  require(close(combineInclineSinr(0.5F,std::numeric_limits<float>::quiet_NaN()),0.5,1e-5),"combine base only");
  require(close(combineInclineSinr(std::numeric_limits<float>::quiet_NaN(),30.0F),std::sin(30.0*3.14159265358979323846/180.0),1e-5),"combine skew only");
  // yOffsetToTransYPx ignores speed entirely.
  require(close(yOffsetToTransYPx(0.25F,1.0,900.0F),225.0F)&&close(yOffsetToTransYPx(0.25F,7.0,900.0F),225.0F),"yOffset to pixels");
  require(close(sanitizeJudgeArea(0.0F),1.0F)&&close(sanitizeJudgeArea(-2.0F),1.0F)&&close(sanitizeJudgeArea(2.5F),2.5F),"judge area sanitize");

  // Hold-head bursts use the event-time state. Both chart formats share this geometry.
  for (const int format : {0, 3}) {
    (void)format;
    JudgeLine effectLine;
    effectLine.bpm = 120.0;
    effectLine.noteYControls.push_back(JudgeLine::NoteControlPoint{0.0F, 0.5F, 1});
    effectLine.noteYControls.push_back(JudgeLine::NoteControlPoint{900.0F, 0.5F, 1});
    Note effectNote;
    effectNote.isHold = true;
    effectNote.isAbove = true;
    effectNote.sect = 1.0;
    effectNote.floorPosition = 64.0;
    effectNote.speed = 2.0;
    effectNote.positionX = 0.2;
    effectNote.yOffset = 0.1F;
    const auto poseAt = [&](double timeSec) {
      JudgeLine::State state;
      state.xNorm = 0.5F;
      state.yNorm = 0.5F;
      state.floorPosition = timeSec * 64.0;
      return resolveHoldHeadEffectPose(effectNote, effectLine, state, timeSec, 1.0,
          0.0F, 0.0F, 1600.0F, 900.0F);
    };
    const auto early = poseAt(0.9);
    const auto exact = poseAt(1.0);
    const auto late = poseAt(1.05);
    require(early.valid && exact.valid && late.valid, "hold effect poses resolve at every event time");
    require(close(early.x,818.0)&&close(exact.x,818.0)&&close(late.x,818.0),
        "hold effect keeps the original lane offset");
    require(close(early.y,306.0,1e-3),"early hold effect keeps Y control and unscaled yOffset");
    require(close(exact.y,360.0)&&close(late.y,360.0),"exact and late hold effects stay on the line");
    effectNote.useOfficialSpeed = true;
    const auto flagged = poseAt(0.9);
    require(close(flagged.y,333.0,1e-3),"official-speed hold effect uses the base rate only for distance");
    require(close(poseAt(1.05).y,360.0),"official-speed late effect remains pinned");
  }
  {
    JudgeLine effectLine;
    Note effectNote;
    JudgeLine::State state;
    require(!resolveHoldHeadEffectPose(effectNote,effectLine,state,0.0,1.0,
        0.0F,0.0F,1600.0F,0.0F).valid,"hold effect rejects a degenerate stage");
  }

  // --- replay model: recording, playback and hold body feedback ---------------
  {
    const GameplaySession::Viewport replayViewport{1600,900,16.0F/9.0F,1,380};
    // A manual tap run records one judgement entry, timed at the actual hit rather than at
    // the frame that observed it.
    auto tapChart=singleNoteChart(NOTE_TAP);
    GameplaySession recorder;
    recorder.setViewport(replayViewport);
    recorder.setReplayRecording(true);
    recorder.setChart(&tapChart);
    recorder.touchDown(1,800,450);
    recorder.update(0.95,1.0F/60.0F);
    require(recorder.recordedReplay().size()==1,"a tap run records one judgement entry");
    if(!recorder.recordedReplay().empty()){
      const auto& entry=recorder.recordedReplay().front();
      require(entry.type==ReplayJudgement::Type::Tap,"the tap entry carries the tap type");
      require(entry.noteIndex==0,"the tap entry is keyed by note index");
      require(entry.judgement==0,"the tap entry records the judgement");
      require(close(entry.timeSec,0.95),"the tap entry is timed at the hit, not the frame");
    }
    const auto recordedTapResult=recorder.judgement().result();
    const auto tapEntries=recorder.recordedReplay();
    recorder.touchUp(1);
    recorder.setReplayRecording(false);
    require(recorder.recordedReplay().empty(),"turning recording off drops the collected entries");

    // Playback re-applies the recorded judgement without any touch input.
    tapChart.resetRuntime();
    GameplaySession player;
    player.setViewport(replayViewport);
    player.setReplayPlayback(tapEntries);
    player.setChart(&tapChart);
    require(player.replayPlayback(),"replay playback is active for a non-empty list");
    for(double t=0.95;t<=1.2;t+=1.0/60.0)player.update(t,1.0F/60.0F);
    const auto playedTapResult=player.judgement().result();
    require(playedTapResult.perfect==1,"replay playback commits the recorded tap judgement");
    require(playedTapResult.score==1000000,"replay playback reproduces the recorded score");
    require(tapChart.allNotesSorted[0]->judgeResult==0,"the replayed tap is judged perfect");
    require(close(tapChart.allNotesSorted[0]->judgeTimeSec,0.95),
        "the replayed judgement keeps the recorded effect time");

    // A hold records a press entry when the head activates and a release entry when it
    // settles; the head is not a plain judgement entry.
    auto holdChart=singleNoteChart(NOTE_HOLD,1.0);
    GameplaySession holdRecorder;
    holdRecorder.setViewport(replayViewport);
    holdRecorder.setReplayRecording(true);
    holdRecorder.setChart(&holdChart);
    holdRecorder.touchDown(1,800,450);
    holdRecorder.update(0.95,1.0F/60.0F);
    require(holdRecorder.recordedReplay().size()==1,"a hold head records a press entry");
    // Body bursts: interval is half a beat, 0.25 s at 120 bpm, counted after the note start.
    int burstCount=0;
    double firstBurstTime=-1.0;
    double t=0.95;
    while(t<1.30){
      t+=1.0/60.0;
      holdRecorder.update(t,1.0F/60.0F);
      for(const auto& burst:holdRecorder.takeHoldBodyBursts()){
        ++burstCount;
        if(firstBurstTime<0.0)firstBurstTime=burst.timeSec;
        require(burst.noteIndex==0,"a hold body burst addresses the hold note");
        require(burst.perfect,"a perfect hold body burst is marked perfect");
      }
    }
    require(burstCount==1,"exactly one body burst lands inside the first interval");
    require(firstBurstTime>1.0&&firstBurstTime<1.31,
        "the first body burst lands one interval after the hold start");
    while(t<2.0){
      t+=1.0/60.0;
      holdRecorder.update(t,1.0F/60.0F);
    }
    holdRecorder.takeHoldBodyBursts();
    require(holdChart.allNotesSorted[0]->judgeResult==0,"the manual hold settles perfect");
    require(holdRecorder.recordedReplay().size()==2,"a hold records a press and a release");
    if(holdRecorder.recordedReplay().size()==2){
      require(holdRecorder.recordedReplay()[0].type==ReplayJudgement::Type::HoldPress,
          "the first hold entry is the press");
      require(holdRecorder.recordedReplay()[1].type==ReplayJudgement::Type::HoldRelease,
          "the second hold entry is the release");
      require(close(holdRecorder.recordedReplay()[0].timeSec,0.95),
          "the press entry is timed at the head hit");
      require(holdRecorder.recordedReplay()[1].timeSec>1.7,
          "the release entry is timed at the settlement frame");
    }
    const auto recordedHoldResult=holdRecorder.judgement().result();
    const auto holdEntries=holdRecorder.recordedReplay();
    holdRecorder.setReplayRecording(false);
    holdRecorder.touchUp(1);

    // Playback of the hold reproduces the judgement and still shows body feedback.
    holdChart.resetRuntime();
    GameplaySession holdPlayer;
    holdPlayer.setViewport(replayViewport);
    holdPlayer.setReplayPlayback(holdEntries);
    holdPlayer.setChart(&holdChart);
    int replayBursts=0;
    for(double time=0.95;time<=2.0;time+=1.0/60.0){
      holdPlayer.update(time,1.0F/60.0F);
      replayBursts+=static_cast<int>(holdPlayer.takeHoldBodyBursts().size());
    }
    const auto playedHoldResult=holdPlayer.judgement().result();
    require(playedHoldResult.perfect==recordedHoldResult.perfect
            &&playedHoldResult.score==recordedHoldResult.score,
        "hold replay playback reproduces the recorded judgement");
    require(holdChart.allNotesSorted[0]->judgeResult==0,"the replayed hold is judged perfect");
    require(replayBursts>0,"a replayed hold still produces body feedback");
  }

  // --- autoplay hold feedback: head at the note time, body on the half-beat grid ------
  {
    // The head burst must be stamped at the note's own time, and the first body burst must land
    // one half-beat interval after the head rather than on the same frame: the two are separate
    // sources, and collapsing them is what makes a hold look like it fires its effect late.
    Chart headChart = singleNoteChart(NOTE_HOLD, 1.0);
    GameplaySession headSession;
    headSession.setViewport(viewport);
    headSession.setAutoplay(true);
    headSession.setChart(&headChart);
    const double noteTime = headChart.allNotesSorted[0]->sect;
    std::vector<double> headTimes;
    std::vector<double> bodyTimes;
    for (double time = noteTime - 0.1; time <= noteTime + 1.0; time += 1.0 / 60.0) {
      headSession.update(time, 1.0F / 60.0F);
      for (const auto& burst : headSession.takeHoldHeadBursts()) headTimes.push_back(burst.timeSec);
      for (const auto& burst : headSession.takeHoldBodyBursts()) bodyTimes.push_back(burst.timeSec);
    }
    require(headTimes.size() == 1, "an autoplay hold emits exactly one head burst");
    require(close(headTimes[0], noteTime), "the head burst is stamped at the note time");
    require(!bodyTimes.empty(), "an autoplay hold emits body bursts");
    // 120 bpm: half a beat is 0.25 s. The first body burst has to be after the head, by at most
    // one interval, and never on the head frame itself.
    require(bodyTimes[0] > noteTime + 1.0e-4, "the first body burst is not stamped at the head");
    require(bodyTimes[0] - noteTime <= 0.25 + 2.0 / 60.0,
        "the first body burst lands within one half-beat interval");
  }

  // --- autoplay reaches the audio timeline on each note's own beat --------------------
  {
    Chart chart;
    chart.formatVersion = 3;
    auto line = std::make_unique<JudgeLine>();
    line->bpm = 120;
    SpeedEvent speed;
    speed.endTime = 1e9;
    speed.value = speed.endValue = 1;
    line->speedEvents.push_back(speed);
    for (const int type : {NOTE_TAP, NOTE_HOLD, NOTE_DRAG, NOTE_FLICK}) {
      Note note;
      note.type = type;
      note.time = 64;
      note.holdTime = type == NOTE_HOLD ? 1.0 / (PGR_BEAT / 120.0) : 0.0;
      note.positionX = 0;
      line->notesAbove.push_back(note);
    }
    chart.judgeLineList.push_back(std::move(line));
    chart.prepareRuntime();
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    session.setAutoplay(true);
    std::vector<std::pair<int, double>> reserved;
    session.setLiveSoundSink({}, [&](const Note& note, std::uint64_t) {
      reserved.emplace_back(note.sortedIndex, note.sect);
      return true;
    });
    const double noteTime = chart.allNotesSorted[0]->sect;
    session.update(noteTime - 0.05, 1.0F / 120.0F, 3);
    require(reserved.size() == chart.allNotesSorted.size(),
        "autoplay hands every note to the audio timeline before its own frame");
    require(session.takeDetailedSoundEvents().empty(),
        "a reserved note does not also queue a live sound");
    session.update(noteTime, 1.0F / 120.0F, 3);
    require(session.takeDetailedSoundEvents().empty(),
        "a reserved note sounds once, on its own frame");
    for (const auto& [index, beat] : reserved) {
      require(index >= 0 && close(beat, chart.allNotesSorted[static_cast<std::size_t>(index)]->sect),
          "each reservation carries its note's own beat");
    }
    for (const auto* note : chart.allNotesSorted) {
      if (note->type == NOTE_HOLD) {
        require(note->holdActive && note->holdDiffSec == 0.0,
            "an autoplay hold head is taken at its own time with a zero delta");
        continue;
      }
      require(note->judgeResult == 0 && note->judgeDiffSec == 0.0
              && close(note->judgeTimeSec, note->sect),
          "an autoplay note is hit at its own time with a zero delta");
    }
  }

  {
    for (const int type : {NOTE_TAP, NOTE_DRAG, NOTE_FLICK, NOTE_HOLD}) {
      Chart chart = singleNoteChart(type, 1.0);
      GameplaySession session;
      session.setViewport(viewport);
      session.setAutoplay(true);
      session.setChart(&chart);
      session.update(chart.allNotesSorted[0]->sect, 1.0F / 60.0F);
      const auto sounds = session.takeSoundEvents();
      const int expected = type == NOTE_HOLD ? NOTE_TAP : type;
      require(sounds.size() == 1 && sounds.front() == expected,
          "autoplay emits exactly one matching sound for every note type");

      Chart replayChart = singleNoteChart(type, 1.0);
      const double noteTime = replayChart.allNotesSorted[0]->sect;
      ReplayJudgement entry;
      entry.type = type == NOTE_HOLD ? ReplayJudgement::Type::HoldPress : ReplayJudgement::Type::Tap;
      entry.noteIndex = 0;
      entry.judgement = 0;
      entry.timeSec = noteTime;
      GameplaySession replay;
      replay.setViewport(viewport);
      replay.setReplayPlayback({entry});
      replay.setChart(&replayChart);
      replay.update(noteTime, 1.0F / 60.0F);
      const auto replaySounds = replay.takeSoundEvents();
      require(replaySounds.size() == 1 && replaySounds.front() == expected,
          "replay emits exactly one matching sound for every note type");
    }
  }

  // --- runtime preparation: incremental floor cursor and parallel per-line pass -----
  {
    // A large chart takes the parallel per-line path; every derived value must still equal a
    // direct binary-search floor lookup, so the speed-up cannot change the timing maths.
    Chart runtimeChart;
    runtimeChart.formatVersion = 3;
    runtimeChart.bpmTimeline = std::make_shared<BpmTimeline>(
        std::vector<double>{0.0}, std::vector<double>{120.0}, std::vector<double>{0.0});
    constexpr int kLineCount = 4;
    constexpr int kNotesPerLine = 260;
    for (int lineIndex = 0; lineIndex < kLineCount; ++lineIndex) {
      auto line = std::make_unique<JudgeLine>();
      line->bpm = 120.0;
      SpeedEvent first;
      first.startTime = 0.0;
      first.endTime = 4.0;
      first.value = 1.0;
      first.endValue = 1.0;
      line->speedEvents.push_back(first);
      SpeedEvent second;
      second.startTime = 4.0;
      second.endTime = 1000.0;
      second.value = 2.5;
      second.endValue = 2.5;
      line->speedEvents.push_back(second);
      // A layered line exercises the per-layer cursor; the plain speed list stays empty so
      // the layered sum is the only contribution.
      if (lineIndex == 0) {
        std::vector<SpeedEvent> layer;
        SpeedEvent layerEvent;
        layerEvent.startTime = 0.0;
        layerEvent.endTime = 1000.0;
        layerEvent.value = 0.5;
        layerEvent.endValue = 0.5;
        layer.push_back(layerEvent);
        line->speedEventLayers.push_back(layer);
      }
      for (int noteIndex = 0; noteIndex < kNotesPerLine; ++noteIndex) {
        Note note;
        note.type = noteIndex % 9 == 0 ? NOTE_HOLD : NOTE_TAP;
        note.time = static_cast<double>(noteIndex) * 0.05;
        note.holdTime = note.type == NOTE_HOLD ? 0.3 : 0.0;
        note.positionX = 0.25;
        note.speed = 1.0;
        note.isAbove = true;
        line->notesAbove.push_back(note);
      }
      runtimeChart.judgeLineList.push_back(std::move(line));
    }
    runtimeChart.prepareRuntime();
    require(runtimeChart.allNotesSorted.size() == kLineCount * kNotesPerLine,
        "every note reaches the sorted list");
    for (const auto& lineOwner : runtimeChart.judgeLineList) {
      const auto& line = *lineOwner;
      for (const auto& note : line.notes) {
        const double expectedFloor = EventUtils::getFloorPosition(note.time,
            line.speedEvents, line.speedEventLayers);
        require(std::abs(note.floorPosition - expectedFloor) <= 1e-9,
            "the incremental floor cursor matches the binary-search lookup");
        const double expectedSect = line.beat2sec(note.time);
        require(std::abs(note.sect - expectedSect) <= 1e-12, "the note beat matches");
        if (note.isHold) {
          // Official charts derive the hold end from the speed multiplier; the plain format
          // walks the speed events, which is the path the cursor touches here.
          const double expectedEndFloor = runtimeChart.formatVersion > 0
              ? note.floorPosition + note.holdTime * note.speed * PGR_HEIGHT
              : EventUtils::getFloorPosition(note.time + note.holdTime, line.speedEvents,
                    line.speedEventLayers);
          require(std::abs(note.holdEndFloorPosition - expectedEndFloor) <= 1e-9,
              "the hold end floor matches the binary-search lookup");
        }
      }
    }
    // Running the preparation again must produce exactly the same values: the parallel
    // per-line pass merges results in chart order rather than completion order.
    std::vector<double> firstFloors;
    std::vector<double> firstSects;
    for (const auto* note : runtimeChart.allNotesSorted) firstFloors.push_back(note->floorPosition);
    for (const auto* note : runtimeChart.allNotesSorted) firstSects.push_back(note->sect);
    runtimeChart.prepareRuntime();
    require(runtimeChart.allNotesSorted.size() == firstFloors.size(),
        "repeated preparation keeps the note count");
    bool stable = true;
    for (std::size_t index = 0; index < firstFloors.size(); ++index) {
      if (runtimeChart.allNotesSorted[index]->floorPosition != firstFloors[index]
          || runtimeChart.allNotesSorted[index]->sect != firstSects[index]) {
        stable = false;
        break;
      }
    }
    require(stable, "repeated preparation produces identical note values");
  }

  // --- block window query matches a full scan ---------------------------------
  {
    Chart blockChart;
    const auto addZone = [&blockChart](float appear, float disappear) {
      OfficialBlock zone;
      zone.appearTime = appear;
      zone.disappearTime = disappear;
      blockChart.blockAreaList.push_back(zone);
    };
    addZone(0.0F, 1.0F);
    addZone(0.5F, 2.5F);
    addZone(1.2F, 1.8F);
    addZone(2.4F, 3.0F);
    addZone(5.0F, 6.0F);
    for (double time = 0.0; time <= 6.5; time += 0.05) {
      // The query compares the chart time as float against the float zone window, exactly
      // like the renderer does, so the full scan below uses the same precision.
      const float chartTime = static_cast<float>(time);
      bool expected = false;
      for (const auto& zone : blockChart.blockAreaList) {
        if (chartTime >= zone.appearTime && chartTime < zone.disappearTime) {
          expected = true;
          break;
        }
      }
      require(blockChart.hasLiveBlock(time) == expected,
          "the block window query matches a full scan");
    }
    // A seek backwards must rebuild the window instead of reporting stale state.
    require(blockChart.hasLiveBlock(2.5), "a zone is live in the middle of the chart");
    require(blockChart.hasLiveBlock(0.1), "a backwards seek re-evaluates the window");
    require(!blockChart.hasLiveBlock(4.0), "a gap between zones reports no live block");
    require(!Chart{}.hasLiveBlock(1.0), "a chart without zones never reports a live block");
  }

  // --- gameplay block window index follows the full-scan state ----------------
  {
    const auto makeWindow = [](float appear, float enable, float disable, float disappear) {
      OfficialBlock zone;
      zone.bottomLeftX = 0.05F;
      zone.bottomLeftY = 0.05F;
      zone.topRightX = 0.15F;
      zone.topRightY = 0.15F;
      zone.appearTime = appear;
      zone.enableTime = enable;
      zone.disableTime = disable;
      zone.disappearTime = disappear;
      return zone;
    };
    Chart blockChart;
    // Authored order intentionally differs from appear-time order.
    blockChart.blockAreaList = {
        makeWindow(1.0F, 3.0F, 4.0F, 5.0F),
        makeWindow(0.0F, 0.0F, 0.2F, 0.25F),
        makeWindow(2.0F, 2.0F, 3.0F, 4.0F)};
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&blockChart);
    session.touchDown(7, viewport.width * 0.5F, viewport.height * 0.5F);
    const float frameDelta = 1.0F / 60.0F;

    session.update(1.5, frameDelta);
    require(session.blocks()[0].visible && !session.blocks()[0].active,
        "a live disabled block updates when its window opens");
    require(!session.blocks()[1].visible && !session.blocks()[2].visible,
        "expired and future blocks remain reset outside the active window");
    const float fadeBeforeSeek = session.blocks()[0].showProgress();
    session.update(1.4, frameDelta);
    require(session.blocks()[0].showProgress() > fadeBeforeSeek,
        "a backward seek inside the same block window preserves its fade state");

    session.update(0.5, frameDelta);
    require(!session.blocks()[0].visible && !session.blocks()[0].showStarted,
        "a backward seek before appearance resets the block runtime");
    session.update(2.5, frameDelta);
    require(session.blocks()[2].visible && session.blocks()[2].active,
        "a forward jump activates only blocks whose windows contain the new time");
    session.update(5.0, frameDelta);
    require(!session.blocks()[0].visible && !session.blocks()[2].visible,
        "leaving a block window resets its runtime state");
    session.update(2.5, frameDelta);
    require(session.blocks()[2].visible && session.blocks()[2].active,
        "seeking back into a released window reactivates the block");
  }

  // --- indexed block updates and collision match the full-scan path -------------
  {
    Chart chart;
    for (int index = 0; index < 32; ++index) {
      OfficialBlock zone;
      zone.appearTime = static_cast<float>((index * 7) % 16) * 0.25F;
      zone.enableTime = zone.appearTime + 0.25F;
      zone.disableTime = zone.appearTime + 1.0F;
      zone.disappearTime = zone.appearTime + 1.5F;
      zone.bottomLeftX = 0.15F + static_cast<float>(index % 3) * 0.1F;
      zone.bottomLeftY = 0.2F;
      zone.topRightX = 0.85F;
      zone.topRightY = 0.8F;
      zone.isSubtract = index % 3 != 0;
      zone.rotateEvents.push_back({0.5F, 0.5F, 0.0F, 0, static_cast<float>(index * 11)});
      chart.blockAreaList.push_back(zone);
    }
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    auto fullScan = chart.blockAreaList;
    for (auto& zone : fullScan) zone.resetRuntime();
    const float delta = 1.0F / 60.0F;
    const auto compareAt = [&](double time) {
      session.cancelTouches();
      for (int point = 0; point < 9; ++point) {
        session.touchDown(point, viewport.width * (0.2F + (point % 3) * 0.3F),
            viewport.height * (0.25F + (point / 3) * 0.25F));
      }
      session.update(time, delta);
      for (std::size_t index = 0; index < fullScan.size(); ++index) {
        auto& expected = fullScan[index];
        if (time < static_cast<double>(expected.appearTime)
            || time >= static_cast<double>(expected.disappearTime)) {
          expected.resetRuntime();
        } else {
          expected.update(static_cast<float>(time), 0.0F, 0.0F, viewport.width, viewport.height, delta);
        }
        const auto& actual = session.blocks()[index];
        require(actual.visible == expected.visible && actual.active == expected.active
                && actual.showStarted == expected.showStarted
                && close(actual.showProgress(), expected.showProgress()),
            "indexed block state and fade match the full scan across time jumps");
        if (expected.visible) {
          std::array<float, 8> actualCorners{}, expectedCorners{};
          actual.corners(actualCorners);
          expected.corners(expectedCorners);
          require(actualCorners == expectedCorners,
              "indexed visible block geometry matches the full scan exactly");
        }
      }
      for (const auto& touch : session.liveTouches()) {
        require(session.touchBlocked(touch.id) == OfficialBlock::tryGetBlockingBlock(fullScan,
                    touch.x, touch.y, viewport.height),
            "indexed touch collision retains full-scan normal/subtract parity");
      }
    };
    for (int step = 0; step <= 384; ++step) compareAt(step / 64.0);
    for (const double time : {2.75, 2.75, 1.0, 0.0, 5.0, 1.25, 1.25, 6.0}) compareAt(time);
    compareAt(std::nextafter(0.25, 0.0));
    compareAt(0.25);
    compareAt(std::nextafter(1.5, 0.0));
    compareAt(1.5);
    session.cancelTouches();
    session.update(20.0, delta);
    compareAt(1.75);
    session.setChart(&chart);
    for (auto& zone : fullScan) zone.resetRuntime();
    compareAt(2.0);
    compareAt(std::numeric_limits<double>::quiet_NaN());
    compareAt(2.0);
    compareAt(std::numeric_limits<double>::infinity());
    compareAt(2.0);
  }

  // --- live touch copy preserves pointer-id order and caller capacity ------------
  {
    GameplaySession session;
    session.setViewport(viewport);
    session.touchDown(9, 900.0F, 90.0F);
    session.touchDown(2, 200.0F, 20.0F);
    session.touchDown(5, 500.0F, 50.0F);
    std::array<GameplaySession::BlockedTouch, 2> firstTouches{};
    const auto copied = session.copyLiveTouches(firstTouches);
    require(copied == 2 && firstTouches[0].id == 2 && firstTouches[1].id == 5,
        "caller storage receives the first live touches in pointer-id order");
    const auto allTouches = session.liveTouches();
    require(allTouches.size() == 3 && allTouches[0].id == 2 && allTouches[1].id == 5
            && allTouches[2].id == 9,
        "the vector accessor keeps the same pointer-id order without sorting");
  }

  // --- blocked touch output remains ordered by pointer id ----------------------
  {
    Chart chart;
    OfficialBlock zone;
    zone.appearTime = 0.0F;
    zone.enableTime = 0.0F;
    zone.disableTime = 10.0F;
    zone.disappearTime = 10.0F;
    chart.blockAreaList.push_back(zone);
    GameplaySession session;
    session.setViewport(viewport);
    session.setChart(&chart);
    session.touchDown(9, viewport.width * 0.7F, viewport.height * 0.6F);
    session.touchDown(2, viewport.width * 0.5F, viewport.height * 0.4F);
    session.update(1.0, 1.0F / 60.0F);
    require(session.blockedTouches().size() == 2 && session.blockedTouches()[0].id == 2
            && session.blockedTouches()[1].id == 9,
        "blocked touch output follows the map's pointer-id order without sorting");
    std::vector<std::array<float, 2>> positions;
    session.fillBlockedTouchPositions(positions);
    require(positions.size() == 2 && close(positions[0][0], viewport.width * 0.5F)
            && close(positions[1][0], viewport.width * 0.7F),
        "blocked render positions keep the same pointer-id order");
  }

  // --- red zone touch gating --------------------------------------------------
  // A zone swallows the finger that lands in it: that finger produces no judge candidate for
  // the rest of the press, so the note under it stays open even though the press is inside its
  // window and spatial reach. The probe note sits at 1.0 s and the judge line runs through the
  // stage centre, so a press at (800, 450) is a clean hit on it.
  {
    const auto makeZone = [](float left, float bottom, float right, float top, bool subtract,
                              float appear = 0.0F, float disappear = 100000.0F) {
      OfficialBlock zone;
      zone.bottomLeftX = left;
      zone.bottomLeftY = bottom;
      zone.topRightX = right;
      zone.topRightY = top;
      zone.appearTime = appear;
      zone.enableTime = appear;
      zone.disableTime = disappear;
      zone.disappearTime = disappear;
      zone.isSubtract = subtract;
      return zone;
    };
    // A zone covering the stage centre with a 45 px inset: (800, 450) is swallowed, (800, 330)
    // is outside the inset band but still within the note's spatial reach.
    const auto centralZone = [&makeZone](float appear = 0.0F) {
      return makeZone(0.30F, 0.40F, 0.70F, 0.60F, false, appear);
    };
    const auto zonedChart = [&singleNoteChart](std::vector<OfficialBlock> zones) {
      Chart chart = singleNoteChart(NOTE_TAP);
      chart.blockAreaList = std::move(zones);
      return chart;
    };

    // Touch insets are five percent of the stage height, even for very thin zones.
    {
      auto zone = centralZone();
      zone.update(1.0F, 0.0F, 0.0F, 1600.0F, 900.0F, 0.0F);
      require(zone.containsInset(800.0F, 406.0F, 900.0F),
          "the inset retains points inside its 45 pixel border");
      require(!zone.containsInset(800.0F, 404.0F, 900.0F),
          "the scene's five-percent border excludes points outside the touch area");
      zone.bottomLeftY = 0.48F;
      zone.topRightY = 0.52F;
      zone.update(1.0F, 0.0F, 0.0F, 1600.0F, 900.0F, 0.0F);
      require(zone.containsInset(800.0F, zone.centerY, 900.0F),
          "a collapsed touch half-height retains the exact centre");
      require(!zone.containsInset(800.0F, zone.centerY + 0.1F, 900.0F),
          "a thin normal zone has no artificial minimum touch band");
      zone.isSubtract = true;
      require(zone.containsInset(800.0F, zone.centerY + 62.0F, 900.0F),
          "a thin subtract zone expands by the full screen-height inset");
      require(!zone.containsInset(800.0F, zone.centerY + 64.0F, 900.0F),
          "the expanded subtract border remains bounded by its pixel inset");
      zone.rotateEvents.push_back({0.5F, 0.5F, 0.0F, 0, 90.0F});
      zone.isSubtract = false;
      zone.update(1.0F, 0.0F, 0.0F, 1600.0F, 900.0F, 0.0F);
      require(!zone.containsInset(zone.centerX + 0.1F, zone.centerY, 900.0F),
          "a rotated collapsed touch axis follows the zone rotation");
      zone.halfW = zone.halfH = 0.000075F;
      require(zone.containsOriginal(zone.centerX, zone.centerY),
          "the minimum geometry check uses the full transform scale");
      zone.halfW = 0.00004F;
      require(!zone.containsOriginal(zone.centerX, zone.centerY),
          "a full transform scale below the official threshold is ignored");
    }

    // A press inside the zone judges nothing and is reported as a swallowed point.
    {
      auto chart = zonedChart({centralZone()});
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      require(session.blockedTouches().empty(), "a fresh run reports no swallowed finger");
      session.touchDown(1, 800.0F, 450.0F);
      session.update(0.95, 1.0F / 60.0F);
      require(chart.allNotesSorted[0]->judgeResult < 0, "a finger inside a zone judges nothing");
      require(session.touchBlocked(1), "a finger inside a zone is latched as swallowed");
      require(session.blockedTouches().size() == 1, "the swallowed finger is reported");
      if (session.blockedTouches().size() == 1) {
        require(session.blockedTouches()[0].id == 1, "the swallowed finger keeps its id");
        require(close(session.blockedTouches()[0].x, 800.0) &&
                close(session.blockedTouches()[0].y, 450.0),
            "the swallowed finger reports its view position");
      }
      const auto positions = session.blockedTouchPositions();
      std::vector<std::array<float, 2>> reusedPositions;
      reusedPositions.reserve(1);
      session.fillBlockedTouchPositions(reusedPositions);
      const auto retainedPositionCapacity = reusedPositions.capacity();
      require(positions.size() == 1 && close(positions[0][0], 800.0) &&
              close(positions[0][1], 450.0) && reusedPositions == positions,
          "the reusable position output matches the swallowed fingers");
      require(close(session.blockedTouchPulseSec(), 0.95),
          "the pulse is stamped on the frame the finger is held");

      // Dragging out of the zone does not restore judging: the latch lasts the whole press,
      // and the reported position keeps following the finger so the pulse does not freeze.
      session.touchMove(1, 800.0F, 330.0F);
      session.update(0.95, 1.0F / 60.0F);
      require(chart.allNotesSorted[0]->judgeResult < 0,
          "dragging out of a zone still judges nothing");
      require(session.touchBlocked(1), "the latch survives dragging out of the zone");
      require(session.blockedTouches().size() == 1 &&
              close(session.blockedTouches()[0].y, 330.0),
          "the swallowed position follows the latched finger");
      session.fillBlockedTouchPositions(reusedPositions);
      require(reusedPositions.capacity() == retainedPositionCapacity && reusedPositions.size() == 1
              && close(reusedPositions[0][1], 330.0),
          "filling the same position buffer retains its capacity");
      require(close(session.blockedTouchPulseSec(), 0.95),
          "the pulse is re-stamped while the finger is held");

      // Lifting the finger releases the latch; the next press outside the zone is judged.
      session.touchUp(1);
      require(session.blockedTouches().empty(), "lifting the finger releases the latch");
      require(session.blockedTouchPulseSec() < 0.0, "the pulse clears with the last finger");
      session.touchDown(2, 800.0F, 330.0F);
      session.update(0.96, 1.0F / 60.0F);
      require(!session.touchBlocked(2), "a press outside the zone is not swallowed");
      require(chart.allNotesSorted[0]->judgeResult == 0,
          "a press outside the zone judges the note");
    }

    // A finger already down when the zone becomes active must still be swallowed: the latch
    // applies to every held finger, not only to the frame a press starts on.
    {
      auto chart = zonedChart({centralZone(0.9F)});
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      session.touchDown(1, 800.0F, 450.0F);
      session.update(0.5, 1.0F / 60.0F);
      require(chart.allNotesSorted[0]->judgeResult < 0, "the note is out of the window at 0.5 s");
      session.update(0.95, 1.0F / 60.0F);
      require(session.touchBlocked(1),
          "a finger held before the zone activates is still swallowed");
      require(chart.allNotesSorted[0]->judgeResult < 0,
          "a finger held before the zone activates judges nothing");
    }

    // A zone that is not active yet does not swallow anything.
    {
      auto chart = zonedChart({makeZone(0.30F, 0.40F, 0.70F, 0.60F, false, 2.0F, 3.0F)});
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      session.touchDown(1, 800.0F, 450.0F);
      session.update(0.95, 1.0F / 60.0F);
      require(!session.touchBlocked(1), "a zone outside its window swallows nothing");
      require(chart.allNotesSorted[0]->judgeResult == 0,
          "a press over a zone that is not active judges the note");
    }

    // Subtract zones punch a hole: one subtract cancels the enclosing zone, a second subtract
    // restores the parity and the point is swallowed again.
    {
      auto holed = zonedChart({centralZone(),
          makeZone(0.30F, 0.40F, 0.70F, 0.60F, true)});
      GameplaySession holeSession;
      holeSession.setViewport(viewport);
      holeSession.setChart(&holed);
      holeSession.touchDown(1, 800.0F, 450.0F);
      holeSession.update(0.95, 1.0F / 60.0F);
      require(!holeSession.touchBlocked(1), "one subtract zone cancels the normal zone");
      require(holeSession.blockedTouches().empty(), "a hole reports no swallowed finger");
      require(holed.allNotesSorted[0]->judgeResult == 0, "a touch inside a hole judges the note");
    }
    {
      auto doubled = zonedChart({centralZone(),
          makeZone(0.30F, 0.40F, 0.70F, 0.60F, true),
          makeZone(0.30F, 0.40F, 0.70F, 0.60F, true)});
      GameplaySession doubledSession;
      doubledSession.setViewport(viewport);
      doubledSession.setChart(&doubled);
      doubledSession.touchDown(1, 800.0F, 450.0F);
      doubledSession.update(0.95, 1.0F / 60.0F);
      require(doubledSession.touchBlocked(1), "two subtract zones restore the swallow");
      require(doubled.allNotesSorted[0]->judgeResult < 0,
          "a touch under an even subtract count judges nothing");
    }

    // --- the swallowed-finger edge reaches its listeners on every path --------
    // The audio duck and the level-mod latch act on the transition, not on the finger list.
    // A caller comparing the list itself misses the falling edge in the one case that matters:
    // a chart with no zone at all, where the list is empty every frame. The session therefore
    // publishes the edge, and it has to publish a level on the first frame so an observer that
    // attaches mid-run is not left believing a stale value.
    {
      auto chart = singleNoteChart(NOTE_TAP);
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      std::vector<bool> edges;
      session.setBlockTouchObserver([&edges](bool touching) { edges.push_back(touching); });
      session.update(0.5, 1.0F / 60.0F);
      require(edges.size() == 1 && edges[0] == false,
          "an observer attached before the first frame hears the resting level once");
      session.update(0.6, 1.0F / 60.0F);
      require(edges.size() == 1, "a steady level publishes no further edge");

      // A zone that swallows a finger produces a rising edge, and lifting produces the
      // falling one even though the zone list stays populated.
      auto zoned = zonedChart({centralZone()});
      GameplaySession zonedSession;
      zonedSession.setViewport(viewport);
      zonedSession.setChart(&zoned);
      std::vector<bool> zonedEdges;
      zonedSession.setBlockTouchObserver(
          [&zonedEdges](bool touching) { zonedEdges.push_back(touching); });
      zonedSession.update(0.5, 1.0F / 60.0F);
      zonedSession.touchDown(1, 800.0F, 450.0F);
      zonedSession.update(0.95, 1.0F / 60.0F);
      require(zonedEdges.size() == 2 && zonedEdges[0] == false && zonedEdges[1] == true,
          "a finger entering a zone raises the edge once");
      zonedSession.touchUp(1);
      zonedSession.update(0.96, 1.0F / 60.0F);
      require(zonedEdges.size() == 3 && zonedEdges[2] == false,
          "lifting the finger lowers the edge");
    }

    // --- autoplay never feeds a press into the judgement ----------------------
    // An autoplay run plays itself; a real finger must not be able to claim a note, and it
    // must not be latched inside a zone either. The same rule holds for replay playback,
    // which applies recorded judgements instead of reading input at all.
    {
      auto chart = singleNoteChart(NOTE_TAP);
      GameplaySession session;
      session.setViewport(viewport);
      session.setChart(&chart);
      session.setAutoplay(true);
      session.update(0.90, 1.0F / 60.0F);
      // The note is already claimed by the autoplay cursor at its own time; a press arriving
      // before that must not change anything about how it is judged.
      session.touchDown(1, 800.0F, 450.0F);
      session.update(0.95, 1.0F / 60.0F);
      require(chart.allNotesSorted[0]->judgeResult < 0,
          "a press does not judge a note an autoplay run has not reached yet");
      session.update(1.0, 1.0F / 60.0F);
      require(chart.allNotesSorted[0]->judgeResult == 0,
          "the autoplay cursor judges the note at its own time");
      require(session.blockedTouches().empty(),
          "an autoplay run reports no swallowed finger");
    }
  }

  std::cout<<"All ReChigros core tests passed\n";return 0;
}
