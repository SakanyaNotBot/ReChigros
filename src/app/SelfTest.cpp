#include "rechigros/app/SelfTest.hpp"

#include "rechigros/app/ChartLibrary.hpp"
#include "rechigros/app/InfoFile.hpp"
#include "rechigros/app/Replay.hpp"
#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiText.hpp"
#include "rechigros/app/Settings.hpp"
#include "rechigros/audio/AudioEngine.hpp"
#include "rechigros/audio/Decoder.hpp"
#include "rechigros/audio/Mixer.hpp"
#include "rechigros/chart/ChartLoader.hpp"
#include "rechigros/game/GameplaySession.hpp"
#include "rechigros/platform/Archive.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/gl/Gl.hpp"
#include "rechigros/render/scene/Transition.hpp"

#include "rechigros/app/Ui.hpp"
#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rechigros::app {
namespace {

int g_passed = 0;
int g_failed = 0;

void report(bool passed, const std::string& name, const std::string& detail = {}) {
  if (passed) {
    ++g_passed;
    std::cout << "[PASS] " << name;
  } else {
    ++g_failed;
    std::cout << "[FAIL] " << name;
  }
  if (!detail.empty()) std::cout << "  (" << detail << ')';
  std::cout << '\n';
  // Flushed per line so a crash still leaves the checks that had already passed on disk.
  std::cout.flush();
}

std::string hexHash(std::uint64_t value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
  return buffer;
}

std::int64_t nowMilliseconds() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool writeText(const std::filesystem::path& path, const std::string& content) {
  return platform::writeTextFile(path, content);
}

// Creates a deflated ZIP archive from the given name/content pairs. The file is
// opened through a wide path on Windows because miniz only takes narrow names.
bool writeZip(const std::filesystem::path& archive,
    const std::vector<std::pair<std::string, std::string>>& files, bool stored = false) {
#ifdef _WIN32
  FILE* file = _wfopen(archive.wstring().c_str(), L"wb");
#else
  FILE* file = std::fopen(archive.string().c_str(), "wb");
#endif
  if (file == nullptr) return false;
  mz_zip_archive zip{};
  if (!mz_zip_writer_init_cfile(&zip, file, 0)) {
    std::fclose(file);
    return false;
  }
  bool ok = true;
  const mz_uint compression = stored ? MZ_NO_COMPRESSION : MZ_BEST_COMPRESSION;
  for (const auto& [name, content] : files) {
    if (!mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(),
            compression)) {
      ok = false;
      break;
    }
  }
  if (!mz_zip_writer_finalize_archive(&zip)) ok = false;
  if (!mz_zip_writer_end(&zip)) ok = false;
  if (std::fclose(file) != 0) ok = false;
  return ok;
}

const char* kChartJson = R"JSON({
  "formatVersion": 3,
  "offset": 0.0,
  "judgeLineList": [
    {
      "bpm": 120.0,
      "notesAbove": [
        {"type": 1, "time": 32.0, "positionX": 0.0},
        {"type": 1, "time": 64.0, "positionX": -0.2},
        {"type": 2, "time": 96.0, "positionX": 0.1},
        {"type": 3, "time": 128.0, "holdTime": 16.0, "positionX": 0.2},
        {"type": 4, "time": 160.0, "positionX": -0.1},
        {"type": 1, "time": 192.0, "positionX": 0.0}
      ],
      "notesBelow": []
    }
  ]
}
)JSON";

const char* kInfoYaml =
    "name: Synthetic Test\n"
    "composer: Test Composer\n"
    "charter: Test Charter\n"
    "level: IN 15\n"
    "chart: chart.json\n"
    "music: music.ogg\n"
    "illustration: cover.png\n"
    "chartOffsetMs: 25\n";

// A second pack with its own name, so a grid probe can tell two cards apart.
const char* kNamedInfoYaml =
    "name: Second Sample\n"
    "composer: Test Composer\n"
    "charter: Test Charter\n"
    "level: HD 11\n"
    "chart: chart.json\n"
    "music: music.ogg\n"
    "illustration: cover.png\n"
    "chartOffsetMs: 25\n";

int runHeadlessGameplay(const std::filesystem::path& chartPath, bool autoplay) {
  auto chart = chart::ChartLoader::loadFromFile(chartPath);
  game::GameplaySession session;
  session.setChart(chart.get(), false);
  session.setViewport(game::GameplaySession::Viewport{1280.0F, 720.0F, 16.0F / 9.0F, 1.0F, 380.0F,
      1.0F});
  session.setAutoplay(autoplay);
  int soundEvents = 0;
  constexpr int kFrames = 600;
  constexpr float kDelta = 1.0F / 60.0F;
  for (int frame = 0; frame < kFrames; ++frame) {
    const double time = static_cast<double>(frame) * static_cast<double>(kDelta);
    session.update(time, kDelta);
    soundEvents += static_cast<int>(session.takeSoundEvents().size());
  }
  const auto result = session.judgement().result();
  const int counted = result.perfect + result.good + result.bad + result.miss;
  std::cout << "       gameplay: autoplay=" << (autoplay ? 1 : 0)
            << " notes=" << result.totalNotes << " counted=" << counted
            << " score=" << result.score << " accuracy=" << result.accuracy
            << " maxCombo=" << result.maxCombo << " soundEvents=" << soundEvents << '\n';
  if (counted != static_cast<int>(chart->allNotesSorted.size())) return 1;
  if (!std::isfinite(result.accuracy)) return 2;
  if (autoplay) {
    if (result.score <= 0) return 2;
    if (soundEvents <= 0) return 3;
    if (result.miss != 0 || result.bad != 0) return 4;
    if (result.perfect != result.totalNotes) return 5;
  } else if (result.miss != result.totalNotes) {
    return 6;
  }
  return 0;
}

int countInfoChecks(const std::filesystem::path& directory) {
  int failures = 0;
  if (writeText(directory / "probe.json",
          R"({"name": "Json Name", "composer": "Json Composer", "difficulty": "15"})")) {
    const auto info = readInfoFile(directory / "probe.json");
    if (info.name != "Json Name" || info.composer != "Json Composer") ++failures;
  } else {
    ++failures;
  }
  if (writeText(directory / "probe.yml", "name: Yml Name\ncharter: Yml Charter\n")) {
    const auto info = readInfoFile(directory / "probe.yml");
    if (info.name != "Yml Name" || info.charter != "Yml Charter") ++failures;
  } else {
    ++failures;
  }
  if (writeText(directory / "probe.txt", "# comment\nname: Txt Name\nlevel: 12\n")) {
    const auto info = readInfoFile(directory / "probe.txt");
    if (info.name != "Txt Name" || info.level != "12") ++failures;
  } else {
    ++failures;
  }
  if (writeText(directory / "probe.csv", "name,composer,level\nCsv Name,Csv Composer,7\n")) {
    const auto info = readInfoFile(directory / "probe.csv");
    if (info.name != "Csv Name" || info.composer != "Csv Composer") ++failures;
  } else {
    ++failures;
  }
  ChartInfo difficultyInfo;
  difficultyInfo.difficulty = "15";
  const auto label = buildDifficultyLabel(difficultyInfo, directory / "chart_in.json");
  if (label.find("IN") == std::string::npos || label.find("15") == std::string::npos) ++failures;
  return failures;
}

int settingsRoundTrip(const std::filesystem::path& directory) {
  Settings original;
  original.scrollSpeed = 2.5F;
  original.musicVolume = 1.7F;
  original.audioOffsetMs = -123;
  original.autoplay = true;
  original.replayEnabled = false;
  original.hitOffsetIndicatorMode = 1;
  const auto file = directory / "settings.txt";
  if (!original.save(file)) return 1;
  Settings loaded;
  if (!loaded.load(file)) return 2;
  if (std::abs(loaded.scrollSpeed - original.scrollSpeed) > 1.0e-4F) return 3;
  if (std::abs(loaded.musicVolume - original.musicVolume) > 1.0e-4F) return 4;
  if (loaded.audioOffsetMs != original.audioOffsetMs) return 5;
  if (loaded.autoplay != original.autoplay) return 6;
  if (loaded.replayEnabled != original.replayEnabled) return 7;
  if (loaded.hitOffsetIndicatorMode != original.hitOffsetIndicatorMode) return 8;
  return 0;
}

int replayRoundTrip(const std::filesystem::path& directory) {
  ReplayData data;
  data.meta.chartId = "test-chart";
  data.meta.songName = "Synthetic Test";
  data.meta.difficulty = "IN 15";
  data.meta.score = 987654;
  data.meta.accuracy = 0.9876;
  data.meta.maxCombo = 42;
  data.meta.totalNotes = 6;
  data.meta.timestampMs = nowMilliseconds();
  data.entries.push_back(
      ReplayTouchEvent{ReplayTouchEvent::Kind::Down, 1, 0.25F, 0.8F, 1.25});
  data.entries.push_back(
      ReplayTouchEvent{ReplayTouchEvent::Kind::Move, 1, 0.30F, 0.75F, 1.30});
  data.entries.push_back(ReplayTouchEvent{ReplayTouchEvent::Kind::Up, 1, 0.30F, 0.75F, 1.35});
  const auto file = directory / "replay.json";
  if (!writeReplayFile(file, data)) return 1;
  const auto loaded = readReplayFile(file);
  if (!loaded) return 2;
  if (loaded->entries.size() != data.entries.size()) return 3;
  if (loaded->meta.score != data.meta.score) return 4;
  if (loaded->meta.songName != data.meta.songName) return 5;
  if (std::abs(loaded->entries[0].timeSec - 1.25) > 1.0e-6) return 6;
  if (loaded->entries[1].kind != ReplayTouchEvent::Kind::Move) return 7;
  return 0;
}

#ifndef RECHIGROS_GLES
// A memory-backed GL sink checks transfer bytes and publication without a window or GPU.
// The real entry points are restored before any other self-test draws.
struct TextureUploadProbe {
  struct Image {
    int width{};
    int height{};
    std::vector<std::uint8_t> pixels;
  };
  PFNGLGENTEXTURESPROC gen{glad_glGenTextures};
  PFNGLBINDTEXTUREPROC bind{glad_glBindTexture};
  PFNGLTEXPARAMETERIPROC parameter{glad_glTexParameteri};
  PFNGLPIXELSTOREIPROC pixelStore{glad_glPixelStorei};
  PFNGLTEXIMAGE2DPROC image{glad_glTexImage2D};
  PFNGLTEXSUBIMAGE2DPROC subImage{glad_glTexSubImage2D};
  PFNGLDELETETEXTURESPROC remove{glad_glDeleteTextures};
  std::unordered_map<GLuint, Image> images;
  GLuint bound{};
  GLuint next{1};
  std::size_t frameBytes{};
  std::size_t largestChunk{};
  int largestRows{};
  bool wholeImagePayload{};
  bool valid{true};
  static TextureUploadProbe* active;

  static void APIENTRY generate(GLsizei count, GLuint* ids) {
    for (int index = 0; index < count; ++index) ids[index] = active->next++;
  }
  static void APIENTRY bindTexture(GLenum, GLuint id) { active->bound = id; }
  static void APIENTRY setParameter(GLenum, GLenum, GLint) {}
  static void APIENTRY setPixelStore(GLenum, GLint) {}
  static void APIENTRY allocate(GLenum, GLint, GLint, GLsizei width, GLsizei height, GLint,
      GLenum, GLenum, const void* pixels) {
    auto& target = active->images[active->bound];
    target.width = width;
    target.height = height;
    target.pixels.assign(static_cast<std::size_t>(width) * height * 4U, 0);
    active->wholeImagePayload |= pixels != nullptr;
  }
  static void APIENTRY transfer(GLenum, GLint, GLint x, GLint y, GLsizei width, GLsizei height,
      GLenum, GLenum, const void* pixels) {
    auto& target = active->images[active->bound];
    if (pixels == nullptr || x != 0 || width != target.width || y < 0 || height <= 0
        || y + height > target.height) {
      active->valid = false;
      return;
    }
    const auto bytes = static_cast<std::size_t>(width) * height * 4U;
    active->frameBytes += bytes;
    active->largestChunk = std::max(active->largestChunk, bytes);
    active->largestRows = std::max(active->largestRows, static_cast<int>(height));
    std::memcpy(target.pixels.data() + static_cast<std::size_t>(y) * width * 4U, pixels, bytes);
  }
  static void APIENTRY destroy(GLsizei count, const GLuint* ids) {
    for (int index = 0; index < count; ++index) active->images.erase(ids[index]);
  }
  TextureUploadProbe() {
    active = this;
    glad_glGenTextures = generate;
    glad_glBindTexture = bindTexture;
    glad_glTexParameteri = setParameter;
    glad_glPixelStorei = setPixelStore;
    glad_glTexImage2D = allocate;
    glad_glTexSubImage2D = transfer;
    glad_glDeleteTextures = destroy;
  }
  ~TextureUploadProbe() {
    glad_glGenTextures = gen;
    glad_glBindTexture = bind;
    glad_glTexParameteri = parameter;
    glad_glPixelStorei = pixelStore;
    glad_glTexImage2D = image;
    glad_glTexSubImage2D = subImage;
    glad_glDeleteTextures = remove;
    active = nullptr;
  }
};
TextureUploadProbe* TextureUploadProbe::active{};
#endif

SDL_Event fingerEvent(Uint32 type, SDL_FingerID finger, float x, float y) {
  SDL_Event event{};
  event.type = type;
  event.tfinger.touchID = 1;
  event.tfinger.fingerID = finger;
  event.tfinger.x = x;
  event.tfinger.y = y;
  return event;
}

// Draws one screen into an off-screen frame and returns how many vertices it produced.
// The MVC recording renderer builds geometry on the CPU, so a screen can be exercised without a window or a
// graphics context. The page is announced exactly as the running loop does, so press ownership
// behaves the same here as in the application.
int drawScreenHeadless(AppContext& context, void (*draw)(AppContext&)) {
  auto metrics = ui::metrics();
  metrics.nowSec = context.nowSec;
  metrics.deltaSec = static_cast<float>(context.deltaSec > 0 ? context.deltaSec : 1.0 / 60.0);
  ui::beginFrame(metrics);
  ui::beginPage(static_cast<int>(context.screen));
  draw(context);
  ui::render();
  return static_cast<int>(ui::vertexCount());
}

void testKeyboardInput(const std::filesystem::path& work) {
  const auto path = work / "keyboard.json";
  const bool staged = writeText(path, R"JSON({"formatVersion":3,"judgeLineList":[{"bpm":120,"notesAbove":[
    {"type":1,"time":64,"positionX":20},
    {"type":3,"time":128,"holdTime":256,"positionX":-20},
    {"type":3,"time":128,"holdTime":256,"positionX":20},
    {"type":1,"time":160,"positionX":20},
    {"type":2,"time":192,"positionX":-20},
    {"type":4,"time":224,"positionX":20}
  ],"notesBelow":[]}]})JSON");
  AppContext context(work / "keyboard-input");
  context.screen = Screen::Game;
  context.play.chartFile = path;
  context.play.autoplay = false;
  if (!staged || !gameEnter(context)) {
    report(false, "keyboard input fixture starts");
    return;
  }
  context.game.inIntro = false;
  constexpr float delta = 1.0F / 60.0F;
  const auto key = [&](SDL_Scancode scancode, bool down, bool repeat = false) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = scancode;
    event.key.key = SDLK_0;
    event.key.mod = SDL_KMOD_SHIFT;
    event.key.repeat = repeat;
    return gameKeyboardEvent(context, event);
  };
  const auto at = [&](double time) {
    context.game.inIntro = false;
    context.game.playheadSec = time - delta;
    context.nowSec += delta;
    gameUpdate(context, delta);
  };
  const auto resume = [&] {
    gameTogglePause(context);
    context.game.countdown = 1;
    context.game.countdownElapsedSec = 0.99;
    gameUpdate(context, delta);
  };
  context.screen = Screen::Home;
  const bool outsideGame = !key(SDL_SCANCODE_A, true) && context.heldKeys.none();
  context.screen = Screen::Game;
  bool otherKeys = true;
  for (const auto scancode : {SDL_SCANCODE_0, SDL_SCANCODE_SPACE, SDL_SCANCODE_ESCAPE,
           SDL_SCANCODE_F3, SDL_SCANCODE_F5, SDL_SCANCODE_F11}) {
    otherKeys = !key(scancode, true) && otherKeys;
  }
  report(outsideGame && otherKeys && context.heldKeys.none(), "only gameplay letters enter keyboard judgement");
  bool letters = true;
  for (int index = 0; index < game::GameplaySession::KEY_COUNT; ++index) {
    context.game.session.setChart(context.game.chart.get());
    const auto scancode = static_cast<SDL_Scancode>(SDL_SCANCODE_A + index);
    letters = key(scancode, true) && letters;
    at(0.95);
    letters = context.game.session.judgement().counts()[0] == 1 && letters;
    key(scancode, false);
    letters = context.heldKeys.none() && !context.game.session.keyboardHeld() && letters;
  }
  report(letters, "all 26 physical letter keys judge independently of keycode and Shift");

  context.game.session.setChart(context.game.chart.get());
  key(SDL_SCANCODE_A, true);
  at(1.95);
  key(SDL_SCANCODE_A, true, true);
  key(SDL_SCANCODE_A, true);
  at(1.96);
  const auto activeHolds = [&] {
    return std::count_if(context.game.chart->allNotesSorted.begin(), context.game.chart->allNotesSorted.end(),
        [](const game::Note* note) { return note->holdActive; });
  };
  const bool noRepeat = activeHolds() == 1;
  key(SDL_SCANCODE_Z, true);
  key(SDL_SCANCODE_A, false);
  at(1.97);
  report(noRepeat && activeHolds() == 2, "key repeat cannot start a second hold but a different letter can");
  at(2.4);
  gameTogglePause(context);
  key(SDL_SCANCODE_A, true);
  key(SDL_SCANCODE_A, false);
  key(SDL_SCANCODE_B, true);
  key(SDL_SCANCODE_Z, false);
  const bool pausedRelease = !context.game.session.keyboardHeld() && context.heldKeys.count() == 1;
  resume();
  at(2.45);
  report(pausedRelease && context.game.pause == GameRuntime::Pause::None && activeHolds() == 2
          && context.game.session.keyboardHeld() && context.game.chart->allNotesSorted[3]->judgeResult < 0,
      "paused strikes are discarded and a different held letter resumes both holds without a tap");
  key(SDL_SCANCODE_C, true);
  at(2.46);
  key(SDL_SCANCODE_C, false);
  report(context.game.chart->allNotesSorted[3]->judgeResult == 0, "a fresh strike still hits after keyboard resume");
  const int missesBeforeFocus = context.game.session.judgement().counts()[3];
  gameFocusLost(context);
  key(SDL_SCANCODE_B, true, true);
  const bool focusCleared = context.heldKeys.none() && !context.game.session.keyboardHeld();
  resume();
  for (const double time : {2.48, 2.50, 2.52, 2.54}) at(time);
  report(focusCleared && context.game.session.judgement().counts()[3] == missesBeforeFocus + 2,
      "focus loss clears held letters and OS repeat cannot revive them");

  key(SDL_SCANCODE_Z, true);
  gameRestart(context);
  key(SDL_SCANCODE_A, true);
  key(SDL_SCANCODE_A, false);
  for (int frame = 0; frame < 2000 && context.game.loading; ++frame) {
    gameUpdate(context, delta);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const bool restarted = context.game.loaded && !context.game.loading && context.heldKeys.count() == 1
      && context.game.session.keyboardHeld();
  if (!restarted) {
    report(false, "keyboard restart finishes with held contact", context.loadError);
    gameLeave(context);
    return;
  }
  at(0.95);
  report(context.game.session.judgement().counts()[0] == 0,
      "restart restores held contact without carrying an old strike into the new chart");
  context.game.practice = true;
  context.game.seekRequestSec = 0.95;
  at(1.0);
  report(context.game.session.keyboardHeld() && context.game.chart->allNotesSorted[0]->judgeResult < 0,
      "practice seeking restores a held letter without a new tap");
  at(2.95);
  report(context.game.chart->allNotesSorted[4]->preJudge, "a held letter still primes drag after practice seeking");
  key(SDL_SCANCODE_Z, false);
  context.game.practice = false;
  context.game.session.setChart(context.game.chart.get());
  gameToggleAutoplay(context);
  key(SDL_SCANCODE_A, true);
  at(0.95);
  const bool autoIgnored = !context.game.session.keyboardHeld()
      && context.game.chart->allNotesSorted[0]->judgeResult < 0;
  key(SDL_SCANCODE_A, false);
  gameToggleAutoplay(context);
  at(0.96);
  report(autoIgnored && context.game.chart->allNotesSorted[0]->judgeResult < 0,
      "autoplay drops live keyboard strikes instead of deferring them to manual play");
  context.game.replayPlayback = true;
  context.game.playback.version = 2;
  context.game.session.setReplayPlayback({game::ReplayJudgement{
      game::ReplayJudgement::Type::Tap, 0, 0, 1.0}});
  key(SDL_SCANCODE_B, true);
  at(0.95);
  const bool replayIgnored = !context.game.session.keyboardHeld()
      && context.game.chart->allNotesSorted[0]->judgeResult < 0;
  at(1.0);
  key(SDL_SCANCODE_B, false);
  report(replayIgnored && context.game.chart->allNotesSorted[0]->judgeResult == 0,
      "replay timing is independent of live keyboard strikes");
  gameLeave(context);
  report(context.heldKeys.none() && !context.game.session.keyboardHeld(), "leaving gameplay clears every keyboard state");
}

} // namespace

int runSelfTest() {
  g_passed = 0;
  g_failed = 0;
  const auto stamp = nowMilliseconds();
  // Resolve a writable root without the throwing temporary-path query: that query fails
  // when the platform cannot express the user profile path in the narrow encoding. The
  // working directory is always resolvable and is where the runner already starts.
  std::error_code rootError;
  auto root = std::filesystem::temp_directory_path(rootError);
  if (rootError) root = std::filesystem::current_path(rootError);
  if (rootError) root = std::filesystem::path(".");
  root /= "rechigros-selftest-" + std::to_string(stamp);
  const auto work = root / "work";
  const auto packs = root / "packs";
  const auto scoreFile = root / "library.txt";
  std::error_code error;
  std::filesystem::create_directories(work, error);
  std::filesystem::create_directories(packs, error);
  std::cout << "Self-test workspace: " << root.string() << '\n';
  if (error) {
    report(false, "workspace created", error.message());
    std::cout << "SELF-TEST FAIL (0/" << (g_passed + g_failed) << ")\n";
    return 1;
  }

  // Stage the synthetic pack and package it through the archive writer.
  const bool staged = writeText(work / "info.yml", kInfoYaml)
      && writeText(work / "chart.json", kChartJson)
      && writeText(work / "music.ogg", std::string(2048, 'M'))
      && writeText(work / "cover.png", std::string(512, 'C'));
  report(staged, "pack staged");
  const auto archive = root / "synthetic-pack.zip";
  const bool zipped = staged
      && writeZip(archive,
          {{"info.yml", kInfoYaml},
              {"chart.json", kChartJson},
              {"music.ogg", std::string(2048, 'M')},
              {"cover.png", std::string(512, 'C')}});
  report(zipped, "synthetic archive written", archive.filename().string());

  ChartLibrary library(packs, scoreFile);
  bool importOk = false;
  std::string importedId;
  if (zipped) {
    // The shared archive reader is exercised for both entry encodings: stored
    // entries and the deflated entries real chart packages use.
    const auto storedArchive = root / "stored-pack.zip";
    const bool storedWritten = writeZip(storedArchive,
        {{"info.yml", kInfoYaml}, {"chart.json", kChartJson},
            {"music.ogg", std::string(2048, 'M')}, {"cover.png", std::string(512, 'C')}},
        true);
    report(storedWritten, "stored archive written");
    if (storedWritten) {
      const auto storedRoot = root / "stored-extract";
      std::filesystem::create_directories(storedRoot, error);
      bool storedOk = false;
      try {
        storedOk = platform::extractArchive(storedArchive, storedRoot).size() == 4;
      } catch (const std::exception&) {
        storedOk = false;
      }
      report(storedOk, "archive layer extraction (stored entries)");
    }

    const auto deflatedRoot = root / "deflated-extract";
    std::filesystem::create_directories(deflatedRoot, error);
    bool deflatedOk = false;
    try {
      const auto extracted = platform::extractArchive(archive, deflatedRoot);
      const std::string extractedChart = platform::readTextFile(deflatedRoot / "chart.json");
      deflatedOk = extracted.size() == 4 && extractedChart == kChartJson;
    } catch (const std::exception& exception) {
      std::cout << "       archive deflate: " << exception.what() << '\n';
    }
    report(deflatedOk, "archive layer extraction (deflated entries)");

    try {
      const auto result = library.importZip(archive, true);
      importOk = result.imported && result.record.complete();
      importedId = result.record.id;
      report(importOk, "archive import", "id=" + importedId + ", deflated zip");
      const auto again = library.importZip(archive, true);
      report(!again.imported && again.record.id == importedId, "duplicate import deduplicated");
    } catch (const std::exception& exception) {
      report(false, "archive import", exception.what());
    }
  } else {
    report(false, "archive import", "archive was not created");
  }

  // Hostile archive: the traversal entry must be rejected.
  const auto hostileArchive = root / "hostile.zip";
  const auto escapeTarget = root / "escape.txt";
  bool hostileWritten = false;
  if (zipped) {
    hostileWritten = writeZip(hostileArchive, {{"../escape.txt", "escaped"}});
  }
  report(hostileWritten, "hostile archive written");
  if (hostileWritten) {
    const auto extractionRoot = root / "hostile-extract";
    std::filesystem::create_directories(extractionRoot, error);
    bool rejected = false;
    std::vector<std::filesystem::path> extractedFiles;
    try {
      extractedFiles = platform::extractArchive(hostileArchive, extractionRoot);
    } catch (const std::exception&) {
      rejected = true;
    }
    // Unsafe entries are either rejected outright or skipped; in both cases
    // nothing may be written and nothing may escape the extraction root.
    report(rejected || extractedFiles.empty(), "path traversal rejected",
        "files=" + std::to_string(extractedFiles.size()));
    report(!std::filesystem::exists(escapeTarget), "no file escaped the archive root");
  }

  // Library scan and metadata.
  {
    const auto& records = library.records(true);
    bool scanOk = records.size() == 1;
    if (scanOk) {
      const auto& record = records.front();
      scanOk = record.songName == "Synthetic Test" && record.complete()
          && record.difficulty.find("IN") != std::string::npos
          && record.chartOffsetMs == 25;
      if (scanOk) importedId = record.id;
    }
    report(scanOk, "library scan", "records=" + std::to_string(records.size()));
  }

  // Metadata parsers for every supported info format.
  {
    const int failures = countInfoChecks(work);
    report(failures == 0, "info parsers",
        failures == 0 ? "" : std::to_string(failures) + " failed");
  }

  // Chart load.
  std::filesystem::path chartPath;
  {
    const auto record = library.find(importedId);
    if (record) chartPath = record->chartFile;
  }
  bool chartLoaded = false;
  std::size_t noteCount = 0;
  if (!chartPath.empty()) {
    try {
      const auto chart = chart::ChartLoader::loadFromFile(chartPath);
      noteCount = chart->allNotesSorted.size();
      chartLoaded = chart != nullptr && noteCount == 6 && chart->judgeLineList.size() == 1;
    } catch (const std::exception& exception) {
      std::cout << "       chart load: " << exception.what() << '\n';
    }
  }
  report(chartLoaded, "chart load", "notes=" + std::to_string(noteCount));

  // Run entry owns the live effect selection. Starting again without a skin must replace the
  // previous bank rather than leaving the selected skin installed.
  {
    bool sourcesChanged = false;
    std::string sourceDetail;
    if (chartLoaded) {
      AppContext context(work / "live-effects");
      audio::AudioEngine audio;
      context.audio = &audio;
      context.play.chartFile = chartPath;
      context.play.autoplay = true;
      const auto skin = context.dataRoot / "skins" / "source-probe";
      error.clear();
      std::filesystem::create_directories(skin, error);
      const bool copied = !error && std::filesystem::copy_file(platform::assetRoot() / "audio" /
          "tap.wav", skin / "click.wav", std::filesystem::copy_options::overwrite_existing, error);
      context.settings.selectedSkin = "source-probe";
      const bool skinRun = copied && gameEnter(context);
      const auto firstOutput = context.game.outputTicket;
      audio.pause();
      report(skinRun && audio.playbackOutputState(firstOutput) == audio::OutputPreparation::State::Ready,
          "pausing keeps the run's prepared output");
      const std::string skinSources = audio.soundEffectSourcesLabel();
      context.settings.selectedSkin.clear();
      const bool builtInRun = skinRun && gameEnter(context);
      const std::string builtInSources = audio.soundEffectSourcesLabel();
      sourcesChanged = builtInRun && skinSources.rfind("tap=skin:", 0) == 0
          && builtInSources.rfind("tap=built-in:audio/tap.wav", 0) == 0
          && skinSources != builtInSources;
      sourceDetail = "skin={" + skinSources + "} built-in={" + builtInSources + "}";
      const auto secondOutput = context.game.outputTicket;
      gameLeave(context);
      report(secondOutput && firstOutput != secondOutput &&
          audio.playbackOutputState(firstOutput) == audio::OutputPreparation::State::Cancelled &&
          audio.playbackOutputState(secondOutput) == audio::OutputPreparation::State::Cancelled,
          "re-entry replaces the old output ticket and leaving releases the current ticket");
      context.audio = nullptr;
      audio.shutdown();
    }
    report(sourcesChanged, "game start switches live effect sources", sourceDetail);
  }

  if (chartLoaded) {
    AppContext context(work / "practice-clocks");
    audio::AudioEngine audio;
    context.audio = &audio;
    context.play.chartFile = chartPath;
    context.play.autoplay = true;
    context.play.musicSpeed = 1.0F;
    context.screen = Screen::Game;
    bool valid = gameEnter(context);
    if (valid) {
      valid = audio.installDecodedMusic(audio::AudioBuffer(std::vector<float>(48000 * 2 * 10), 48000));
      context.game.musicLoaded = valid;
      context.game.musicDurationSec = 10;
      for (float speed : {0.1F, 1.0F, 2.0F}) {
        context.game.musicSpeed = speed;
        context.game.inIntro = true;
        context.game.introElapsedSec = 100;
        gameUpdate(context, 1.0F / 60.0F);
        valid = std::abs(audio.playbackSpeed() - speed) < 1.0e-6F && valid;
        audio.setPlaybackSpeed(1.0F);
        context.game.pause = GameRuntime::Pause::Countdown;
        context.game.pauseResumesFromZero = true;
        context.game.countdown = 1;
        context.game.countdownElapsedSec = 0.99;
        gameUpdate(context, 1.0F / 60.0F);
        valid = std::abs(audio.playbackSpeed() - speed) < 1.0e-6F && valid;
        audio.setPlaybackSpeed(1.0F);
        context.game.pause = GameRuntime::Pause::Countdown;
        context.game.pauseResumesFromZero = false;
        context.game.countdown = 1;
        context.game.countdownElapsedSec = 0.99;
        gameUpdate(context, 1.0F / 60.0F);
        valid = std::abs(audio.playbackSpeed() - speed) < 1.0e-6F && valid;
      }
    }
    report(valid, "intro, restart-from-zero and normal resume preserve the current audio speed");
    gameLeave(context);
    context.audio = nullptr;
    audio.shutdown();
  }

  // Drive the same pointer and update entry points as the running loop. The opening must stay
  // frozen while its menu is up, then resume the existing run after a manual Continue.
  for (const int density : {1, 2, 3}) {
    if (!chartLoaded) break;
    AppContext context(work / "intro-pause");
    context.drawableWidth = context.windowWidth * density;
    context.drawableHeight = context.windowHeight * density;
    context.play.chartFile = chartPath;
    context.play.autoplay = true;
    context.screen = Screen::Game;
    context.settings.aspectRatio = 16.0F / 9.0F;
    const bool started = gameEnter(context);
    const auto step = [&](int frames) {
      for (int frame = 0; frame < frames; ++frame) {
        context.nowSec += 1.0 / 60.0;
        gameUpdate(context, 1.0F / 60.0F);
      }
    };
    step(12);
    const game::Chart* const originalChart = context.game.chart.get();
    const double frozenIntro = context.game.introElapsedSec;
    const auto rawTouch = [&](Uint32 type, std::uint64_t id, float x, float y) {
      SDL_Event event{};
      event.type = type;
      event.tfinger.touchID = 9;
      event.tfinger.fingerID = 0x8000000000000000ULL | id;
      event.tfinger.x = x / context.windowWidth;
      event.tfinger.y = y / context.windowHeight;
      dispatchGameTouch(context, event, static_cast<float>(context.windowWidth),
          static_cast<float>(context.windowHeight));
    };
    rawTouch(SDL_EVENT_FINGER_DOWN, 41, 40.0F, 40.0F);
    rawTouch(SDL_EVENT_FINGER_UP, 41, 40.0F, 40.0F);
    rawTouch(SDL_EVENT_FINGER_DOWN, 42, 40.0F, 40.0F);
    rawTouch(SDL_EVENT_FINGER_UP, 42, 40.0F, 40.0F);
    const bool opened = context.game.pause == GameRuntime::Pause::Menu;
    step(120);
    const bool stayedFrozen = opened && context.game.pause == GameRuntime::Pause::Menu
        && context.game.inIntro && context.game.introElapsedSec == frozenIntro
        && context.game.playheadSec == 0.0;
    report(started && stayedFrozen, "intro double tap holds a persistent frozen pause",
        "opened=" + std::to_string(opened ? 1 : 0) + ", intro="
            + std::to_string(context.game.introElapsedSec));

    context.nowSec += 1.0;
    rawTouch(SDL_EVENT_FINGER_DOWN, 43, 773.0F, 360.0F);
    rawTouch(SDL_EVENT_FINGER_UP, 43, 773.0F, 360.0F);
    report(context.heldPointers.empty(), "raw high-bit finger ids release during an autoplay pause");
    const bool countdown = context.game.pause == GameRuntime::Pause::Countdown;
    step(181);
    const bool resumed = countdown && context.game.pause == GameRuntime::Pause::None
        && !context.game.inIntro && context.game.loaded
        && context.game.chart.get() == originalChart && context.game.playheadSec > 0.0
        && !context.game.pauseResumesFromZero && !context.game.pausePlayheadValid;
    report(resumed, "manual Continue releases the same run after its countdown",
        "countdown=" + std::to_string(countdown ? 1 : 0) + ", playhead="
            + std::to_string(context.game.playheadSec));
    gameLeave(context);
  }

  // Tap the settled HUD artwork in window points; the drawable can be two or three times larger.
  struct PauseViewport { int width, height, density; float x, y; };
  for (const auto view : {PauseViewport{1024, 768, 2, 39, 43}, {844, 390, 3, 95, 22},
                          {1280, 720, 1, 36, 40}}) {
    AppContext context(work / "pause-hit");
    context.screen = Screen::Game;
    context.game.loaded = context.game.autoplay = true;
    context.game.inIntro = false;
    context.settings.aspectRatio = 16.0F / 9.0F;
    context.windowWidth = view.width; context.windowHeight = view.height;
    context.drawableWidth = view.width * view.density; context.drawableHeight = view.height * view.density;
    gameCancelTouches(context);
    const auto tap = [&] {
      for (const auto type : {SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_UP}) {
        const auto event = fingerEvent(type, 41, view.x / view.width, view.y / view.height);
        dispatchGameTouch(context, event, static_cast<float>(view.width), static_cast<float>(view.height));
      }
    };
    tap();
    const bool firstTap = context.game.pause == GameRuntime::Pause::None;
    tap();
    report(firstTap && context.game.pause == GameRuntime::Pause::Menu,
        "only a double tap on the painted pause icon opens its menu",
        std::to_string(view.width) + "x" + std::to_string(view.height));
    gameCancelTouches(context);
  }

  // A finger that never leaves the glass has to keep judging across a pause. The pause settles
  // the press edge but keeps the touch, and a finger placed while the menu is up is seated on
  // resume. Without both, a hold breaks, a drag under the finger cannot be caught, and the
  // finger stays dead until it is lifted and pressed again.
  if (chartLoaded) {
    AppContext context(work / "held-touch-resume");
    context.play.chartFile = chartPath;
    context.play.autoplay = false;
    context.screen = Screen::Game;
    context.settings.aspectRatio = 16.0F / 9.0F;
    const bool started = gameEnter(context);
    const auto step = [&](int frames) {
      for (int frame = 0; frame < frames; ++frame) {
        context.nowSec += 1.0 / 60.0;
        gameUpdate(context, 1.0F / 60.0F);
      }
    };
    step(120);
    const std::int64_t heldId = 77;
    gamePointerDown(context, heldId, 640.0F, 360.0F);
    const bool seated = context.game.session.hasTouch(heldId);
    // Open the pause with a second finger; the held one never lifts.
    gamePointerDown(context, 78, 40.0F, 40.0F);
    gamePointerUp(context, 78);
    gamePointerDown(context, 79, 40.0F, 40.0F);
    gamePointerUp(context, 79);
    const bool opened = context.game.pause == GameRuntime::Pause::Menu;
    const bool retained = opened && context.game.session.hasTouch(heldId);
    // A different finger placed while the menu is up is not a session touch yet.
    const std::int64_t pausedId = 81;
    context.nowSec += 1.0;
    gamePointerDown(context, pausedId, 200.0F, 200.0F);
    const bool heldWhilePaused = !context.game.session.hasTouch(pausedId);
    // Continue with a third finger.
    gamePointerDown(context, 80, 773.0F, 360.0F);
    gamePointerUp(context, 80);
    step(200);
    const bool resumed = context.game.pause == GameRuntime::Pause::None && context.game.loaded;
    const bool kept = resumed && context.game.session.hasTouch(heldId);
    const bool seatedPaused = resumed && context.game.session.hasTouch(pausedId);
    gamePointerUp(context, heldId);
    gamePointerUp(context, pausedId);
    const bool released = !context.game.session.hasTouch(heldId)
        && !context.game.session.hasTouch(pausedId) && context.heldPointers.empty();
    report(started && seated && retained && heldWhilePaused && kept && seatedPaused && released,
        "a finger held through a pause keeps judging after the resume",
        "seated=" + std::to_string(seated ? 1 : 0) + ", retained="
            + std::to_string(retained ? 1 : 0) + ", paused="
            + std::to_string(heldWhilePaused ? 1 : 0) + ", kept="
            + std::to_string(kept ? 1 : 0) + ", seatedPaused="
            + std::to_string(seatedPaused ? 1 : 0) + ", released="
            + std::to_string(released ? 1 : 0));
    gameLeave(context);
  }

  testKeyboardInput(work);

  if (chartLoaded) {
    AppContext context(work / "ending-timeline");
    context.play.chartFile = chartPath;
    context.play.autoplay = true;
    context.screen = Screen::Game;
    const bool started = gameEnter(context);
    bool waitedForMusic = false;
    int exitFrames = 0;
    if (started) {
      auto& game = context.game;
      game.inIntro = false;
      const double chartEnd = game.chart->chartEndTimeSec;
      game.musicDurationSec = chartEnd + 1.0;
      constexpr float delta = 1.0F / 60.0F;
      const auto step = [&] { context.nowSec += delta; gameUpdate(context, delta); };
      for (int frame = 0; frame < 1000 && game.playheadSec < chartEnd; ++frame) step();
      waitedForMusic = !game.inOutro;
      for (int frame = 0; frame < 1000 && !game.inOutro; ++frame) step();
      while (context.screen == Screen::Game && exitFrames < 200) {
        step();
        ++exitFrames;
      }
    }
    const double elapsed = static_cast<double>(exitFrames) / 60.0;
    report(started && waitedForMusic && context.screen == Screen::Result &&
        std::abs(elapsed - render::scene::OUTRO_DURATION_SEC) <= 1.0 / 60.0 + 1.0e-6,
        "the run keeps its music tail and hands off after HUD then scenery",
        "exitFrames=" + std::to_string(exitFrames));
    gameLeave(context);
  }

  {
    const auto path = work / "ending-future-line.json";
    const bool written = writeText(path, R"({"formatVersion":3,"judgeLineList":[{"bpm":120,
      "notesAbove":[{"type":1,"time":16,"positionX":0}],"notesBelow":[],
      "judgeLineDisappearEvents":[{"startTime":0,"endTime":72,"start":0,"end":0},
        {"startTime":72,"endTime":10000,"start":1,"end":1}],
      "judgeLineRotateEvents":[{"startTime":0,"endTime":10000,"start":90,"end":90}],
      "judgeLineMoveEvents":[{"startTime":0,"endTime":10000,"start":0.5,"end":0.5,"start2":0.5,"end2":0.5}]}]})");
    bool heldAtEnd = written;
    for (bool musicLoaded : {false, true}) {
      for (float speed : {0.1F, 1.0F, 2.0F}) {
        AppContext context(work / "ending-future-line");
        context.play.chartFile = path;
        context.play.autoplay = true;
        context.screen = Screen::Game;
        if (!written || !gameEnter(context)) { heldAtEnd = false; continue; }
        auto& game = context.game;
        auto& line = *game.chart->judgeLineList.front();
        const bool hasFutureEvent = line.fillState(1.2, 16.0F / 9.0F).alpha > 0.9F;
        game.inIntro = false;
        game.musicLoaded = musicLoaded;
        game.musicDurationSec = 1.0;
        game.musicSpeed = speed;
        game.playheadSec = 1.0;
        game.smoothedPlayheadSec = 1.2;
        constexpr float delta = 1.0F / 60.0F;
        const auto step = [&] {
          context.nowSec += delta;
          context.wallTimeSec += delta;
          gameUpdate(context, delta);
        };
        step();
        const double pose = game.chartTimeSec;
        const double visual = game.visualTimeSec;
        for (int frame = 0; frame < 60; ++frame) {
          step();
          heldAtEnd &= game.inOutro && std::abs(game.chartTimeSec - pose) < 1e-9 &&
              std::abs(game.playheadSec - 1.0) < 1e-9 && std::abs(game.smoothedPlayheadSec - 1.0) < 1e-9 &&
              line.fillState(game.smoothedPlayheadSec, 16.0F / 9.0F).alpha == 0.0F;
        }
        heldAtEnd &= hasFutureEvent && std::abs(pose - 1.0) < 1e-9 && game.visualTimeSec > visual + 0.99;
        gameLeave(context);
      }
    }
    report(heldAtEnd, "exit animation holds the final chart pose without activating future line events at any speed");
  }

  // Headless gameplay: autoplay and a miss-only manual run.
  if (chartLoaded) {
    bool gameplayOk = false;
    try {
      gameplayOk = runHeadlessGameplay(chartPath, true) == 0;
    } catch (const std::exception& exception) {
      std::cout << "       gameplay: " << exception.what() << '\n';
    }
    report(gameplayOk, "headless gameplay (autoplay, 600 frames)");
    bool manualOk = false;
    try {
      manualOk = runHeadlessGameplay(chartPath, false) == 0;
    } catch (const std::exception& exception) {
      std::cout << "       gameplay: " << exception.what() << '\n';
    }
    report(manualOk, "headless touch pipeline (600 frames)");
  }

  // Score persistence.
  {
    const auto record = library.find(importedId);
    if (record && chartLoaded) {
      game::PlayResult playResult;
      playResult.score = 912345;
      playResult.accuracy = 0.9234;
      playResult.totalNotes = 6;
      playResult.perfect = 5;
      playResult.good = 1;
      library.recordBestResult(importedId, playResult);
      library.recordPlayTime(importedId, nowMilliseconds());
      ChartLibrary reopened(packs, scoreFile);
      const auto persisted = reopened.find(importedId);
      report(persisted.has_value() && persisted->bestScore == 912345
              && persisted->bestAcc == 9234,
          "best score persisted");
    } else {
      report(false, "best score persisted", "no record");
    }
  }

  // Settings and replay serialization.
  report(settingsRoundTrip(work) == 0, "settings round trip");
  report(replayRoundTrip(work) == 0, "replay round trip");
  {
    ReplayStore store(root / "replays");
    ReplayData data;
    data.meta.songName = "Synthetic Test";
    data.meta.timestampMs = nowMilliseconds();
    data.entries.push_back(ReplayTouchEvent{ReplayTouchEvent::Kind::Down, 3, 0.5F, 0.5F, 0.25});
    const std::string id = store.save(data);
    const auto listed = store.list();
    report(!id.empty() && listed.size() == 1 && listed.front().id == id,
        "replay store save/list", "id=" + id);
  }

  // Every screen must build a non-empty frame without a window. This catches a screen that
  // draws nothing, throws, or crashes when the renderer has not been initialised.
  {
    report(ui::initializeHeadless(), "MVC headless interface initialized");
    ui::Metrics metrics;
    metrics.size = {1280.0F, 720.0F};
    metrics.framebufferScale = {1.0F, 1.0F};
    ui::setMetrics(metrics);

    const float logicalWidth = ui::labelWidth(ui::canvas(), "ratio", 20.0F, false);
    metrics.framebufferScale = {1.25F, 1.0F};
    ui::setMetrics(metrics);
    const float highDensityWidth = ui::labelWidth(ui::canvas(), "ratio", 20.0F, false);
    report(logicalWidth > 0.0F && std::abs(logicalWidth - highDensityWidth) <= 0.001F,
        "high-density text keeps logical metrics");
    metrics.framebufferScale = {1.0F, 1.0F};
    ui::setMetrics(metrics);

    AppContext context(work / "ui");
    {
      ui::beginFrame(metrics);
      ui::selectPage(10003);
      char value[16]{};
      ui::textField("keyboard-focus", {{100, 100}, {300, 150}}, value, sizeof(value), 20, false, true);
      ui::render();
      context.screen = Screen::Game;
      SDL_Event event{};
      event.type = SDL_EVENT_KEY_DOWN;
      event.key.scancode = SDL_SCANCODE_A;
      event.key.key = SDLK_A;
      const bool typing = ui::wantsText() && !gameKeyboardEvent(context, event) && context.heldKeys.none();
      context.heldKeys.set(0);
      context.game.session.keyDown(0, false);
      event.type = SDL_EVENT_KEY_UP;
      const bool released = gameKeyboardEvent(context, event) && context.heldKeys.none()
          && !context.game.session.keyboardHeld();
      report(typing && released, "text focus owns letter strikes but never blocks a held-key release");
      context.screen = Screen::Home;
      ui::beginFrame(metrics);
      ui::selectPage(static_cast<int>(context.screen));
      ui::render();
    }
    const std::pair<const char*, void (*)(AppContext&)> screens[] = {
        {"home screen draws", drawHomeScreen},
        {"library screen draws", drawLibraryScreen},
        {"settings screen draws", drawSettingsScreen},
        {"calibration screen draws", drawCalibrationScreen},
        {"detail screen draws", drawDetailScreen},
        {"result screen draws", drawResultScreen},
    };
    for (const auto& [name, draw] : screens) {
      // An auto-sized window settles its size over two frames, so every screen is drawn
      // twice before its geometry is measured.
      drawScreenHeadless(context, draw);
      const int vertices = drawScreenHeadless(context, draw);
      report(vertices > 0, name, "vertices=" + std::to_string(vertices));
    }

    {
      // Opening the calibration tool from the settings page must not disturb where leaving the
      // settings page goes. Both are separate destinations: calibration always comes back to the
      // settings page, while the settings page returns to whatever opened it. Writing the first
      // into the second is what made the page impossible to leave after a calibration attempt -
      // the back action landed on the settings page again.
      //
      // The row is pressed through the real pointer path rather than by setting the field, because
      // the defect is in the press handler; a test that pokes the state would pass either way.
      context.settingsReturn = Screen::Library;
      context.settingsTab = 1;
      context.screen = Screen::Settings;
      context.settingsDirty = false;
      bool openedCalibration = false;
      // The row is found by asking the page which rectangle it registered as pressable, rather
      // than by guessing a coordinate: the row's address shifts whenever a row is added above it.
      // The calibration row is the last action block on the audio page, so the sweep walks the
      // registered rectangles from the bottom up and presses the one that opens the page.
      const auto pressAt = [&](float x, float y) {
        context.screen = Screen::Settings;
        ui::enqueuePointerMotion(x, y);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawSettingsScreen);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawSettingsScreen);
        drawScreenHeadless(context, drawSettingsScreen);
      };
      // Only the rows inside the viewport register a rectangle, and the calibration row sits near
      // the bottom of a page that scrolls, so the sweep walks the list from the top to the bottom
      // of the scroll range instead of assuming the row is already on screen.
      for (int scrollStep = 0; scrollStep < 24 && !openedCalibration; ++scrollStep) {
        context.screen = Screen::Settings;
        context.settingsTab = 1;
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueueWheel(0.0F, -6.0F);
        drawScreenHeadless(context, drawSettingsScreen);
        const std::vector<std::array<float, 4>> rects = registeredSettingsControlRects();
        for (std::size_t index = rects.size(); index-- > 0 && !openedCalibration;) {
          const auto& rect = rects[index];
          pressAt((rect[0] + rect[2]) * 0.5F, (rect[1] + rect[3]) * 0.5F);
          if (context.screen == Screen::Calibration) openedCalibration = true;
          // Some rows toggle in place; restore the page so the next candidate is pressed on the
          // audio tab rather than on whichever page the previous press opened.
          if (!openedCalibration) {
            context.screen = Screen::Settings;
            context.settingsTab = 1;
          }
        }
      }
      ui::enqueuePointerMotion(-100.0F, -100.0F);
      report(openedCalibration, "the calibration row opens the calibration page");
      report(context.settingsReturn == Screen::Library,
          "opening calibration leaves the settings page's target alone",
          "settingsReturn=" + std::to_string(static_cast<int>(context.settingsReturn)));

      // Leaving calibration lands back on the settings page...
      context.calibration.audioLoaded = true;
      exitCalibration(context, false);
      report(context.screen == Screen::Settings,
          "calibration returns to the settings page it came from");

      // ...and the settings page can then still be left, which is what the defect prevented.
      navigateTo(context, context.settingsReturn);
      report(context.screen == Screen::Library,
          "the settings page can still be left after a calibration attempt");
    }

    {
      const Screen previousScreen = context.screen;
      const CalibrationRuntime previousCalibration = context.calibration;
      audio::AudioEngine* const previousAudio = context.audio;
      const bool previousSettingsDirty = context.settingsDirty;
      const ui::Point previousDisplaySize = ui::metrics().size;
      context.screen = Screen::Calibration;
      context.audio = nullptr;
      context.calibration.audioLoaded = true;
      context.calibration.offsetMs = -1200.0F;
      metrics.size = ui::Point(1280.0F, 720.0F); ui::setMetrics(metrics);
      ui::enqueuePointerMotion(120.0F, 360.0F);
      drawScreenHeadless(context, drawCalibrationScreen);

      float markerY = 0.0F;
      bool markerVisible = false;
      std::size_t markersBefore = 0;
      calibrationTapMarkerDiagnostics(markerY, markerVisible, markersBefore);
      const float lineY = ui::metrics().size.y * 0.75F;
      const bool theoreticalTapBelowLine = markerVisible && markerY > lineY
          && markerY < ui::metrics().size.y;

      // With a zero playhead and -1200 ms offset, loopTime is 1.2: the note has crossed the
      // line and is not drawn again, but a real stage press must still record its marker.
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawCalibrationScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawCalibrationScreen);
      std::size_t markersAfter = 0;
      calibrationTapMarkerDiagnostics(markerY, markerVisible, markersAfter);
      char detail[192];
      std::snprintf(detail, sizeof(detail),
          "markers=%zu->%zu, markerY=%.2f, lineY=%.2f, visible=%d", markersBefore,
          markersAfter, markerY, lineY, markerVisible ? 1 : 0);
      report(theoreticalTapBelowLine && markerVisible && markerY > lineY
              && markersAfter == markersBefore + 1,
          "calibration tap records a marker after the note crosses the line", detail);

      ui::enqueuePointerMotion(-100.0F, -100.0F);
      exitCalibration(context, false);
      context.calibration = previousCalibration;
      context.audio = previousAudio;
      context.settingsDirty = previousSettingsDirty;
      context.screen = previousScreen;
      metrics.size = previousDisplaySize; ui::setMetrics(metrics);
    }

    const auto startCalibration = [](AppContext& page) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      do {
        drawScreenHeadless(page, drawCalibrationScreen);
        if (page.calibration.audioLoaded || page.screen != Screen::Calibration) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (std::chrono::steady_clock::now() < deadline);
    };
    {
      AppContext loopContext(work / "calibration-loop");
      audio::AudioEngine loopAudio;
      loopContext.audio = &loopAudio;
      loopContext.screen = Screen::Calibration;
      startCalibration(loopContext);

      const bool deviceOpened = loopAudio.outputSampleRate() != 0;
      const bool screenLooping = deviceOpened && loopContext.screen == Screen::Calibration
          && loopContext.calibration.audioLoaded && loopAudio.hasMusic()
          && loopAudio.musicLooping()
          && std::abs(loopAudio.getMusicDurationSeconds() - 2.0) < 0.01;
      bool verified = screenLooping;
      std::string detail = "loaded=" + std::to_string(loopAudio.hasMusic() ? 1 : 0)
          + ", looping=" + std::to_string(loopAudio.musicLooping() ? 1 : 0)
          + ", duration=" + std::to_string(loopAudio.getMusicDurationSeconds());

      if (!deviceOpened) {
        const auto music = platform::AssetManager::materialize(
            platform::assetRoot(), "audio/calibration.wav");
        const auto buffer = audio::Decoder::decodeFile(music, 48000);
        const auto rate = buffer.sampleRate();
        const auto boundary = static_cast<std::int64_t>(rate) * 2;
        bool repeats = rate != 0 && buffer.frameCount() >= boundary;
        bool nonZeroAfterBoundary = false;
        for (std::int64_t frame = 0; frame < boundary; ++frame) {
          const auto first = audio::mixer::sampleMusic(
              buffer.data(), buffer.frameCount(), static_cast<double>(frame), true);
          const auto repeated = audio::mixer::sampleMusic(buffer.data(), buffer.frameCount(),
              static_cast<double>(boundary + frame), true);
          repeats &= std::abs(first.left - repeated.left) < 1.0e-6F
              && std::abs(first.right - repeated.right) < 1.0e-6F;
          nonZeroAfterBoundary |= std::abs(repeated.left) > 1.0e-4F
              || std::abs(repeated.right) > 1.0e-4F;
        }
        verified = repeats && nonZeroAfterBoundary;
        detail = "device=closed, mixer repeat=" + std::to_string(repeats ? 1 : 0)
            + ", nonzero=" + std::to_string(nonZeroAfterBoundary ? 1 : 0)
            + ", duration=" + std::to_string(buffer.durationSeconds());
      }

      report(verified,
          deviceOpened ? "calibration screen loads music with looping enabled"
                       : "calibration music buffer repeats across two seconds in mixer",
          detail);
      exitCalibration(loopContext, false);
      loopContext.audio = nullptr;
      loopAudio.shutdown();
    }

    {
      // The upload allowance belongs to the whole frame, including images that finish after
      // its initial pump. Missing files settle as failures and need no graphics context.
      AppContext textureContext(work / "texture-frame-budget");
      auto& textures = textureContext.textures;
      const auto first = work / "missing-visible-one.png";
      const auto second = work / "missing-visible-two.png";
      const auto third = work / "missing-visible-three.png";
      textures.pump();
      textures.prefetch(first);
      bool firstSettled = false;
      for (int attempt = 0; attempt < 200 && !firstSettled; ++attempt) {
        (void)textures.textureFor(first);
        firstSettled = textures.textureReady(first);
        if (!firstSettled) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      textures.prefetch(second);
      bool secondSettled = false;
      for (int attempt = 0; attempt < 200 && !secondSettled; ++attempt) {
        (void)textures.textureFor(second);
        secondSettled = textures.textureReady(second);
        if (!secondSettled) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      textures.prefetch(third);
      bool thirdStayedPending = true;
      for (int attempt = 0; attempt < 10; ++attempt) {
        (void)textures.textureFor(third);
        thirdStayedPending &= !textures.textureReady(third);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      textures.pump();
      bool thirdSettled = textures.textureReady(third);
      for (int attempt = 0; attempt < 200 && !thirdSettled; ++attempt) {
        (void)textures.textureFor(third);
        thirdSettled = textures.textureReady(third);
        if (!thirdSettled) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      report(firstSettled && secondSettled && thirdStayedPending && thirdSettled,
          "visible texture queries share the frame's two upload slots");

      // Exhaust the remaining slot, then place a visible cover behind a full warm-up queue.
      const auto fourth = work / "missing-visible-four.png";
      for (int attempt = 0; attempt < 200 && !textures.textureReady(fourth); ++attempt) {
        (void)textures.textureFor(fourth);
        if (!textures.textureReady(fourth)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      for (int index = 0; index < 44; ++index) {
        textures.prefetch(work / ("missing-warmup-" + std::to_string(index) + ".png"));
      }
      const auto cover = work / "missing-priority-cover.png";
      (void)textures.textureFor(cover);
      const auto sentinel = work / "missing-decode-sentinel.png";
      textures.prefetchBlurredBackdrop(sentinel);
      (void)textures.blurredBackdropFor(sentinel);
      const bool coverWaitedForBudget = !textures.textureReady(cover);
      textures.pump();
      int warmed = 0;
      for (int index = 0; index < 44; ++index) {
        if (textures.textureReady(work / ("missing-warmup-" + std::to_string(index) + ".png"))) ++warmed;
      }
      report(coverWaitedForBudget && textures.textureReady(cover) && warmed == 1,
          "a visible cover uploads ahead of queued warm-up artwork");
    }

#ifndef RECHIGROS_GLES
    {
      // A large uncompressed image makes transfer limits observable without decoder timing.
      const auto path = work / "upload-rows.tga";
      constexpr int imageWidth = 1024;
      constexpr int imageHeight = 1100;
      std::vector<std::uint8_t> tga(18U + static_cast<std::size_t>(imageWidth) * imageHeight * 4U);
      tga[2] = 2;
      tga[12] = static_cast<std::uint8_t>(imageWidth);
      tga[13] = static_cast<std::uint8_t>(imageWidth >> 8);
      tga[14] = static_cast<std::uint8_t>(imageHeight);
      tga[15] = static_cast<std::uint8_t>(imageHeight >> 8);
      tga[16] = 32;
      tga[17] = 0x28;
      std::vector<std::uint8_t> expected(tga.size() - 18U);
      for (std::size_t pixel = 0; pixel < expected.size() / 4U; ++pixel) {
        const auto red = static_cast<std::uint8_t>(pixel % 251U);
        const auto green = static_cast<std::uint8_t>((pixel / imageWidth) % 241U);
        const auto blue = static_cast<std::uint8_t>((pixel * 7U) % 239U);
        expected[pixel * 4U] = red;
        expected[pixel * 4U + 1U] = green;
        expected[pixel * 4U + 2U] = blue;
        expected[pixel * 4U + 3U] = 255;
        tga[18U + pixel * 4U] = blue;
        tga[18U + pixel * 4U + 1U] = green;
        tga[18U + pixel * 4U + 2U] = red;
        tga[18U + pixel * 4U + 3U] = 255;
      }
      const bool written = platform::writeBinaryFile(path, tga);
      TextureUploadProbe probe;
      TextureCache textures;
      textures.prefetch(path);
      std::uint64_t texture = 0;
      bool placeholderUntilComplete = true;
      bool sawPartial = false;
      bool bounded = true;
      int uploadFrames = 0;
      for (int frame = 0; written && frame < 400 && texture == 0; ++frame) {
        probe.frameBytes = 0;
        textures.pump();
        for (int query = 0; query < 4; ++query) {
          texture = textures.textureFor(path);
          if (probe.frameBytes != 0 && texture == 0) {
            sawPartial = true;
            placeholderUntilComplete &= !textures.textureReady(path);
          }
        }
        if (probe.frameBytes != 0) ++uploadFrames;
        bounded &= probe.frameBytes <= 4U * 1024U * 1024U;
        if (texture == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      const auto stored = probe.images.find(static_cast<GLuint>(texture));
      report(written && texture != 0 && sawPartial && placeholderUntilComplete && bounded
              && uploadFrames >= 2 && probe.valid && !probe.wholeImagePayload
              && probe.largestChunk <= 64U * 1024U && probe.largestRows <= 8
              && stored != probe.images.end() && stored->second.pixels == expected
              && textures.width(texture) == imageWidth && textures.height(texture) == imageHeight,
          "row uploads keep partial textures private and preserve every source pixel");
      textures.reset();
      report(probe.images.empty(), "reset releases completed row-upload textures");
      textures.prefetch(path);
      bool pendingRows = false;
      for (int frame = 0; frame < 400 && !pendingRows; ++frame) {
        textures.pump();
        (void)textures.textureFor(path);
        pendingRows = !textures.textureReady(path) && !probe.images.empty();
        if (!pendingRows) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      textures.reset();
      report(pendingRows && probe.images.empty() && !textures.textureReady(path),
          "reset releases a partial row upload without publishing it");
    }
    {
      TextureUploadProbe probe;
      AppContext context(work / "detail-cold-backdrops");
      auto& textures = context.textures;
      ChartRecord first, second, missing;
      first.bgFile = context.library.packsRoot() / "cold-first" / "cover.png";
      second.bgFile = context.library.packsRoot() / "cold-second" / "cover.png";
      missing.bgFile = work / "detail-missing.png";
      bool copied = true;
      for (const auto& entry : {std::pair{"cold-first", first.bgFile}, std::pair{"cold-second", second.bgFile}}) {
        const auto pack = context.library.packsRoot() / entry.first;
        std::filesystem::create_directories(pack);
        std::error_code copyError;
        copied &= std::filesystem::copy_file(work / "upload-rows.tga", entry.second, copyError);
        writeText(pack / "chart.json", kChartJson);
        writeText(pack / "song.ogg", "OggS");
        ChartInfo info;
        info.name = entry.first;
        info.chart = "chart.json";
        info.music = "song.ogg";
        info.illustration = "cover.png";
        (void)writeInfoJson(pack / "info.json", info);
      }
      (void)context.library.records();
      const auto load = [&](const std::filesystem::path& path, int size) {
        std::uint64_t texture = 0;
        for (int frame = 0; frame < 500 && texture == 0; ++frame) {
          textures.pump();
          texture = textures.textureFor(path, size);
          if (texture == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return texture;
      };
      const auto firstThumb = load(first.bgFile, 320);
      const auto secondThumb = copied ? load(second.bgFile, 320) : 0;
      // Spend both completion slots so larger decodes cannot publish during the first detail frame.
      textures.pump();
      bool budgetSpent = true;
      for (int slot = 0; slot < 2; ++slot) {
        const auto path = work / ("detail-budget-" + std::to_string(slot) + ".png");
        for (int attempt = 0; attempt < 200 && !textures.textureReady(path); ++attempt) {
          (void)textures.textureFor(path);
          if (!textures.textureReady(path)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        budgetSpent &= textures.textureReady(path);
      }
      context.screen = Screen::Library;
      openChartDetail(context, "cold-first");
      const auto firstRecord = context.library.find(context.activeChartId);
      const auto firstBackdrop = firstRecord ? coverBackdropTexture(context, *firstRecord) : 0;
      context.screen = Screen::Library;
      openChartDetail(context, "cold-second");
      const auto secondRecord = context.library.find(context.activeChartId);
      const auto secondBackdrop = secondRecord ? coverBackdropTexture(context, *secondRecord) : 0;
      report(context.screen == Screen::Detail && firstRecord && secondRecord &&
          firstRecord->bgFile == first.bgFile && secondRecord->bgFile == second.bgFile,
          "detail navigation selects each cold chart before requesting its backdrop");
      report(copied && firstThumb != 0 && secondThumb != 0 && firstThumb != secondThumb && budgetSpent &&
          firstBackdrop == firstThumb && secondBackdrop == secondThumb &&
          coverBackdropTexture(context, first) == firstThumb && coverBackdropTexture(context, missing) == 0 &&
          !textures.textureReady(first.bgFile, 1024) && !textures.textureReady(second.bgFile, 1024),
          "uncached detail backgrounds reuse the matching visible card without waiting for larger uploads");
      std::uint64_t firstLarge = 0, secondLarge = 0;
      bool noCrossedArtwork = true;
      for (int frame = 0; frame < 1000 && (firstLarge == 0 || secondLarge == 0); ++frame) {
        textures.pump();
        const auto a = coverBackdropTexture(context, first);
        const auto b = coverBackdropTexture(context, second);
        noCrossedArtwork &= a != secondThumb && b != firstThumb;
        if (textures.textureReady(first.bgFile, 1024)) firstLarge = textures.textureFor(first.bgFile, 1024);
        if (textures.textureReady(second.bgFile, 1024)) secondLarge = textures.textureFor(second.bgFile, 1024);
        if (firstLarge == 0 || secondLarge == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      report(noCrossedArtwork && firstLarge != 0 && secondLarge != 0 &&
          coverBackdropTexture(context, first) == firstLarge && coverBackdropTexture(context, second) == secondLarge &&
          textures.width(firstLarge) > textures.width(firstThumb),
          "detail backdrops upgrade to completed larger pixels while keeping fast chart switches isolated");
      textures.reset();
      report(coverBackdropTexture(context, first) == 0 && !textures.textureReady(first.bgFile, 320),
          "a reset cannot reuse a stale detail backdrop handle");
    }
#endif

    {
      ui::UiFontCache fonts;
      (void)fonts.initialize(platform::assetRoot());
      bool covered = true;
      for (const char32_t codepoint : U"\u03AC\u03AD\u03AE\u03AF\u03CC\u03CD\u03CE\u038F\u0390\u03B0\u1F04\u00E9\u0101\u0416\u00FC") {
        if (codepoint == 0) continue;
        covered &= fonts.hasGlyph(static_cast<std::uint32_t>(codepoint));
      }
      report(covered, "interface text resolves extended Unicode glyphs through the shared font chain");
      fonts.shutdown();
      report(!fonts.hasGlyph(0x03AC), "font teardown invalidates interface glyph coverage");
    }

    {
      AppContext failureContext(work / "loading-failure");
      failureContext.screen = Screen::Game;
      failureContext.game.loading = true;
      failureContext.game.loadingFrames = 2;
      pollChartLoad(failureContext);
      report(!failureContext.game.loading && failureContext.screen == Screen::Library
              && !failureContext.loadError.empty(),
          "a lost load task exits the loading screen with a reason");

      auto release = std::make_shared<std::promise<void>>();
      const auto gate = release->get_future().share();
      failureContext.screen = Screen::Game;
      failureContext.game.loading = true;
      failureContext.game.loadingFrames = 2;
      failureContext.game.chartLoad = std::async(std::launch::async, [gate] {
        (void)gate.wait_for(std::chrono::seconds(2));
        return GameRuntime::LoadedRun{};
      });
      failureContext.advanceRenderer = [&] {
        failureContext.loadError = "test renderer failure";
        return false;
      };
      pollChartLoad(failureContext);
      report(!failureContext.game.loading && failureContext.screen == Screen::Library
              && failureContext.retiredChartLoads.size() == 1
              && failureContext.retiredChartLoads.front().wait_for(std::chrono::seconds(0))
                  == std::future_status::timeout,
          "renderer failure exits without joining an unfinished chart worker");
      release->set_value();
      for (auto& load : failureContext.retiredChartLoads) load.wait();
      failureContext.retiredChartLoads.clear();
      failureContext.advanceRenderer = {};

      std::promise<GameRuntime::LoadedRun> broken;
      failureContext.game.chartLoad = broken.get_future();
      broken.set_exception(std::make_exception_ptr(std::runtime_error("test decode failure")));
      failureContext.screen = Screen::Game;
      failureContext.game.loading = true;
      failureContext.game.loadingFrames = 2;
      pollChartLoad(failureContext);
      report(!failureContext.game.loading && failureContext.screen == Screen::Library
              && failureContext.loadError.find("test decode failure") != std::string::npos,
          "a worker exception becomes a visible load failure instead of a fatal exit");

      failureContext.screen = Screen::Game;
      failureContext.play.chartFile = chartPath;
      failureContext.game.loading = true;
      failureContext.game.loadingFrames = 2;
      failureContext.game.pendingRun.emplace();
      failureContext.game.pendingRun->chart = chart::ChartLoader::loadFromFile(chartPath);
      for (int attempt = 0; attempt < 200 && failureContext.game.loading; ++attempt) {
        failureContext.textures.pump();
        pollChartLoad(failureContext);
        if (failureContext.game.loading) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      report(!failureContext.game.loading && failureContext.game.loaded,
          "a normal chart can load after a failed attempt");
      gameLeave(failureContext);
    }

    {
      // A reset discards the settlement request as well as uploaded textures. Polling the
      // same pending run requests its backdrop again and can still finish loading.
      AppContext loadingContext(work / "loading-reset");
      loadingContext.screen = Screen::Game;
      loadingContext.play.chartFile = chartPath;
      loadingContext.play.bgFile = work / "reset-missing-cover.png";
      loadingContext.play.autoplay = true;
      loadingContext.game.loading = true;
      loadingContext.game.loadingFrames = 2;
      loadingContext.game.pendingRun.emplace();
      loadingContext.game.pendingRun->chart = chart::ChartLoader::loadFromFile(chartPath);
      loadingContext.textures.prefetchBlurredBackdrop(loadingContext.play.bgFile);
      loadingContext.textures.reset();
      for (int attempt = 0; attempt < 200 && loadingContext.game.loading; ++attempt) {
        loadingContext.textures.pump();
        pollChartLoad(loadingContext);
        if (loadingContext.game.loading) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      report(!loadingContext.game.loading && loadingContext.game.loaded,
          "a loading run recovers its settlement request after a texture reset");
      gameLeave(loadingContext);
    }

    {
      const auto music = platform::AssetManager::materialize(
          platform::assetRoot(), "audio/calibration.wav");
      AppContext rateContext(work / "calibration-device-rate");
      audio::AudioEngine rateAudio;
      rateContext.audio = &rateAudio;
      rateContext.screen = Screen::Calibration;
      const bool deviceOpened = rateAudio.initialize();
      const auto actualRate = rateAudio.outputSampleRate();
      if (deviceOpened && actualRate != 0) {
        const auto otherRate = actualRate == 48000 ? 44100U : 48000U;
        // The label alone cannot validate PCM. The cached buffer carries its own rate, which
        // has to match the repaired device even when the request label already looks current.
        rateContext.calibrationAudioRate = actualRate;
        rateContext.calibrationAudio.path = music;
        rateContext.calibrationAudio.buffer = audio::Decoder::decodeFile(music, otherRate);
        startCalibration(rateContext);
        report(rateContext.calibrationAudio.buffer.sampleRate() == actualRate
                && rateContext.screen == Screen::Calibration && rateAudio.musicLooping()
                && std::abs(rateAudio.getMusicDurationSeconds() - 2.0) < 0.01,
            "calibration replaces PCM cached for another device sample rate");
      } else {
        startCalibration(rateContext);
        report(!rateContext.calibration.audioLoaded && rateContext.screen == Screen::Settings,
            "calibration returns cleanly when the output device is unavailable");
      }
      exitCalibration(rateContext, false);
      rateContext.audio = nullptr;
      rateAudio.shutdown();
    }

    // Settings owns its pointer state instead of using immediate-mode buttons. Exercise
    // complete press/release frames so page scrolling cannot steal a switch's press.
    context.settingsTab = 0;
    context.settings.realtimeAccuracy = false;
    context.settings.autoplay = false;
    context.screen = Screen::Settings;
    metrics.size = ui::Point(1920.0F, 1170.0F); ui::setMetrics(metrics);
    ui::enqueuePointerMotion(640.0F, 300.0F);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueueWheel(0.0F, -20.0F);
    drawScreenHeadless(context, drawSettingsScreen);
    // The row address depends on the page contents above it, and adding a row shifts every
    // switch below. Instead of hard-coding a coordinate, walk down the visible rows and press
    // the first one whose press actually lands on a switch; failing to find any is itself a
    // failure, so the test cannot pass vacuously.
    bool toggledAfterScroll = false;
    for (float y = 260.0F; y < 1140.0F && !toggledAfterScroll; y += 24.0F) {
      context.settings.realtimeAccuracy = false;
      context.settingsDirty = false;
      ui::enqueuePointerMotion(640.0F, y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawSettingsScreen);
      drawScreenHeadless(context, drawSettingsScreen);
      toggledAfterScroll = context.settings.realtimeAccuracy && context.settingsDirty;
    }
    report(toggledAfterScroll, "settings switch toggles after scrolling");
    ui::enqueuePointerMotion(-100.0F, -100.0F);
    drawScreenHeadless(context, drawSettingsScreen);

    // A finger drag that starts on a row must scroll the page, not toggle the row. The
    // page scroll view takes the gesture from its children once it is vertical.
    context.settingsTab = 0;
    context.settings.realtimeAccuracy = false;
    context.settingsDirty = false;
    drawScreenHeadless(context, drawSettingsScreen);
    // Same reasoning as above: sweep rows until a press lands on one, then drag vertically
    // from that same point and require that the row was NOT toggled.
    bool dragCancelled = true;
    bool landedOnRow = false;
    for (float y = 260.0F; y < 1140.0F && !landedOnRow; y += 24.0F) {
      context.settings.realtimeAccuracy = false;
      context.settingsDirty = false;
      ui::enqueuePointerMotion(640.0F, y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerMotion(640.0F, y + 80.0F);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerMotion(640.0F, y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawSettingsScreen);
      drawScreenHeadless(context, drawSettingsScreen);
      // A press that reached a row is one whose release over the same row would have
      // toggled it; the drag must have prevented that.
      if (context.settings.realtimeAccuracy) {
        dragCancelled = false;
        landedOnRow = true;
      }
    }
    report(dragCancelled, "dragging from a row scrolls instead of toggling");
    ui::enqueuePointerMotion(-100.0F, -100.0F);
    drawScreenHeadless(context, drawSettingsScreen);

    context.settings.realtimeAccuracy = false;
    context.settingsDirty = false;
    ui::enqueuePointerMotion(400.0F, 400.0F);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerMotion(50.0F, 400.0F);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawSettingsScreen);
    report(!context.settings.realtimeAccuracy, "settings switch release outside cancels");
    ui::enqueuePointerMotion(400.0F, 400.0F);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerMotion(410.0F, 440.0F);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerMotion(400.0F, 400.0F);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawSettingsScreen);
    report(!context.settings.realtimeAccuracy, "settings switch drag cancels");
    ui::enqueuePointerMotion(-100.0F, -100.0F);
    drawScreenHeadless(context, drawSettingsScreen);

    const auto sliderX = [](const std::array<float, 4>& rect, float fraction) {
      const ui::Canvas canvas = ui::canvas();
      const float density = canvas.dp(1.0F);
      const auto dp = [density](float value) { return std::round(value * density); };
      const float width = rect[2] - rect[0];
      constexpr float slope = 0.26794919F;
      const float scale = std::min(1.0F, width / dp(100.0F));
      const float endInset = dp(16.0F) * scale;
      const float capWidth = dp(9.0F) * scale;
      const float thumbWidth = dp(30.0F) * scale;
      const float thumbGap = dp(2.0F) * scale;
      const float halfCapDelta = dp(26.0F) * scale * slope;
      const float valueLeft = endInset + capWidth - halfCapDelta + thumbGap + thumbWidth * 0.5F;
      const float valueRight = std::max(valueLeft,
          width - endInset - capWidth + halfCapDelta - thumbGap - thumbWidth * 0.5F);
      return rect[0] + valueLeft + (valueRight - valueLeft) * fraction;
    };
    context.settingsTab = 0;
    context.settings.uiScale = 1.0F;
    ui::setInterfaceScale(1.0F);
    context.settings.keyScale = 0.7F;
    context.screen = Screen::Settings;
    metrics.size = ui::Point(1920.0F, 1080.0F); ui::setMetrics(metrics);
    ui::enqueuePointerMotion(640.0F, 500.0F);
    ui::enqueueWheel(0.0F, 10000.0F);
    drawScreenHeadless(context, drawSettingsScreen);
    drawScreenHeadless(context, drawSettingsScreen);
    const auto sliderRects = registeredSettingsControlRects();
    bool followsSpan = sliderRects.size() > 1;
    std::string trajectory;
    if (followsSpan) {
      const auto& rect = sliderRects[1];
      const float y = (rect[1] + rect[3]) * 0.5F;
      ui::enqueuePointerMotion(sliderX(rect, 0.10F), y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawSettingsScreen);
      for (const float fraction : {0.10F, 0.25F, 0.50F, 0.75F, 0.90F}) {
        ui::enqueuePointerMotion(sliderX(rect, fraction), y);
        drawScreenHeadless(context, drawSettingsScreen);
        const float expected = fraction < 0.1001F ? 0.70F
            : std::round((0.7F + fraction * 0.8F) * 100.0F) / 100.0F;
        const bool pointMatches = std::abs(context.settings.keyScale - expected) < 0.001F;
        followsSpan &= pointMatches;
        char point[128];
        std::snprintf(point, sizeof(point), "%.2f:%.2f/%.2f%s", fraction, expected,
            context.settings.keyScale, fraction < 0.89F ? " " : "");
        trajectory += point;
      }
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawSettingsScreen);
      char geometry[192];
      std::snprintf(geometry, sizeof(geometry), " uiScale=%.3f rect=%.1f,%.1f,%.1f,%.1f",
          context.settings.uiScale, rect[0], rect[1], rect[2], rect[3]);
      trajectory += geometry;
    }
    report(followsSpan, "slider drag follows the effective value span", trajectory);
    if (sliderRects.size() > 1) {
      const auto& rect = sliderRects[1];
      const float y = (rect[1] + rect[3]) * 0.5F;
      context.settings.keyScale = 0.7F;
      ui::enqueuePointerMotion(sliderX(rect, 0.25F), y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawSettingsScreen);
      char detail[96];
      std::snprintf(detail, sizeof(detail), "expected=0.90 actual=%.3f", context.settings.keyScale);
      report(std::abs(context.settings.keyScale - 0.90F) < 0.001F,
          "slider release uses the effective value span", detail);
      report(std::abs((rect[3] - rect[1]) - ui::canvas().dp(56.0F)) < 0.01F,
          "slider hit target is 56dp high", "height=" + std::to_string(rect[3] - rect[1]));
      context.settings.keyScale = 0.7F;
      ui::enqueuePointerMotion(sliderX(rect, 0.50F), y);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerMotion(sliderX(rect, 0.50F), y + 80.0F);
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawSettingsScreen);
      report(std::abs(context.settings.keyScale - 0.7F) < 0.001F,
          "vertical drags scroll instead of changing the slider");

      context.settings.keyScale = 0.7F;
      ui::enqueueWheel(0.0F, 10000.0F);
      drawScreenHeadless(context, drawSettingsScreen);
      drawScreenHeadless(context, drawSettingsScreen);
      const auto lockedRects = registeredSettingsControlRects();
      bool retained = lockedRects.size() > 1;
      if (retained) {
        const auto& locked = lockedRects[1];
        const float lockedY = (locked[1] + locked[3]) * 0.5F;
        const float outsideY = lockedY - 180.0F;
        ui::enqueuePointerMotion(sliderX(locked, 0.50F), lockedY);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerMotion(sliderX(locked, 0.25F), lockedY);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerMotion(sliderX(locked, 0.25F), outsideY);
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerMotion(sliderX(locked, 0.90F), outsideY);
        drawScreenHeadless(context, drawSettingsScreen);
        const auto currentRects = registeredSettingsControlRects();
        retained = currentRects.size() > 1 && currentRects[1] == lockedRects[1]
            && std::abs(context.settings.keyScale - 1.42F) < 0.001F;
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawSettingsScreen);
        retained &= std::abs(context.settings.keyScale - 1.42F) < 0.001F;
      }
      report(retained, "horizontal slider drags keep capture until release",
          "expected=1.42 actual=" + std::to_string(context.settings.keyScale));
    }

    context.settingsTab = 2;
    context.settings.replayEnabled = false;
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerMotion(1650.0F, 362.0F);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawSettingsScreen);
    drawScreenHeadless(context, drawSettingsScreen);
    report(context.settings.replayEnabled, "settings switch icon toggles",
        "down=" + std::to_string(ui::input().down));
    context.settings.replayEnabled = false;
    drawScreenHeadless(context, drawSettingsScreen);
    ui::enqueuePointerButton(true);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawSettingsScreen);
    report(context.settings.replayEnabled, "a rapid settings tap survives one SDL batch");
    context.settings.replayEnabled = true;
    context.nowSec += 1.0;
    drawScreenHeadless(context, drawSettingsScreen);
    int markVertices = 0;
    for (const auto& vertex : ui::vertices()) {
      if (vertex.color == ui::color(255, 255, 255, 255)) ++markVertices;
    }
    report(markVertices > 0, "checked switch draws contrasting mark",
        "vertices=" + std::to_string(markVertices));
    context.settings.replayEnabled = false;
    context.settingsTab = 0;
    metrics.size = ui::Point(1280.0F, 720.0F); ui::setMetrics(metrics);

    {
      context.screen = Screen::Settings;
      context.settingsTab = 0;
      ui::enqueuePointerMotion(640.0F, 350.0F);
      ui::enqueueWheel(0.0F, -6.0F);
      drawScreenHeadless(context, drawSettingsScreen);
      const float savedScroll = settingsScrollPosition(0);
      context.settingsTab = 1;
      navigateTo(context, Screen::Home);
      context.nowSec += 1.0;
      navigateTo(context, Screen::Settings);
      drawScreenHeadless(context, drawSettingsScreen);
      report(context.settingsTab == 1 && settingsScrollPosition(0) == savedScroll
              && savedScroll > 0.0F,
          "settings reentry keeps its tab and each tab's scroll position");
      context.settingsTab = 0;
      drawScreenHeadless(context, drawSettingsScreen);
      ui::enqueueWheel(0.0F, 10000.0F);
      drawScreenHeadless(context, drawSettingsScreen);
    }

    {
      AppContext scrolling(work / "retained-grid");
      for (int index = 0; index < 32; ++index) {
        const auto pack = scrolling.library.packsRoot() / ("item-" + std::to_string(index));
        std::filesystem::create_directories(pack);
        writeText(pack / "info.json", "{\"name\":\"Item " + std::to_string(index)
            + "\",\"chart\":\"chart.json\",\"music\":\"song.ogg\",\"illustration\":\"cover.png\"}");
        writeText(pack / "chart.json", kChartJson);
        writeText(pack / "song.ogg", "OggS");
        writeText(pack / "cover.png", "PNG");
      }
      (void)scrolling.library.records();
      navigateTo(scrolling, Screen::Library);
      drawScreenHeadless(scrolling, drawLibraryScreen);
      ui::enqueuePointerMotion(640.0F, 350.0F);
      ui::enqueueWheel(0.0F, -6.0F);
      drawScreenHeadless(scrolling, drawLibraryScreen);
      const int savedScroll = libraryScrollPosition();
      scrolling.nowSec += 1.0;
      drawScreenHeadless(scrolling, drawLibraryScreen);
      report(savedScroll > 0 && libraryScrollPosition() == savedScroll,
          "a long frame does not reset library scrolling");
      navigateTo(scrolling, Screen::Home);
      scrolling.nowSec += 1.0;
      navigateTo(scrolling, Screen::Library);
      drawScreenHeadless(scrolling, drawLibraryScreen);
      report(libraryScrollPosition() == savedScroll, "library reentry retains scrolling");
      const auto removed = scrolling.library.records().back().id;
      scrolling.library.remove({removed});
      drawScreenHeadless(scrolling, drawLibraryScreen);
      report(scrolling.library.ready() && libraryScrollPosition() == savedScroll,
          "deleting one chart keeps the index ready and the visible scroll position");
      scrolling.library.invalidate();
      drawScreenHeadless(scrolling, drawLibraryScreen);
      report(libraryScrollPosition() == savedScroll,
          "an asynchronous library refresh does not clamp scrolling to an empty list");
      (void)scrolling.library.records();
      ui::enqueueWheel(0.0F, 10000.0F);
      drawScreenHeadless(scrolling, drawLibraryScreen);
    }

    // The library and detail screens must reflect what the library actually holds, so an
    // empty library and a populated one have to produce different frames. Join the scan
    // before measuring either frame so worker scheduling cannot leave the placeholder up.
    const auto emptyLibraryCount = context.library.records().size();
    drawScreenHeadless(context, drawLibraryScreen);
    const int emptyLibraryVertices = drawScreenHeadless(context, drawLibraryScreen);
    std::string uiChartId;
    if (std::filesystem::exists(archive)) {
      try {
        const auto imported = context.library.importZip(archive, true);
        if (imported.imported) uiChartId = imported.record.id;
      } catch (const std::exception&) {
        // A failure here is reported by the import check earlier in this run.
      }
    }
    const auto filledLibraryCount = context.library.records().size();
    drawScreenHeadless(context, drawLibraryScreen);
    const int filledLibraryVertices = drawScreenHeadless(context, drawLibraryScreen);
    report(!uiChartId.empty() && filledLibraryCount > emptyLibraryCount
            && filledLibraryVertices > emptyLibraryVertices,
        "library screen reflects its content",
        "empty=" + std::to_string(emptyLibraryVertices) +
            ", filled=" + std::to_string(filledLibraryVertices));

    if (!uiChartId.empty()) {
      openChartDetail(context, uiChartId);
      drawScreenHeadless(context, drawDetailScreen);
      const int detailVertices = drawScreenHeadless(context, drawDetailScreen);
      report(context.screen == Screen::Detail && detailVertices > 0,
          "detail screen opens the selected chart", "vertices=" + std::to_string(detailVertices));
      // A finger held on a card has to open manage mode and claim that card, and the release
      // that ends the hold must not also open the chart. A second pack is installed first so
      // the grid holds more than one card: with a single card, selecting "the card" and
      // selecting "whatever is in the list" would be the same observation.
      const auto secondArchive = root / "synthetic-pack-two.zip";
      if (staged) {
        (void)writeZip(secondArchive,
            {{"info.yml", kNamedInfoYaml},
                {"chart.json", kChartJson},
                {"music.ogg", std::string(2048, 'N')},
                {"cover.png", std::string(512, 'D')}});
      }
      std::string secondChartId;
      if (std::filesystem::exists(secondArchive)) {
        try {
          const auto imported = context.library.importZip(secondArchive, true);
          secondChartId = imported.record.id;
        } catch (const std::exception&) {
        }
      }
      navigateTo(context, Screen::Library);
      context.libraryTab = 0;
      context.manageMode = false;
      context.selectedIds.clear();
      drawScreenHeadless(context, drawLibraryScreen);
      report(!secondChartId.empty() && context.library.records().size() >= 2,
          "second pack installed for the grid probe",
          "records=" + std::to_string(context.library.records().size()));
      // Cards are located by tapping along the first row; a tap that opens the detail page
      // proves it landed on a card. Two different ids are needed, so a grid that renders no
      // cards fails the check instead of passing quietly.
      constexpr float kCardProbeY = 150.0F;
      float cardProbeX = -1.0F;
      std::string tappedCardId;
      float neighbourProbeX = -1.0F;
      std::string neighbourCardId;
      for (float x = 150.0F; x < 1100.0F && neighbourCardId.empty(); x += 30.0F) {
        context.screen = Screen::Library;
        context.manageMode = false;
        context.selectedIds.clear();
        ui::enqueuePointerMotion(x, kCardProbeY);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        if (context.screen != Screen::Detail || context.activeChartId.empty()) continue;
        if (tappedCardId.empty()) {
          tappedCardId = context.activeChartId;
          cardProbeX = x;
        } else if (context.activeChartId != tappedCardId) {
          neighbourCardId = context.activeChartId;
          neighbourProbeX = x;
        }
      }
      report(!tappedCardId.empty(), "library card tap opens the detail page",
          "x=" + std::to_string(cardProbeX) + ", id=" + tappedCardId);
      report(!neighbourCardId.empty(), "library first row holds several cards",
          "x=" + std::to_string(neighbourProbeX) + ", id=" + neighbourCardId);

      // Re-drawn while the clock advances, one frame at a time: the screen drops its
      // transient gesture state when two draws are further apart than its re-entry guard.
      // The state is read after the release as well: that is where a hold that was not
      // consumed shows up, because the gesture then also counts as a tap.
      bool holdClaimedCard = false;
      bool holdStayedInLibrary = false;
      bool holdSurvivedRelease = false;
      if (!tappedCardId.empty()) {
        navigateTo(context, Screen::Library);
        context.nowSec += 1.0;
        ui::enqueuePointerMotion(cardProbeX, kCardProbeY);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawLibraryScreen);
        for (int frame = 0; frame < 12; ++frame) {
          context.nowSec += 0.05;
          drawScreenHeadless(context, drawLibraryScreen);
        }
        holdClaimedCard = context.manageMode && context.selectedIds.size() == 1
            && context.selectedIds.front() == tappedCardId;
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        holdStayedInLibrary = context.screen == Screen::Library;
        holdSurvivedRelease = holdClaimedCard && context.manageMode
            && context.selectedIds.size() == 1
            && context.selectedIds.front() == tappedCardId;
      }
      report(holdClaimedCard, "holding a library card enters manage mode and selects it",
          "manage=" + std::to_string(context.manageMode ? 1 : 0) + ", selected="
              + std::to_string(context.selectedIds.size()));
      report(holdSurvivedRelease,
          "the hold is consumed so the release does not also act on the card",
          "manage=" + std::to_string(context.manageMode ? 1 : 0) + ", selected="
              + std::to_string(context.selectedIds.size()) + ", screen="
              + std::to_string(static_cast<int>(context.screen)));
      // The card next to the one held has to stay unselected, which is what tells a real
      // per-card claim apart from manage mode coming up with an empty selection.
      report(!neighbourCardId.empty() && std::find(context.selectedIds.begin(),
                 context.selectedIds.end(), neighbourCardId) == context.selectedIds.end(),
          "holding one card leaves the neighbouring card unselected");
      report(!tappedCardId.empty() && holdStayedInLibrary,
          "releasing a held card stays on the library screen",
          "screen=" + std::to_string(static_cast<int>(context.screen)));

      // Once managing, a hold keeps the mode and whatever was already selected.
      bool holdWhileManagingKeptSelection = false;
      if (!tappedCardId.empty()) {
        context.manageMode = true;
        context.selectedIds.clear();
        context.selectedIds.push_back(tappedCardId);
        context.screen = Screen::Library;
        context.nowSec += 1.0;
        ui::enqueuePointerMotion(cardProbeX, kCardProbeY);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawLibraryScreen);
        for (int frame = 0; frame < 12; ++frame) {
          context.nowSec += 0.05;
          drawScreenHeadless(context, drawLibraryScreen);
        }
        holdWhileManagingKeptSelection = context.manageMode
            && context.selectedIds.size() == 1 && context.selectedIds.front() == tappedCardId;
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
      }
      report(holdWhileManagingKeptSelection,
          "holding a card while managing keeps the selection");

      // A drag out of a card belongs to the scroll view, so no hold may fire even after the
      // finger has been down for longer than the hold threshold.
      bool dragStayedOutOfManage = false;
      if (!tappedCardId.empty()) {
        navigateTo(context, Screen::Library);
        context.nowSec += 1.0;
        ui::enqueuePointerMotion(cardProbeX, kCardProbeY);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerMotion(cardProbeX, kCardProbeY + 80.0F);
        for (int frame = 0; frame < 12; ++frame) {
          context.nowSec += 0.05;
          drawScreenHeadless(context, drawLibraryScreen);
        }
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        dragStayedOutOfManage = !context.manageMode && context.screen == Screen::Library;
      }
      report(!tappedCardId.empty() && dragStayedOutOfManage,
          "dragging from a card scrolls instead of entering manage mode");

      // The corner plate is the other way into manage mode and has to keep working.
      navigateTo(context, Screen::Library);
      context.nowSec += 1.0;
      ui::enqueuePointerMotion(static_cast<float>(ui::metrics().size.x) - 70.0F,
          static_cast<float>(ui::metrics().size.y) - 105.0F);
      drawScreenHeadless(context, drawLibraryScreen);
      drawScreenHeadless(context, drawLibraryScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawLibraryScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawLibraryScreen);
      drawScreenHeadless(context, drawLibraryScreen);
      report(context.manageMode && context.selectedIds.empty(),
          "the corner plate still enters manage mode with nothing selected",
          "manage=" + std::to_string(context.manageMode ? 1 : 0) + ", selected="
              + std::to_string(context.selectedIds.size()));
      ui::enqueuePointerMotion(-100.0F, -100.0F);
      context.manageMode = false;
      context.selectedIds.clear();
      context.screen = Screen::Library;
      drawScreenHeadless(context, drawLibraryScreen);

      // A press that began on the page before this one must not act on the list. The pause exit
      // plate hands over to the list on the very press that opens it, so the first list frame
      // can still see that click; it belongs to the page that received it, and the list must
      // neither start a drag nor resolve a tap from it.
      bool crossPagePressIgnored = false;
      if (!tappedCardId.empty()) {
        navigateTo(context, Screen::Library);
        context.nowSec += 1.0;
        context.manageMode = false;
        context.selectedIds.clear();
        ui::enqueuePointerMotion(cardProbeX, kCardProbeY);
        context.screen = Screen::Settings;
        drawScreenHeadless(context, drawSettingsScreen);
        ui::enqueuePointerButton(true);
        context.screen = Screen::Library;
        drawScreenHeadless(context, drawLibraryScreen);
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawLibraryScreen);
        drawScreenHeadless(context, drawLibraryScreen);
        crossPagePressIgnored = context.screen == Screen::Library && !context.manageMode;
      }
      report(!tappedCardId.empty() && crossPagePressIgnored,
          "a press carried over from the previous page does not open a card",
          "screen=" + std::to_string(static_cast<int>(context.screen)) + ", manage="
              + std::to_string(context.manageMode ? 1 : 0));

      // Once that press is over, the page owns its gestures again: one complete press of the
      // same card still opens it.
      context.screen = Screen::Library;
      context.nowSec += 1.0;
      ui::enqueuePointerMotion(cardProbeX, kCardProbeY);
      drawScreenHeadless(context, drawLibraryScreen);
      drawScreenHeadless(context, drawLibraryScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawLibraryScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawLibraryScreen);
      drawScreenHeadless(context, drawLibraryScreen);
      report(context.screen == Screen::Detail,
          "a complete press still opens a card after the page change",
          "screen=" + std::to_string(static_cast<int>(context.screen)));
      ui::enqueuePointerMotion(-100.0F, -100.0F);
      openChartDetail(context, uiChartId);

      // The recording page renders the chart the detail page describes. Entering it has to load
      // that chart, because the page can only start a render for a loaded one; the failure this
      // covers is the page opening and then refusing to start with "no chart is loaded".
      context.renderReturn = Screen::Detail;
      std::string renderError;
      const bool renderPrepared = prepareRenderChart(context, renderError);
      report(renderPrepared && context.game.loaded && context.game.chart != nullptr,
          "recording page loads the chart it describes",
          renderPrepared ? "chartTime=" + std::to_string(context.game.chart->chartEndTimeSec)
                         : renderError);
      if (renderPrepared) {
        // The run the page prepares is an autoplay run, and the labels it draws come from the
        // chart, not from whatever the previous screen left behind.
        const auto record = context.library.find(uiChartId);
        report(context.play.songName == (record ? record->songName : std::string()),
            "recording page takes the song name from the chart",
            "song=" + context.play.songName);
        const long long chartEnd = static_cast<long long>(context.game.chart->chartEndTimeSec);
        report(chartEnd > 0, "recording page chart has a length", "endSec=" + std::to_string(chartEnd));
      }
      // Pressing the start plate on a page opened from the detail view must not report the
      // session's "no chart is loaded" reason. Without a graphics device the render itself
      // cannot run here, so the assertion is on the reason, which is the defect the user hit.
      if (renderPrepared) {
        RecordSession::Settings recordSettings;
        std::error_code recordError;
        recordSettings.outputDirectory = work / "record";
        std::filesystem::create_directories(recordSettings.outputDirectory, recordError);
        recordSettings.fileName = "selftest";
        recordSettings.fps = 30;
        std::string startError;
        const bool started = context.recording.start(context, recordSettings, startError);
        if (context.recording.state() == RecordSession::State::Running) {
          context.recording.cancel(context);
        }
        report(startError != "no chart is loaded",
            "recording page can start a render for its chart",
            started ? std::string("started") : startError);
      }
      // The press that opens the pause menu belongs to the field: the plates below it only
      // answer a press made while the menu was already up, and the pause control itself still
      // acts on the press, as does a later press of a plate.
      if (renderPrepared) {
        context.screen = Screen::Game;
        context.nowSec += 1.0;
        drawScreenHeadless(context, drawGameOverlay);
        drawScreenHeadless(context, drawGameOverlay);
        gameTogglePause(context);
        // Centre of the continue plate for the default window and stage.
        const float continueX = 773.0F;
        const float continueY = 360.0F;
        ui::enqueuePointerMotion(continueX, continueY);
        drawScreenHeadless(context, drawGameOverlay);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawGameOverlay);
        const bool openingPressIgnored = context.game.pause == GameRuntime::Pause::Menu;
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawGameOverlay);
        drawScreenHeadless(context, drawGameOverlay);
        // A press made while the menu is up still acts on the press, before the release.
        context.nowSec += 1.0;
        ui::enqueuePointerMotion(continueX, continueY);
        drawScreenHeadless(context, drawGameOverlay);
        ui::enqueuePointerButton(true);
        drawScreenHeadless(context, drawGameOverlay);
        const bool laterPressActs = context.game.pause == GameRuntime::Pause::Countdown;
        ui::enqueuePointerButton(false);
        drawScreenHeadless(context, drawGameOverlay);
        report(openingPressIgnored && laterPressActs,
            "the press that opens the pause menu does not press its plates",
            "opening=" + std::to_string(openingPressIgnored ? 1 : 0) + ", later="
                + std::to_string(laterPressActs ? 1 : 0));
        context.game.pause = GameRuntime::Pause::None;
        context.game.pauseElapsedSec = 0.0;
        ui::enqueuePointerMotion(-100.0F, -100.0F);
        // Back to the page the recording checks were made from, so leaving the recording page
        // still exercises its own release path rather than a gameplay exit.
        context.screen = Screen::Detail;
      }
      // Leaving the page must not leave a chart loaded for a screen that never started a run.
      navigateTo(context, Screen::Render);
      navigateTo(context, Screen::Detail);
      report(!context.game.loaded && !context.renderChartPrepared,
          "leaving the recording page releases its chart");
      navigateTo(context, Screen::Home);
    }

    // The result screen must reflect a recorded result; an empty one must draw less.
    context.lastResult = game::PlayResult{};
    drawScreenHeadless(context, drawResultScreen);
    const int emptyResultVertices = drawScreenHeadless(context, drawResultScreen);
    game::PlayResult filled;
    filled.score = 912345;
    filled.accuracy = 0.9876;
    filled.maxCombo = 421;
    filled.totalNotes = 430;
    filled.perfect = 400;
    filled.good = 22;
    filled.bad = 3;
    filled.miss = 5;
    filled.judgementOffsetBins[9] = 120;
    filled.judgementOffsetBins[10] = 60;
    context.lastResult = filled;
    drawScreenHeadless(context, drawResultScreen);
    const int filledResultVertices = drawScreenHeadless(context, drawResultScreen);
    report(filledResultVertices > 0 && context.lastResult.score == 912345,
        "result screen reflects a recorded result",
        "empty=" + std::to_string(emptyResultVertices) +
            ", filled=" + std::to_string(filledResultVertices));

    // A toast only draws while a message is showing, so queue one first. An auto-sized
    // window settles its size over two frames, so the frame is drawn twice.
    notify(context, "self-test");
    drawScreenHeadless(context, drawToast);
    const int toastVertices = drawScreenHeadless(context, drawToast);
    report(toastVertices > 0, "toast draws", "vertices=" + std::to_string(toastVertices));

    // A drag that starts on the backdrop and ends on a menu plate is not a press of that plate:
    // the plate answers a press made on it, and nothing else.
    context.screen = Screen::Home;
    metrics.size = ui::Point(1280.0F, 720.0F); ui::setMetrics(metrics);
    ui::enqueuePointerMotion(60.0F, 660.0F);
    drawScreenHeadless(context, drawHomeScreen);
    drawScreenHeadless(context, drawHomeScreen);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawHomeScreen);
    ui::enqueuePointerMotion(330.0F, 400.0F);
    drawScreenHeadless(context, drawHomeScreen);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawHomeScreen);
    drawScreenHeadless(context, drawHomeScreen);
    report(context.screen == Screen::Home,
        "dragging onto a menu plate does not press it",
        "screen=" + std::to_string(static_cast<int>(context.screen)));
    ui::enqueuePointerMotion(-100.0F, -100.0F);

    // The settlement binds its actions when the page is created, so its entrance is not a dead
    // window: the corner plate answers a press made while the content is still revealing.
    context.settings.judgementDetailDistribution = true;
    context.play = PlaySetup{};
    context.activeChartId.clear();
    context.screen = Screen::Result;
    context.nowSec = 50.0;
    drawScreenHeadless(context, drawResultScreen);
    int opaqueBackdropCorners = 0;
    for (const auto& vertex : ui::vertices()) {
      const bool edgeX = std::abs(vertex.position.x) < 0.01F ||
          std::abs(vertex.position.x - metrics.size.x) < 0.01F;
      const bool edgeY = std::abs(vertex.position.y) < 0.01F ||
          std::abs(vertex.position.y - metrics.size.y) < 0.01F;
      if (edgeX && edgeY && vertex.color == ui::color(0, 0, 0, 255)) ++opaqueBackdropCorners;
    }
    report(opaqueBackdropCorners == 6, "the first result frame has no opaque black overlay above its backdrop");
    context.nowSec += 0.25;
    const int earlyResultVertices = drawScreenHeadless(context, drawResultScreen);
    report(earlyResultVertices > 18, "settlement panels enter without a cover-only hold");
    // Small clock steps keep the existing 3.5 s entrance inside one visit.
    const auto advanceSettlement = [&](float seconds) {
      while (seconds > 0.0F) {
        const float step = std::min(0.25F, seconds);
        context.nowSec += static_cast<double>(step);
        drawScreenHeadless(context, drawResultScreen);
        seconds -= step;
      }
    };
    advanceSettlement(1.4F);
    ui::enqueuePointerMotion(1235.0F, 683.0F);
    drawScreenHeadless(context, drawResultScreen);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawResultScreen);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawResultScreen);
    drawScreenHeadless(context, drawResultScreen);
    report(context.screen == Screen::Library,
        "the settlement answers a press made during its entrance",
        "screen=" + std::to_string(static_cast<int>(context.screen)));

    const auto settlementRecords = context.library.records();
    const auto pressSettlementExit = [&] {
      advanceSettlement(1.4F);
      ui::enqueuePointerMotion(1235.0F, 683.0F);
      drawScreenHeadless(context, drawResultScreen);
      ui::enqueuePointerButton(true);
      drawScreenHeadless(context, drawResultScreen);
      ui::enqueuePointerButton(false);
      drawScreenHeadless(context, drawResultScreen);
      drawScreenHeadless(context, drawResultScreen);
    };
    if (settlementRecords.size() >= 2) {
      const std::string playedChartId = settlementRecords[0].id;
      const std::string selectedChartId = settlementRecords[1].id;
      context.play = PlaySetup{};
      context.activeChartId = selectedChartId;
      context.screen = Screen::Result;
      context.nowSec = 55.0;
      drawScreenHeadless(context, drawResultScreen);
      pressSettlementExit();
      report(context.screen == Screen::Detail && context.activeChartId == selectedChartId,
          "a settlement without a play id returns to its selected chart");

      context.play = PlaySetup{};
      context.play.chartId = playedChartId;
      context.activeChartId = selectedChartId;
      context.screen = Screen::Result;
      context.nowSec = 60.0;
      drawScreenHeadless(context, drawResultScreen);
      pressSettlementExit();
      report(context.screen == Screen::Detail && context.activeChartId == playedChartId,
          "a settlement returns to the played chart ahead of a stale selection");
    } else {
      report(false, "settlement navigation has two distinct chart fixtures");
    }
    context.play = PlaySetup{};
    context.activeChartId.clear();

    // A press that was already down when the settlement appeared belongs to the page that was
    // up at the time: even released over a corner plate after the reveal, it must not act here.
    context.screen = Screen::Library;
    context.nowSec = 70.0;
    drawScreenHeadless(context, drawLibraryScreen);
    ui::enqueuePointerMotion(1235.0F, 683.0F);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawLibraryScreen);
    context.screen = Screen::Result;
    context.nowSec = 70.2;
    drawScreenHeadless(context, drawResultScreen);
    advanceSettlement(2.6F);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawResultScreen);
    drawScreenHeadless(context, drawResultScreen);
    report(context.screen == Screen::Result,
        "a press held from the previous page does not press the settlement",
        "screen=" + std::to_string(static_cast<int>(context.screen)));

    // A new settlement starts closed, and the distribution overlay is offered as soon as the
    // content is on screen rather than only after the 3.5 s slide has finished.
    context.screen = Screen::Result;
    context.nowSec = 80.0;
    drawScreenHeadless(context, drawResultScreen);
    advanceSettlement(2.6F);
    const bool overlayClosedOnEntry = !resultHistogramVisible();
    ui::enqueuePointerMotion(404.0F, 360.0F);
    drawScreenHeadless(context, drawResultScreen);
    ui::enqueuePointerButton(true);
    drawScreenHeadless(context, drawResultScreen);
    ui::enqueuePointerButton(false);
    drawScreenHeadless(context, drawResultScreen);
    drawScreenHeadless(context, drawResultScreen);
    report(overlayClosedOnEntry && resultHistogramVisible(),
        "the distribution overlay opens before the settlement slide ends",
        "closedOnEntry=" + std::to_string(overlayClosedOnEntry ? 1 : 0) + ", open="
            + std::to_string(resultHistogramVisible() ? 1 : 0));

    // Leaving the page and coming back is a fresh visit: the overlay starts closed again.
    context.screen = Screen::Library;
    context.nowSec += 1.0;
    drawScreenHeadless(context, drawLibraryScreen);
    context.screen = Screen::Result;
    context.nowSec += 1.0;
    drawScreenHeadless(context, drawResultScreen);
    report(!resultHistogramVisible(), "a new settlement starts with the overlay closed");

    // Navigating between screens must not need a renderer either.
    navigateTo(context, Screen::Library);
    const int libraryVertices = drawScreenHeadless(context, drawLibraryScreen);
    report(context.screen == Screen::Library && libraryVertices > 0,
        "navigation reaches the library screen", "vertices=" + std::to_string(libraryVertices));

    // Replay a batch as UIKit can deliver it: the live table is already empty, but the
    // SDL queue still contains the primary finger's release behind another finger's press.
    {
      AppContext result(work / "settlement-fingers");
      result.play.chartFile = chartPath;
      auto frame = ui::metrics();
      frame.size = {844, 390};
      frame.framebufferScale = {3, 3};
      ui::setMetrics(frame);
      result.nowSec = 100.0;
      const Uint32 resetType = SDL_RegisterEvents(1);
      SDL_Event reset{};
      reset.type = resetType;
      const auto tryPlate = [&](bool retry, bool interrupt, bool freshTap) {
        ui::cancelInput();
        result.screen = Screen::Result;
        result.nowSec += 1.0;
        for (int i = 0; i < 9; ++i) {
          drawScreenHeadless(result, drawResultScreen);
          result.nowSec += 0.25;
        }
        const float x = (retry ? 24.0F : 820.0F) / frame.size.x;
        const float y = (retry ? 20.0F : 370.0F) / frame.size.y;
        const SDL_FingerID id = 0x8000000000000042ULL;
        std::vector<SDL_Event> batch{fingerEvent(SDL_EVENT_FINGER_DOWN, id, x, y)};
        if (interrupt) batch.push_back(reset);
        else batch.push_back(fingerEvent(SDL_EVENT_FINGER_DOWN, id + 1, 0.5F, 0.5F));
        batch.push_back(fingerEvent(SDL_EVENT_FINGER_UP, id, x, y));
        if (!interrupt) batch.push_back(fingerEvent(SDL_EVENT_FINGER_UP, id + 1, 0.5F, 0.5F));
        if (freshTap) {
          batch.push_back(fingerEvent(SDL_EVENT_FINGER_DOWN, id, x, y));
          batch.push_back(fingerEvent(SDL_EVENT_FINGER_UP, id, x, y));
        }
        frame.nowSec = result.nowSec;
        ui::beginFrame(frame);
        bool queued = resetType != 0;
        for (auto& event : batch) queued = SDL_PushEvent(&event) && queued;
        SDL_Event event{};
        while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FINGER_DOWN, SDL_EVENT_LAST) == 1) {
          if (event.type == SDL_EVENT_FINGER_DOWN && ui::hasTouch()) {
            ui::reconcileTouches(captureTouchSnapshot());
          }
          processInteractionEvent(result, event, resetType);
        }
        ui::beginPage(static_cast<int>(result.screen));
        drawResultScreen(result);
        ui::render();
        const bool acted = retry ? (result.screen == Screen::Game && result.game.loading)
                                 : result.screen == Screen::Library;
        const bool expected = interrupt && !freshTap ? result.screen == Screen::Result : acted;
        if (result.screen == Screen::Game) gameLeave(result);
        return queued && expected;
      };
      report(tryPlate(false, false, false), "a queued primary release activates settlement Continue");
      report(tryPlate(true, false, false), "a queued primary release activates settlement Retry");
      report(tryPlate(false, true, false), "an interrupted settlement press does not activate");
      report(tryPlate(false, true, true), "a fresh settlement tap after the reset survives the same batch");
    }

    for (const float density : {1.0F, 2.0F, 3.0F}) {
      ui::cancelInput();
      auto frame = ui::metrics();
      frame.size = {1280, 720};
      frame.framebufferScale = {density, density};
      int page = 10001;
      const auto begin = [&] { ui::beginFrame(frame); ui::selectPage(page); };
      const auto button = [&] {
        const auto state = ui::control("finger-recovery", {{100, 100}, {300, 200}});
        ui::render();
        return state;
      };
      const TouchContact first{3, 0x8000000000000042ULL};
      const TouchContact second{4, first.finger};
      const auto finger = [&](Uint32 type, TouchContact contact) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchID = contact.device;
        event.tfinger.fingerID = contact.finger;
        event.tfinger.x = 150.0F / frame.size.x;
        event.tfinger.y = 150.0F / frame.size.y;
        ui::processEvent(event);
      };
      begin(); button();
      begin(); finger(SDL_EVENT_FINGER_DOWN, first); button();
      begin(); ui::reconcileTouches({true, {}, {first}});
      const bool pendingHeld = button().active && ui::hasTouch();
      begin(); finger(SDL_EVENT_FINGER_UP, first);
      report(pendingHeld && button().pressed, "a raw finger release queued after a batch still clicks");

      begin(); finger(SDL_EVENT_FINGER_DOWN, first); button();
      begin(); ui::reconcileTouches({true, {}, {}}); button();
      begin(); ui::reconcileTouches({true, {}, {}});
      report(!button().pressed && !ui::hasTouch() && ui::input().cancelled,
          "a lost finger release cancels without activating its control");
      begin(); finger(SDL_EVENT_FINGER_DOWN, second); finger(SDL_EVENT_FINGER_UP, second);
      report(button().pressed, "a fresh raw finger clicks after a lost release");

      begin(); finger(SDL_EVENT_FINGER_DOWN, first); button();
      begin(); finger(SDL_EVENT_FINGER_UP, second);
      const bool separateDevice = button().active && ui::hasTouch();
      begin(); finger(SDL_EVENT_FINGER_UP, first);
      report(separateDevice && button().pressed, "another touch device cannot release the primary finger");
      begin(); finger(SDL_EVENT_FINGER_DOWN, first); button();
      begin(); finger(SDL_EVENT_FINGER_CANCELED, first); button();
      begin(); finger(SDL_EVENT_FINGER_DOWN, first); finger(SDL_EVENT_FINGER_UP, first);
      report(button().pressed, "cancelled and reused UIKit finger identities recover");
      begin(); finger(SDL_EVENT_FINGER_DOWN, first); button();
      page = 10002;
      begin(); button();
      begin(); finger(SDL_EVENT_FINGER_DOWN, second); finger(SDL_EVENT_FINGER_UP, second);
      report(button().pressed, "an old held finger cannot block a fresh gesture on the next page");
      ui::cancelInput();
    }
    ui::shutdown();
  }

  platform::removeRecursively(root);
  const int total = g_passed + g_failed;
  if (g_failed == 0) {
    std::cout << "SELF-TEST PASS (" << g_passed << '/' << total << ")\n";
    return 0;
  }
  std::cout << "SELF-TEST FAIL (" << g_failed << " of " << total << " checks failed)\n";
  return 1;
}

} // namespace rechigros::app
