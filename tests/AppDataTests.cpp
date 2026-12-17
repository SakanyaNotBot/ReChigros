// Tests for the application-layer data helpers: chart metadata labels, settings
// clamping and replay serialisation. These units are deliberately free of any interface
// or GPU dependency, so they run headless like the rest of the suites.

#include "rechigros/app/BlockTouchFeedback.hpp"
#include "rechigros/app/ChartLibrary.hpp"
#include "rechigros/app/InfoFile.hpp"
#include "rechigros/app/FrameRateCounter.hpp"
#include "rechigros/app/TouchInput.hpp"
#include "rechigros/app/GameplayPresentation.hpp"
#include "rechigros/app/Replay.hpp"
#include "rechigros/app/Settings.hpp"
#include "rechigros/app/SmoothingClock.hpp"
#include "rechigros/game/PlayResult.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <miniz.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "TestScratch.hpp"

namespace {

int g_failures = 0;

void require(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
  }
}

// U+2002 EN SPACE encoded as UTF-8, the separator the difficulty labels use.
constexpr const char* kEnSpace = "\xE2\x80\x82";

bool writeZipArchive(const std::filesystem::path& archive,
    const std::vector<std::pair<std::string, std::string>>& files);
std::string chartJson(const std::string& name, const std::string& level,
    const std::string& background, const std::string& music, bool withMeta = true);

bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

void testDifficultyNormalisation() {
  using rechigros::app::buildDifficultyLabel;
  using rechigros::app::ChartInfo;
  using rechigros::app::normalizeDifficultyText;

  // Runs of ASCII spaces collapse to one separator, and every separator becomes U+2002.
  require(normalizeDifficultyText("IN    Lv.15") == std::string("IN") + kEnSpace + "Lv.15",
      "a run of spaces collapses into one en space");
  require(normalizeDifficultyText("SP Lv.16") == std::string("SP") + kEnSpace + "Lv.16",
      "a single space becomes an en space");
  require(normalizeDifficultyText("  IN  15  ") ==
          std::string(kEnSpace) + "IN" + kEnSpace + "15" + kEnSpace,
      "leading and trailing spaces survive as single en spaces");
  require(normalizeDifficultyText("IN  Lv.15") == normalizeDifficultyText("IN Lv.15"),
      "normalisation is insensitive to the number of spaces");
  require(!contains(normalizeDifficultyText("IN Lv.15"), " "),
      "no ASCII space survives normalisation");
  // A typographic space written by an editor is normalised the same way.
  require(normalizeDifficultyText("IN\xE2\x80\x83Lv.15") == normalizeDifficultyText("IN Lv.15"),
      "an em space normalises like an ASCII space");
  require(normalizeDifficultyText("") .empty(), "empty text stays empty");
  require(normalizeDifficultyText("15") == "15", "text without spaces is unchanged");

  // The default label is "SP Lv.?" with an en space.
  ChartInfo info;
  require(buildDifficultyLabel(info, {}) == std::string("SP") + kEnSpace + "Lv.?",
      "the missing-difficulty label uses an en space");

  // A level string wins over the difficulty chain.
  info.level = "IN  Lv.15";
  require(buildDifficultyLabel(info, {}) == std::string("IN") + kEnSpace + "Lv.15",
      "a declared level is normalised and used as-is");

  // A numeric difficulty gets the prefix inferred from the chart file name.
  ChartInfo difficultyOnly;
  difficultyOnly.difficulty = "15";
  require(buildDifficultyLabel(difficultyOnly, std::filesystem::path("song.IN.json")) ==
          std::string("IN") + kEnSpace + "Lv.15",
      "a numeric difficulty gains the file-name prefix");
  // A label that already names its own level is passed through untouched.
  ChartInfo labelled;
  labelled.difficulty = "IN Lv.15";
  require(buildDifficultyLabel(labelled, std::filesystem::path("song.AT.json")) ==
          std::string("IN") + kEnSpace + "Lv.15",
      "an authored label is not prefixed again");
}

void testIncompleteMetadataNestedArchive() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-import-incomplete");
  std::filesystem::remove_all(root);
  const auto packs = root / "packs";
  std::filesystem::create_directories(packs);
  const auto archive = root / "chart.zip";
  const std::string nested = "chart/";
  require(writeZipArchive(archive,
              {{nested + "info.json", "{\"name\":\"Incomplete Song\",\"level\":\"IN Lv.12\"}"},
                  {nested + "chart.json",
                      chartJson("", "", "", "", false)},
                  {nested + "music.ogg", "OggS music"},
                  {nested + "image.png", "PNG image"}}),
      "a chart archive with minimal metadata is written");

  ChartLibrary library(packs, root / "library.txt");
  const auto imported = library.importZip(archive, false);
  require(imported.imported, "a chart archive with minimal metadata imports");
  require(imported.record.complete(), "minimal metadata still finds chart, music and background");
  require(imported.record.musicFile.filename() == "music.ogg",
      "minimal metadata finds the sibling music track");
  require(imported.record.bgFile.filename() == "image.png",
      "minimal metadata finds the sibling illustration");
  require(imported.record.songName == "Incomplete Song",
      "the metadata name survives the missing references");
  require(imported.record.chartFile.filename() == "chart.json",
      "the nested chart is found by content");
}


void writeText(const std::filesystem::path& path, const std::string& text) {
  std::ofstream output(path, std::ios::binary);
  output << text;
}

// Writes a real deflated archive so the import path is exercised end to end rather than a
// hand-made directory copy.
bool writeZipArchive(const std::filesystem::path& archive,
    const std::vector<std::pair<std::string, std::string>>& files) {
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
  for (const auto& [name, content] : files) {
    if (!mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(),
            MZ_BEST_COMPRESSION)) {
      ok = false;
      break;
    }
  }
  if (!mz_zip_writer_finalize_archive(&zip)) ok = false;
  if (!mz_zip_writer_end(&zip)) ok = false;
  if (std::fclose(file) != 0) ok = false;
  return ok;
}

void testSettingsAspectRatio() {
  using rechigros::app::Settings;
  const auto directory = rechigros::test::scratchDirectory("app-data-settings");

  // A fresh configuration uses the 16:9 stage.
  Settings defaults;
  require(std::abs(defaults.aspectRatio - 16.0F / 9.0F) < 1.0e-6F,
      "the default stage aspect is 16:9");

  // A stored ratio above the allowed range is clamped; zero keeps meaning "follow window".
  const auto clampedPath = directory / "clamped.ini";
  writeText(clampedPath, "aspectRatio=9.5\n");
  Settings clamped;
  require(clamped.load(clampedPath), "a settings file with a ratio loads");
  require(std::abs(clamped.aspectRatio - 5.0F) < 1.0e-6F,
      "an out-of-range aspect ratio is clamped to the top of the range");

  const auto narrowPath = directory / "narrow.ini";
  writeText(narrowPath, "aspectRatio=0.2\n");
  Settings narrow;
  require(narrow.load(narrowPath), "a narrow ratio loads");
  require(std::abs(narrow.aspectRatio - 0.5F) < 1.0e-6F,
      "an out-of-range aspect ratio is clamped to the bottom of the range");

  const auto followPath = directory / "follow.ini";
  writeText(followPath, "aspectRatio=0\n");
  Settings follow;
  require(follow.load(followPath), "a follow-window ratio loads");
  require(follow.aspectRatio == 0.0F, "zero keeps meaning follow the window");

  // A corrupt ratio falls back to the struct default instead of reaching the renderer.
  const auto corruptPath = directory / "corrupt.ini";
  writeText(corruptPath, "aspectRatio=not-a-number\n");
  Settings corrupt;
  require(corrupt.load(corruptPath), "a corrupt ratio file still loads");
  require(std::abs(corrupt.aspectRatio - 16.0F / 9.0F) < 1.0e-6F,
      "a corrupt ratio keeps the 16:9 default");
}

} // namespace

void testReplaySerialisation() {
  using namespace rechigros;
  const auto directory = test::scratchDirectory("app-data-replay");

  // A judgement-entry replay round-trips with its timing statistics intact.
  app::ReplayData recorded;
  recorded.meta.chartId = "chart-1";
  recorded.meta.songName = "Song";
  recorded.meta.difficulty = "IN 15";
  recorded.meta.score = 987654;
  recorded.meta.accuracy = 96.5;
  recorded.meta.maxCombo = 42;
  recorded.meta.totalNotes = 50;
  recorded.meta.perfect = 40;
  recorded.meta.good = 6;
  recorded.meta.bad = 2;
  recorded.meta.miss = 2;
  recorded.meta.timestampMs = 1700000000123LL;
  recorded.meta.musicSpeed = 1.25F;
  recorded.meta.challenge = true;
  game::ReplayJudgement tap;
  tap.type = game::ReplayJudgement::Type::Tap;
  tap.noteIndex = 3;
  tap.judgement = 0;
  tap.timeSec = 1.25;
  recorded.judgements.push_back(tap);
  game::ReplayJudgement press;
  press.type = game::ReplayJudgement::Type::HoldPress;
  press.noteIndex = 4;
  press.judgement = 1;
  press.timeSec = 2.0;
  recorded.judgements.push_back(press);
  game::ReplayJudgement release;
  release.type = game::ReplayJudgement::Type::HoldRelease;
  release.noteIndex = 4;
  release.judgement = 1;
  release.timeSec = 3.5;
  recorded.judgements.push_back(release);

  const auto replayPath = directory / "judgements.json";
  require(app::writeReplayFile(replayPath, recorded), "a judgement replay file is written");
  const auto loaded = app::readReplayFile(replayPath);
  require(loaded.has_value(), "a written judgement replay reads back");
  if (loaded) {
    require(loaded->usesJudgementModel(), "the written replay uses the judgement model");
    require(loaded->judgements.size() == 3, "every judgement entry survives the round trip");
    require(loaded->entries.empty(), "a judgement replay carries no touch samples");
    require(loaded->meta.score == recorded.meta.score, "the replay keeps its score");
    require(loaded->meta.musicSpeed == 1.25F, "the replay keeps its recorded music speed");
    require(loaded->meta.challenge, "the replay keeps its recorded challenge flag");
    require(loaded->meta.timestampMs == recorded.meta.timestampMs,
        "the replay keeps its timestamp");
    if (loaded->judgements.size() == 3) {
      require(loaded->judgements[0].type == game::ReplayJudgement::Type::Tap
              && loaded->judgements[0].noteIndex == 3
              && loaded->judgements[0].judgement == 0,
          "the first judgement entry keeps type, note index and judgement");
      require(loaded->judgements[1].type == game::ReplayJudgement::Type::HoldPress,
          "a hold press entry keeps its type");
      require(loaded->judgements[2].type == game::ReplayJudgement::Type::HoldRelease
              && loaded->judgements[2].timeSec == 3.5,
          "a hold release entry keeps its time");
    }
  }

  // A legacy touch-sample file still reads, and keeps its legacy model. This is also the
  // shape the tolerant importer writes.
  app::ReplayData legacy;
  legacy.version = 1;
  app::ReplayTouchEvent down;
  down.kind = app::ReplayTouchEvent::Kind::Down;
  down.x = 0.25F;
  down.y = 0.75F;
  down.timeSec = 0.5;
  legacy.entries.push_back(down);
  legacy.meta.score = 1234;
  const auto legacyPath = directory / "touch-samples.json";
  require(app::writeReplayFile(legacyPath, legacy), "a legacy replay file is written");
  const auto legacyLoaded = app::readReplayFile(legacyPath);
  require(legacyLoaded.has_value(), "a legacy replay reads back");
  if (legacyLoaded) {
    require(!legacyLoaded->usesJudgementModel(), "the legacy file keeps the touch model");
    require(legacyLoaded->entries.size() == 1 && legacyLoaded->judgements.empty(),
        "the legacy file keeps its touch samples");
    require(legacyLoaded->meta.score == 1234, "the legacy file keeps its metadata");
  }

  // A file in the short spelling (v/meta/entries with t/ni/j/ts) is accepted.
  writeText(directory / "short-spelling.json",
      R"({"v":1,"meta":{"score":1000000,"accuracy":100.0,"goodEarly":2,"goodLate":1,
"stdDevMs":3.5,"judgementOffsetBins":[0,1,0]},"entries":[{"t":1,"ni":0,"j":0,"ts":0.75}]})");
  const auto shortSpelling = app::readReplayFile(directory / "short-spelling.json");
  require(shortSpelling.has_value(), "a short-spelled replay reads");
  if (shortSpelling) {
    require(shortSpelling->usesJudgementModel(), "short-spelling entries are judgement entries");
    require(shortSpelling->judgements.size() == 1 && shortSpelling->judgements[0].noteIndex == 0,
        "short-spelling entry fields are bound");
    require(shortSpelling->meta.goodEarly == 2 && shortSpelling->meta.goodLate == 1,
        "short-spelling timing metadata is bound");
    require(shortSpelling->meta.hasJudgementOffsetBins, "short-spelling offset bins are bound");
  }

  // Recording a result fills in the timing statistics the settlement screen needs.
  app::ReplayData resultData;
  game::PlayResult result;
  result.score = 500000;
  result.goodEarly = 3;
  result.goodLate = 4;
  result.stdDevMs = 12.5;
  result.judgementOffsetBins[5] = 7;
  app::applyResultToReplayMeta(resultData, result);
  require(resultData.meta.goodEarly == 3 && resultData.meta.goodLate == 4,
      "the result's early/late split reaches the replay metadata");
  require(std::abs(resultData.meta.stdDevMs - 12.5) < 1.0e-9,
      "the result's standard deviation reaches the replay metadata");
  require(resultData.meta.hasJudgementOffsetBins
          && resultData.meta.judgementOffsetBins[5] == 7,
      "the result's offset histogram reaches the replay metadata");
}

void testReplayPlaybackResultMerge() {
  using namespace rechigros;
  app::ReplayMeta meta;
  meta.score = 900000;
  meta.accuracy = 95.0;
  meta.maxCombo = 100;
  meta.totalNotes = 120;
  meta.perfect = 110;
  meta.good = 8;
  meta.bad = 1;
  meta.miss = 1;
  meta.goodEarly = 5;
  meta.goodLate = 3;
  meta.stdDevMs = 9.5;

  // An empty live histogram falls back to the saved one.
  meta.judgementOffsetBins = {0, 0, 6, 0};
  meta.hasJudgementOffsetBins = true;
  game::PlayResult liveEmpty;
  liveEmpty.score = 999999;
  const auto saved = app::mergeReplayPlaybackResult(meta, liveEmpty);
  require(saved.score == 900000, "recorded statistics win over the live run");
  require(saved.judgementOffsetBins[2] == 6, "the saved histogram is used when live is empty");

  // A live histogram replaces the saved one; the recorded statistics still win.
  game::PlayResult live;
  live.judgementOffsetBins[0] = 4;
  const auto merged = app::mergeReplayPlaybackResult(meta, live);
  require(merged.judgementOffsetBins[0] == 4 && merged.judgementOffsetBins[2] == 0,
      "a live histogram replaces the saved bins");
  require(merged.score == 900000 && merged.goodEarly == 5,
      "the live histogram does not change the recorded statistics");

  // No saved histogram and no live data leaves an empty histogram, not a mismatch.
  app::ReplayMeta withoutBins;
  withoutBins.score = 1;
  const auto empty = app::mergeReplayPlaybackResult(withoutBins, game::PlayResult{});
  require(empty.score == 1, "a replay without a saved histogram keeps its statistics");
}

namespace {

// A minimal official-format chart with a META block; the chart detector keys on the
// judge-line list plus the format version.
std::string chartJson(const std::string& name, const std::string& level,
    const std::string& background, const std::string& music, bool withMeta) {
  std::ostringstream out;
  out << R"({"formatVersion":3,"offset":0,)";
  if (withMeta) {
    out << R"("META":{"songName":")" << name << R"(","level":")" << level
        << R"(","background":")" << background << R"(","music":")" << music << R"("},)";
  }
  out << R"("judgeLineList":[{"bpm":120.0,"notesAbove":[],"notesBelow":[],
"speedEvents":[{"startTime":0,"endTime":100000.0,"value":1.0,"endValue":1.0}],
"judgeLineMoveEvents":[],"judgeLineRotateEvents":[],"judgeLineDisappearEvents":[]}]})";
  return out.str();
}

void requireEqual(const std::string& actual, const std::string& expected, const char* what) {
  require(actual == expected, std::string(what) + " (got '" + actual + "')");
}

// The metadata reader's field set, alias table and value coercions: the key/value formats
// (yml/yaml/txt/csv) use the narrower alias table, the JSON document uses the wider one,
// and typed fields accept the same scalar forms in either.
void testInfoFileFormats() {
  using namespace rechigros::app;
  const auto directory = rechigros::test::scratchDirectory("app-data-info");
  const std::string en = kEnSpace;

  // Key/value metadata: every alias of the key/value reader.
  writeText(directory / "info.yml",
      "# pack metadata\n"
      "name: YAML Song\n"
      "song: hidden-music.ogg\n"
      "chart: charts/main.json\n"
      "picture: art.png\n"
      "level: IN 15\n"
      "artist: Composer\n"
      "designer: Charter\n"
      "illustrator: Illustrator\n"
      "chart_offset_ms: -120\n"
      "use_attach_ui_fix: 1\n"
      "music_volume: 10\n");
  const auto yaml = readInfoFile(directory / "info.yml");
  requireEqual(yaml.name, "YAML Song", "yml name alias");
  requireEqual(yaml.music, "hidden-music.ogg", "yml song alias for music");
  requireEqual(yaml.chart, "charts/main.json", "yml chart");
  requireEqual(yaml.illustration, "art.png", "yml picture alias for illustration");
  requireEqual(yaml.level, std::string("IN") + en + "15", "yml level is normalised");
  requireEqual(yaml.composer, "Composer", "yml artist alias for composer");
  requireEqual(yaml.charter, "Charter", "yml designer alias for charter");
  requireEqual(yaml.illustrator, "Illustrator", "yml illustrator");
  require(yaml.hasChartOffset && yaml.chartOffsetMs == -120, "yml offset alias is read");
  require(yaml.hasUseAttachUiFix && yaml.useAttachUiFix, "yml attach-ui flag is read");
  require(yaml.difficulty.empty(), "an unknown key does not fill difficulty");

  // The key/value reader must not accept the JSON-only aliases: a pack that relies on one
  // has to fall back to content detection.
  writeText(directory / "narrow.yml",
      "title: Title\nsongName: SongName\naudio: a.ogg\nbg: b.png\nchartPath: c.json\n");
  const auto narrow = readInfoFile(directory / "narrow.yml");
  require(narrow.name.empty(), "yml title is not a name alias");
  require(narrow.music.empty(), "yml audio is not a music alias");
  require(narrow.illustration.empty(), "yml bg is not an illustration alias");
  require(narrow.chart.empty(), "yml chartPath is not a chart alias");

  // YAML comments are skipped on any line; the unknown extension parses as YAML.
  writeText(directory / "info.yaml", "# one\n# two\nname: Commented\n");
  requireEqual(readInfoFile(directory / "info.yaml").name, "Commented",
      "yaml comments are skipped");
  writeText(directory / "info.data", "name: Fallback\n");
  requireEqual(readInfoFile(directory / "info.data").name, "Fallback",
      "an unknown extension parses like yaml");

  // Key/value text only treats the first physical line as a possible comment.
  writeText(directory / "info.txt", "name: Text Song\n# composer: Hidden\nmusic: text.ogg\n");
  const auto text = readInfoFile(directory / "info.txt");
  requireEqual(text.name, "Text Song", "txt name");
  requireEqual(text.music, "text.ogg", "txt music");
  require(text.composer.empty(), "txt comment lines are not metadata");
  writeText(directory / "csv-info.csv",
      "name,music,chart,illustration,level\nCSV Song,csv.ogg,csv.json,csv.png,15\n");
  const auto csv = readInfoFile(directory / "csv-info.csv");
  requireEqual(csv.name, "CSV Song", "csv name column");
  requireEqual(csv.music, "csv.ogg", "csv music column");
  requireEqual(csv.chart, "csv.json", "csv chart column");
  requireEqual(csv.illustration, "csv.png", "csv illustration column");
  requireEqual(csv.level, "15", "csv level column");

  // JSON metadata: wider alias table (JSON-only names are accepted here).
  writeText(directory / "info.json",
      R"({"songName":"JSON Song","Chart":"json-chart.json","audio":"json.ogg",
"Image":"json.png","Level":"AT 16","Artist":"JComposer","Designer":"JCharter",
"Illustrator":"JIllustrator","chart_offset_ms":12.9,"use_attach_ui_fix":1})");
  const auto json = readInfoFile(directory / "info.json");
  requireEqual(json.name, "JSON Song", "json songName alias");
  requireEqual(json.chart, "json-chart.json", "json Chart alias");
  requireEqual(json.music, "json.ogg", "json audio alias");
  requireEqual(json.illustration, "json.png", "json Image alias");
  requireEqual(json.level, std::string("AT") + en + "16", "json level is normalised");
  requireEqual(json.composer, "JComposer", "json Artist alias");
  requireEqual(json.charter, "JCharter", "json Designer alias");
  requireEqual(json.illustrator, "JIllustrator", "json Illustrator alias");
  require(json.hasChartOffset && json.chartOffsetMs == 12,
      "a fractional json offset truncates like the integer reader");
  require(json.hasUseAttachUiFix && json.useAttachUiFix, "a numeric attach-ui flag is true");

  // Value nodes become text for string fields, exactly like the string reader.
  writeText(directory / "numeric.json", R"({"name":12345,"composer":true,"illustrator":1.5})");
  const auto numeric = readInfoFile(directory / "numeric.json");
  requireEqual(numeric.name, "12345", "an integer name becomes its decimal text");
  requireEqual(numeric.composer, "true", "a boolean composer becomes true/false text");
  requireEqual(numeric.illustrator, "1.5", "a floating illustrator keeps its plain spelling");

  // Typed fields accept textual forms and fall through to the next alias when unparseable.
  writeText(directory / "typed.json",
      R"({"useAttachUiFix":"false","chartOffsetMs":"bad","offsetMs":-7})");
  const auto typed = readInfoFile(directory / "typed.json");
  require(typed.hasChartOffset && typed.chartOffsetMs == -7,
      "an unparseable offset falls through to the next alias");
  require(typed.hasUseAttachUiFix && !typed.useAttachUiFix, "a textual boolean flag is read");

  // The JSON reader enables unquoted field names.
  writeText(directory / "loose.json", "{name: \"Loose\", music: \"loose.ogg\", level: \"IN 12\"}");
  const auto loose = readInfoFile(directory / "loose.json");
  requireEqual(loose.name, "Loose", "unquoted field names are accepted");
  requireEqual(loose.music, "loose.ogg", "unquoted field names keep the alias table");
  requireEqual(loose.level, std::string("IN") + en + "12", "unquoted level is normalised");

  // Chart-embedded metadata fills the same fields, with the same value coercions.
  writeText(directory / "meta-chart.json",
      chartJson("Meta Song", "15", "bg.png", "meta.ogg"));
  const auto meta = readInfoFromChartFile(directory / "meta-chart.json");
  requireEqual(meta.name, "Meta Song", "chart META songName");
  requireEqual(meta.level, "15", "a numeric chart META level becomes text");
  requireEqual(meta.illustration, "bg.png", "chart META background");
  requireEqual(meta.music, "meta.ogg", "chart META music");

  // The same embedded metadata is read from a .rpe-named chart document.
  writeText(directory / "meta-chart.rpe",
      chartJson("Rpe Song", "16", "bg.png", "rpe.ogg"));
  const auto rpeMeta = readInfoFromChartFile(directory / "meta-chart.rpe");
  requireEqual(rpeMeta.name, "Rpe Song", "a .rpe chart exposes its META name");
  requireEqual(rpeMeta.music, "rpe.ogg", "a .rpe chart exposes its META music");

  // The canonical writer round-trips every field it stores.
  ChartInfo written;
  written.name = "Written";
  written.chart = "c.json";
  written.music = "m.ogg";
  written.illustration = "i.png";
  written.level = "IN 14";
  written.difficulty = "14";
  written.composer = "C";
  written.charter = "Ch";
  written.illustrator = "I";
  written.chartOffsetMs = 33;
  written.hasChartOffset = true;
  require(writeInfoJson(directory / "written.json", written), "canonical metadata is written");
  const auto reread = readInfoFile(directory / "written.json");
  requireEqual(reread.name, "Written", "canonical name round trip");
  requireEqual(reread.chart, "c.json", "canonical chart round trip");
  requireEqual(reread.music, "m.ogg", "canonical music round trip");
  requireEqual(reread.illustration, "i.png", "canonical illustration round trip");
  requireEqual(reread.composer, "C", "canonical composer round trip");
  require(reread.hasChartOffset && reread.chartOffsetMs == 33, "canonical offset round trip");
}

void testChartLibraryPackDetection() {
  using namespace rechigros::app;
  const auto work = rechigros::test::scratchDirectory("app-data-packs");
  const auto packs = work / "packs";
  std::error_code error;
  std::filesystem::create_directories(packs, error);
  const auto makeFile = [&error](const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path(), error);
    writeText(path, content);
  };
  // Nested layout with metadata in the pack root and assets in subdirectories.
  const auto alpha = packs / "alpha";
  makeFile(alpha / "info.yml",
      "name: Alpha\nchart: data/chart.json\nmusic: audio/song.ogg\n"
      "illustration: art/cover.png\nlevel: IN 13\nchart_offset_ms: 42\n");
  makeFile(alpha / "data" / "chart.json",
      chartJson("Alpha", "13", "art/cover.png", "audio/song.ogg"));
  makeFile(alpha / "audio" / "song.ogg", "OggS");
  makeFile(alpha / "art" / "cover.png", "PNG");
  // References that do not match the extracted file names resolve through the fallback
  // scans (the shape a percent-encoded archive produces after extraction).
  const auto beta = packs / "beta";
  makeFile(beta / "info.yml",
      "name: Beta\nchart: song v2.json\nmusic: music v2.ogg\nillustration: cover art.png\n");
  makeFile(beta / "song%20v2.json", chartJson("Beta", "14", "cover%20art.png", "music%20v2.ogg"));
  makeFile(beta / "music%20v2.ogg", "OggS");
  makeFile(beta / "cover%20art.png", "PNG");
  // No metadata file: the chart's own META block supplies the labels.
  const auto gamma = packs / "gamma";
  makeFile(gamma / "beat.json", chartJson("Gamma", "15", "image.png", "theme.ogg"));
  makeFile(gamma / "theme.ogg", "OggS");
  makeFile(gamma / "image.png", "PNG");
  // Missing illustration and music: only complete packs are indexed.
  const auto delta = packs / "delta";
  makeFile(delta / "info.yml", "name: Delta\nchart: delta.json\n");
  makeFile(delta / "delta.json", chartJson("Delta", "12", "", ""));
  const std::string unicodeId = "\xCE\xA7\xCE\xAC\xCF\x81\xCF\x89\xCE\xBD";
  const auto unicode = packs / rechigros::platform::pathFromUtf8(unicodeId);
  makeFile(unicode / "info.yml", "name: " + unicodeId
      + "\nchart: chart.json\nmusic: song.ogg\nillustration: cover.png\n");
  makeFile(unicode / "chart.json", chartJson(unicodeId, "15", "cover.png", "song.ogg"));
  makeFile(unicode / "song.ogg", "OggS");
  makeFile(unicode / "cover.png", "PNG");
  // No info file: the chart META music must outrank a name-based audio guess, so a custom
  // hit sound that sorts first is not mistaken for the song.
  const auto epsilon = packs / "epsilon";
  makeFile(epsilon / "chart.json", chartJson("Epsilon", "13", "image.png", "theme.ogg"));
  makeFile(epsilon / "a-hit.ogg", "OggS");
  makeFile(epsilon / "theme.ogg", "OggS");
  makeFile(epsilon / "image.png", "PNG");
  ChartLibrary library(packs, work / "scores.txt");
  const auto unicodeRecord = library.loadRecord(unicodeId);
  require(unicodeRecord && unicodeRecord->complete() && unicodeRecord->songName == unicodeId,
      "Unicode pack directory names load without an ANSI conversion");
  require(library.findIdForPath(unicode / "chart.json") == unicodeId,
      "a Unicode chart path resolves back to its library ID");
  require(library.findIdForPath(work / "chart.json").empty(),
      "a path outside the packs root cannot resolve to a library ID");
  const auto alphaRecord = library.loadRecord("alpha");
  require(alphaRecord.has_value(), "a nested pack loads");
  if (alphaRecord) {
    requireEqual(alphaRecord->songName, "Alpha", "nested pack name");
    require(alphaRecord->chartOffsetMs == 42, "nested pack offset");
    require(alphaRecord->complete(), "a nested pack with every asset is complete");
    requireEqual(alphaRecord->chartFile.filename().string(), "chart.json",
        "nested pack chart is resolved from the metadata path");
    requireEqual(alphaRecord->musicFile.filename().string(), "song.ogg",
        "nested pack music is resolved from the metadata path");
    requireEqual(alphaRecord->bgFile.filename().string(), "cover.png",
        "nested pack illustration is resolved from the metadata path");
    // The canonical metadata file is written into the pack root with relative paths.
    require(std::filesystem::exists(alpha / "info.json"), "canonical metadata is written");
    std::ifstream canonical(alpha / "info.json", std::ios::binary);
    std::stringstream buffer;
    buffer << canonical.rdbuf();
    const std::string content = buffer.str();
    require(content.find("data/chart.json") != std::string::npos,
        "canonical metadata stores the chart relative to the pack");
  }
  const auto betaRecord = library.loadRecord("beta");
  require(betaRecord.has_value(), "a pack with mismatched references still loads");
  if (betaRecord) {
    requireEqual(betaRecord->chartFile.filename().string(), "song%20v2.json",
        "a mismatched chart path falls back to content detection");
    requireEqual(betaRecord->musicFile.filename().string(), "music%20v2.ogg",
        "a mismatched music path falls back to the audio scan");
    requireEqual(betaRecord->bgFile.filename().string(), "cover%20art.png",
        "a mismatched illustration path falls back to the image scan");
    require(betaRecord->complete(), "the fallback-resolved pack is complete");
  }

  const auto gammaRecord = library.loadRecord("gamma");
  require(gammaRecord.has_value(), "a pack without metadata loads");
  if (gammaRecord) {
    requireEqual(gammaRecord->songName, "Gamma", "the chart META supplies the song name");
    require(std::filesystem::exists(gamma / "info.json"),
        "metadata is materialised for a pack without an info file");
  }

  const auto deltaRecord = library.loadRecord("delta");
  require(deltaRecord.has_value(), "an incomplete pack still yields a record");
  if (deltaRecord) {
    require(!deltaRecord->complete(), "a pack without music/illustration is incomplete");
  }
  const auto epsilonRecord = library.loadRecord("epsilon");
  require(epsilonRecord.has_value(), "a pack with a hit sound and a META music path loads");
  if (epsilonRecord) {
    requireEqual(epsilonRecord->musicFile.filename().string(), "theme.ogg",
        "the chart META music outranks a name-based audio guess");
  }
  const auto& records = library.records(true);
  bool sawDelta = false;
  bool sawAlpha = false;
  for (const auto& record : records) {
    if (record.id == "delta") sawDelta = true;
    if (record.id == "alpha") sawAlpha = true;
  }
  require(!sawDelta, "incomplete packs stay out of the indexed list");
  require(sawAlpha, "complete packs appear in the indexed list");
}

// An imported package has to be installed in the persistent library, not kept in a cache
// directory that the next launch cannot see: a fresh ChartLibrary built on the same data
// root must list the imported chart with its metadata. This is the regression that made an
// imported chart start as a temporary play and never show up in the local list.
void testImportPersistsAcrossReload() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-import-persist");
  // The scratch directory survives between runs; start from a clean library.
  std::filesystem::remove_all(root);
  const auto packs = root / "packs";
  std::filesystem::create_directories(packs);
  const auto archive = root / "Imported Pack.zip";
  const std::string packInfo =
      "name: Persisted Song\n"
      "composer: Persisted Artist\n"
      "charter: Persisted Charter\n"
      "level: IN Lv.13\n"
      "chart: chart.json\n"
      "music: music.ogg\n"
      "illustration: cover.png\n";
  require(writeZipArchive(archive,
              {{"info.yml", packInfo},
                  {"chart.json", chartJson("Persisted Song", "IN Lv.13", "cover.png",
                       "music.ogg")},
                  {"music.ogg", "OggS"},
                  {"cover.png", "PNG"}}),
      "an importable chart archive is written");

  ChartLibrary library(packs, root / "library.txt");
  const auto imported = library.importZip(archive, false);
  require(imported.imported, "a chart package imports into the library");
  const std::string importedId = imported.record.id;
  require(!importedId.empty(), "the imported chart gets a library identifier");

  // (a) The pack lives in the persistent library, not in the cache.
  const auto installedRoot = packs / importedId;
  require(std::filesystem::is_directory(installedRoot),
      "the imported pack is installed under the persistent packs directory");
  require(std::filesystem::exists(installedRoot / "chart.json"),
      "the imported pack carries its chart file");
  require(std::filesystem::exists(installedRoot / "info.json"),
      "the imported pack carries its canonical metadata");
  bool sawTemporaryDirectory = false;
  for (const auto& entry : std::filesystem::directory_iterator(packs)) {
    if (entry.path().extension() == ".tmp") sawTemporaryDirectory = true;
  }
  require(!sawTemporaryDirectory, "the import leaves no temporary pack directory behind");

  // (b) A fresh library over the same data root behaves like an application restart.
  ChartLibrary reopened(packs, root / "library.txt");
  const auto& records = reopened.records(true);
  const ChartRecord* found = nullptr;
  for (const auto& record : records) {
    if (record.id == importedId) found = &record;
  }
  require(found != nullptr, "an imported chart is listed after a restart");
  if (found != nullptr) {
    requireEqual(found->songName, "Persisted Song", "the persisted chart keeps its name");
    requireEqual(found->info.composer, "Persisted Artist",
        "the persisted chart keeps its composer");
    requireEqual(found->info.charter, "Persisted Charter",
        "the persisted chart keeps its charter");
    require(contains(found->difficulty, "IN"), "the persisted chart keeps its level prefix");
    require(contains(found->difficulty, "13"), "the persisted chart keeps its level number");
    require(found->complete(), "the persisted chart is complete and playable");
  }

  // Importing the same archive again is the 本地已存在该谱面 case: the result
  // reports "not imported" and the list keeps a single entry for it.
  const auto duplicate = reopened.importZip(archive, false);
  require(!duplicate.imported && duplicate.record.id == importedId,
      "a duplicate import is detected instead of installing a second copy");
  std::size_t matches = 0;
  for (const auto& record : reopened.records(true)) {
    if (record.id == importedId) ++matches;
  }
  require(matches == 1, "the local list holds the imported chart exactly once");
}

void testLibraryRecoversAfterInvalidate() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-invalidate-ready");
  std::filesystem::remove_all(root);
  const auto packs = root / "packs";
  const auto pack = packs / "one";
  std::filesystem::create_directories(pack);
  writeText(pack / "info.json",
      "{\"name\":\"Ready Song\",\"level\":\"IN Lv.1\",\"chart\":\"chart.json\","
      "\"music\":\"music.ogg\",\"illustration\":\"cover.png\"}");
  writeText(pack / "chart.json", chartJson("", "", "", "", false));
  writeText(pack / "music.ogg", "OggS");
  writeText(pack / "cover.png", "PNG");

  ChartLibrary library(packs, root / "library.txt");
  require(library.records().size() == 1, "the one-pack library indexes before invalidation");
  require(library.remove({"one"}), "the pack is removed from the library");
  bool ready = false;
  for (int attempt = 0; attempt < 200; ++attempt) {
    if (library.ready()) { ready = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(ready, "deleting a pack starts a rebuild instead of scanning forever");
  require(library.records().empty(), "the rebuilt index drops the deleted pack");
  require(library.ready(), "a removal updates the ready index without a metadata rescan");
}

void testLibraryScoreUpdatesAndWarmUpLifetime() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-score-index");
  std::filesystem::remove_all(root);
  const auto packs = root / "packs";
  for (const char* id : {"one", "two"}) {
    const auto pack = packs / id;
    std::filesystem::create_directories(pack);
    writeText(pack / "info.json", std::string("{\"name\":\"") + id
        + "\",\"level\":\"IN Lv.1\",\"chart\":\"chart.json\","
          "\"music\":\"music.ogg\",\"illustration\":\"cover.png\"}");
    writeText(pack / "chart.json", chartJson("", "", "", "", false));
    writeText(pack / "music.ogg", "OggS");
    writeText(pack / "cover.png", "PNG");
  }
  ChartLibrary library(packs, root / "library.txt");
  require(library.records().size() == 2, "score-update library holds both packs");
  // A score write only changes score data. An external metadata edit is observed when the
  // caller explicitly asks for a new metadata index.
  ChartInfo changed = readInfoFile(packs / "one" / "info.json");
  changed.name = "External Rename";
  require(writeInfoJson(packs / "one" / "info.json", changed), "external metadata edit is written");
  rechigros::game::PlayResult best;
  best.score = 912345;
  best.accuracy = 0.9876;
  library.recordResult("one", 2000, &best);
  const auto record = library.find("one");
  require(library.ready() && record && record->songName == "one"
          && record->bestScore == 912345 && record->bestAcc == 9876,
      "a score update preserves indexed metadata and updates its score");
  library.recordResult("two", 3000, nullptr);
  require(library.records().front().id == "two", "play time reorders cached records");
  ChartLibrary reopened(packs, root / "library.txt");
  const auto persisted = reopened.find("one");
  require(persisted && persisted->songName == "External Rename"
          && persisted->bestScore == 912345 && persisted->lastPlayedAtMs == 2000,
      "a fresh index reads metadata and the combined persisted score");
  library.invalidate();
  const auto refreshed = library.find("one");
  require(refreshed && refreshed->songName == "External Rename",
      "explicit invalidation observes an external metadata change");
  {
    ChartLibrary warming(packs, root / "library.txt");
    warming.warmUpAsync();
    warming.invalidate();
    require(warming.records().size() == 2, "an invalidated warm-up yields a complete fresh index");
  }
  {
    ChartLibrary shortLived(packs, root / "library.txt");
    shortLived.warmUpAsync();
  }
  require(std::filesystem::exists(packs / "one" / "info.json"),
      "destroying a warming library safely collects its scan");
}

void testNestedArchiveImport() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-import-nested");
  std::filesystem::remove_all(root);
  const auto packs = root / "packs";
  std::filesystem::create_directories(packs);
  const auto archive = root / "Wrapped Pack.zip";
  const std::string nested = "Wrapped Pack/";
  require(writeZipArchive(archive,
              {{nested + "info.yml",
                   "name: Wrapped Song\n"
                   "level: IN Lv.12\n"
                   "chart: chart.json\n"
                   "music: music.ogg\n"
                   "illustration: cover.png\n"},
                  {nested + "chart.json",
                      chartJson("Wrapped Song", "IN Lv.12", "cover.png", "music.ogg")},
                  {nested + "music.ogg", "OggS"},
                  {nested + "cover.png", "PNG"}}),
      "a wrapped archive is written");

  ChartLibrary library(packs, root / "library.txt");
  const auto imported = library.importZip(archive, false);
  require(imported.imported, "a chart archive with one top-level folder imports");
  require(imported.record.complete(), "the wrapped chart has every required file");
  require(imported.record.chartFile.filename() == "chart.json",
      "the wrapped chart keeps its chart document");
  require(imported.record.musicFile.filename() == "music.ogg",
      "the wrapped chart keeps its music track");
  require(imported.record.bgFile.filename() == "cover.png",
      "the wrapped chart keeps its illustration");
  const auto installed = packs / imported.record.id;
  require(std::filesystem::exists(installed / "chart.json"),
      "the wrapper folder is folded into the installed pack root");
  require(!std::filesystem::is_directory(installed / "Wrapped Pack"),
      "the installed pack keeps no redundant wrapper folder");

  const auto unicodeArchive = root / "Unicode.zip";
  const std::string wrapper = "感谢日特辑/";
  const std::string folder = wrapper + "楽曲データ/";
  const std::string chartName = "谱面.json";
  const std::string musicName = "音楽.ogg";
  const std::string imageName = "背景.png";
  const std::string musicBytes = "OggS music payload";
  const std::string imageBytes = "PNG image payload";
  const std::string chartBytes = chartJson("Unicode Song", "SP Lv.15", imageName, musicName);
  require(writeZipArchive(unicodeArchive,
              {{wrapper, ""}, {folder, ""},
                  {folder + "info.yml", "name: Unicode Song\nlevel: SP Lv.15\nchart: " + chartName
                   + "\nmusic: " + musicName + "\nillustration: " + imageName + "\n"},
                  {folder + chartName, chartBytes}, {folder + musicName, musicBytes},
                  {folder + imageName, imageBytes}}),
      "a UTF-8 archive with multiple non-ASCII wrapper levels is written");
  const auto unicode = library.importZip(unicodeArchive, true);
  require(unicode.imported, "a UTF-8 nested archive imports with every required resource");
  require(unicode.record.info.chart == chartName && unicode.record.info.music == musicName
          && unicode.record.info.illustration == imageName,
      "the installed metadata keeps UTF-8 resource references");
  require(unicode.record.chartFile.filename() == rechigros::platform::pathFromUtf8(chartName)
          && unicode.record.musicFile.filename() == rechigros::platform::pathFromUtf8(musicName)
          && unicode.record.bgFile.filename() == rechigros::platform::pathFromUtf8(imageName),
      "UTF-8 resource paths resolve to the extracted files");
  require(rechigros::platform::readTextFile(unicode.record.chartFile) == chartBytes,
      "the UTF-8 chart payload survives extraction");
  const auto installedMusic = rechigros::platform::readBinaryFile(unicode.record.musicFile);
  require(std::string(installedMusic.begin(), installedMusic.end()) == musicBytes,
      "the UTF-8 music payload survives extraction");
  const auto installedImage = rechigros::platform::readBinaryFile(unicode.record.bgFile);
  require(std::string(installedImage.begin(), installedImage.end()) == imageBytes,
      "the UTF-8 illustration payload survives extraction");
  ChartLibrary reopenedUnicode(packs, root / "library.txt");
  const auto afterRestart = reopenedUnicode.loadRecord(unicode.record.id);
  require(afterRestart && afterRestart->complete()
          && afterRestart->info.chart == chartName && afterRestart->info.music == musicName
          && afterRestart->info.illustration == imageName,
      "the UTF-8 nested archive reloads completely after a restart");
}

// The per-chart play settings persist on their own: a save changes the delay, dialect and
// attach-UI flag without touching the name, difficulty or credits, refreshes the indexed record,
// and survives a fresh index. The local delay is not limited to the global calibration band.
void testLocalSettingsPersistence() {
  using namespace rechigros::app;
  const auto work = rechigros::test::scratchDirectory("app-data-local-settings");
  std::filesystem::remove_all(work);
  const auto packs = work / "packs";
  const auto pack = packs / "local";
  std::filesystem::create_directories(pack);
  writeText(pack / "chart.json", chartJson("Local Song", "IN Lv.14", "cover.png", "music.ogg"));
  writeText(pack / "music.ogg", "OggS");
  writeText(pack / "cover.png", "PNG");
  ChartInfo seed;
  seed.name = "Local Song";
  seed.level = "IN Lv.14";
  seed.composer = "Composer X";
  seed.charter = "Charter Y";
  seed.illustrator = "Illustrator Z";
  seed.chart = "chart.json";
  seed.music = "music.ogg";
  seed.illustration = "cover.png";
  seed.chartOffsetMs = 10;
  seed.hasChartOffset = true;
  require(writeInfoJson(pack / "info.json", seed), "seed metadata is written");

  ChartLibrary library(packs, work / "scores.txt");
  auto record = library.find("local");
  require(record.has_value(), "the local pack is indexed");
  const std::string difficultyBefore = record ? record->difficulty : "";

  require(library.updateLocalSettings("local", 123456, "next", true), "positive large delay saves");
  record = library.find("local");
  require(record && record->chartOffsetMs == 123456, "the indexed delay refreshes in place");
  require(record && record->info.rpeDialect == "next", "the indexed dialect refreshes");
  require(record && record->info.hasUseAttachUiFix && record->info.useAttachUiFix,
      "the attach-UI flag is stored");
  require(record && record->songName == "Local Song" && record->info.composer == "Composer X"
          && record->info.charter == "Charter Y" && record->info.illustrator == "Illustrator Z"
          && record->difficulty == difficultyBefore,
      "saving local settings keeps the name, difficulty and credits");

  ChartLibrary reopened(packs, work / "scores.txt");
  auto persisted = reopened.loadRecord("local");
  require(persisted && persisted->chartOffsetMs == 123456 && persisted->info.rpeDialect == "next"
          && persisted->info.useAttachUiFix,
      "the local settings survive a fresh index");

  require(library.updateLocalSettings("local", -98765, "legacy", false), "negative large delay saves");
  persisted = reopened.loadRecord("local");
  require(persisted && persisted->chartOffsetMs == -98765, "a large negative delay is not clamped");
  require(persisted && persisted->info.rpeDialect == "legacy", "the dialect updates to legacy");
  require(persisted && persisted->info.hasUseAttachUiFix && !persisted->info.useAttachUiFix,
      "the attach-UI flag turns off");

  require(library.updateLocalSettings("local", 0, "", std::nullopt), "delay-only save");
  persisted = reopened.loadRecord("local");
  require(persisted && persisted->chartOffsetMs == 0 && persisted->info.rpeDialect.empty(),
      "a delay-only save resets the delay and the dialect to auto");
  require(persisted && persisted->info.hasUseAttachUiFix && !persisted->info.useAttachUiFix,
      "a disengaged attach-UI optional keeps the stored flag");

  const auto dialectFile = work / "dialect.json";
  writeText(dialectFile, R"({"rpeDialect":"next"})");
  requireEqual(readInfoFile(dialectFile).rpeDialect, "next", "a next dialect is read");
  writeText(dialectFile, R"({"rpeDialect":"legacy"})");
  requireEqual(readInfoFile(dialectFile).rpeDialect, "legacy", "a legacy dialect is read");
  writeText(dialectFile, R"({"rpeDialect":"auto"})");
  require(readInfoFile(dialectFile).rpeDialect.empty(), "an auto dialect resolves to unset");
  writeText(dialectFile, R"({"rpeDialect":"bogus"})");
  require(readInfoFile(dialectFile).rpeDialect.empty(), "an invalid dialect falls back to auto");
}

// The delay editor accepts a complete integer only: a fractional or garbage entry is rejected
// (and reported) rather than silently truncated, and the local range is not the global band.
void testOffsetInputValidation() {
  using namespace rechigros::app;
  int value = 7;
  require(parseChartOffsetMs("123", value) && value == 123, "a plain integer parses");
  require(parseChartOffsetMs("-456", value) && value == -456, "a negative integer parses");
  require(parseChartOffsetMs("+789", value) && value == 789, "a signed positive integer parses");
  require(parseChartOffsetMs("0", value) && value == 0, "zero parses");
  require(parseChartOffsetMs("123456", value) && value == 123456,
      "a large delay is not clamped to the global band");
  require(parseChartOffsetMs("-98765", value) && value == -98765,
      "a large negative delay is not clamped");
  value = 7;
  require(!parseChartOffsetMs("12.3", value) && value == 7,
      "a fractional value is rejected, not truncated");
  require(!parseChartOffsetMs("12abc", value) && value == 7, "trailing garbage is rejected");
  require(!parseChartOffsetMs("", value) && value == 7, "empty input is rejected");
  require(!parseChartOffsetMs("-", value) && value == 7, "a lone sign is rejected");
  require(!parseChartOffsetMs(" 12", value) && value == 7, "leading whitespace is rejected");
  require(!parseChartOffsetMs("99999999999999999999", value) && value == 7,
      "an out-of-range value is rejected");
  require(parseChartOffsetMs("2000000000", value) && value == 2000000000,
      "the limit itself is accepted");
  require(!parseChartOffsetMs("2000000001", value), "beyond the limit is rejected");
}

// A pack that never declared the attach-UI flag keeps it unset through a delay-only save; the
// effective default (on) is a play-time concern, not a stored value. Only an explicit choice
// declares the flag.
void testLocalSettingsAttachDefault() {
  using namespace rechigros::app;
  const auto work = rechigros::test::scratchDirectory("app-data-attach-default");
  std::filesystem::remove_all(work);
  const auto packs = work / "packs";
  const auto pack = packs / "unset";
  std::filesystem::create_directories(pack);
  writeText(pack / "chart.json", chartJson("Unset Song", "HD Lv.8", "cover.png", "music.ogg"));
  writeText(pack / "music.ogg", "OggS");
  writeText(pack / "cover.png", "PNG");
  ChartInfo seed;
  seed.name = "Unset Song";
  seed.chart = "chart.json";
  seed.music = "music.ogg";
  seed.illustration = "cover.png";
  seed.chartOffsetMs = 0;
  seed.hasChartOffset = true;
  require(writeInfoJson(pack / "info.json", seed), "seed without an attach flag is written");
  ChartLibrary library(packs, work / "scores.txt");
  auto record = library.find("unset");
  require(record && !record->info.hasUseAttachUiFix, "the attach flag starts unset");
  require(library.updateLocalSettings("unset", 30, "", std::nullopt), "delay-only save on unset pack");
  record = library.find("unset");
  require(record && record->chartOffsetMs == 30 && !record->info.hasUseAttachUiFix,
      "a delay-only save leaves the attach flag unset");
  ChartLibrary reopened(packs, work / "scores.txt");
  auto persisted = reopened.loadRecord("unset");
  require(persisted && !persisted->info.hasUseAttachUiFix,
      "the attach flag stays unset across a reload");
  require(library.updateLocalSettings("unset", 30, "", false), "an explicit attach choice saves");
  persisted = reopened.loadRecord("unset");
  require(persisted && persisted->info.hasUseAttachUiFix && !persisted->info.useAttachUiFix,
      "an explicit attach choice declares the flag");
}

#ifdef _WIN32
// A transient file hold (the way a real-time scanner or indexer briefly opens a freshly extracted
// file) blocks the wrapper move. The fold must abort without losing the held entry and complete
// once the hold is released. The hold is created explicitly so the case is deterministic.
void testFoldTransientOccupation() {
  using namespace rechigros::app;
  const auto work = rechigros::test::scratchDirectory("app-data-fold-occupation");
  std::filesystem::remove_all(work);
  const auto root = work / "pack";
  const auto wrapper = root / "wrapper";
  const auto inner = wrapper / "inner";
  std::filesystem::create_directories(inner);
  const auto file = inner / "data.txt";
  writeText(file, "payload");

  HANDLE handle = CreateFileW(file.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  require(handle != INVALID_HANDLE_VALUE, "the occupation handle opens");
  if (handle != INVALID_HANDLE_VALUE) {
    ChartLibrary::foldWrapperDirectories(root);
    require(std::filesystem::exists(file), "a blocked fold does not lose the held file");
    require(std::filesystem::exists(wrapper), "the wrapper remains while the move is blocked");
    CloseHandle(handle);
  }
  ChartLibrary::foldWrapperDirectories(root);
  require(std::filesystem::exists(root / "data.txt"), "the fold completes after the hold releases");
  require(!std::filesystem::exists(wrapper), "the wrapper is removed after a successful fold");
}
#endif

void requireNear(float actual, float expected, const char* what) {
  require(std::abs(actual - expected) < 1.0e-4F,
      std::string(what) + " (got " + std::to_string(actual) + ", want " + std::to_string(expected)
          + ")");
}

// Settings behaviour: the field initialisers, the save/load round trip and the
// load-time clamps, plus the reveal -> autoplay coupling.
void testSettingsDefaultsPersistenceAndClamps() {
  using namespace rechigros::app;
  const auto directory = rechigros::test::scratchDirectory("app-data-settings-behaviour");

  // Defaults are the field initialisers of a freshly constructed Settings.
  Settings defaults;
  requireNear(defaults.keyScale, 1.0F, "default key scale");
  requireNear(defaults.backgroundDim, 0.25F, "default background dim");
  requireNear(defaults.aspectRatio, 16.0F / 9.0F, "default stage aspect");
  requireNear(defaults.scrollSpeed, 1.0F, "default scroll speed");
  requireNear(defaults.judgeLineWidth, 1.0F, "default judge line width");
  requireNear(defaults.musicVolume, 1.0F, "default music volume");
  requireNear(defaults.soundEffectVolume, 1.0F, "default sound effect volume");
  requireNear(defaults.musicSpeed, 1.0F, "default music speed");
  require(defaults.audioOffsetMs == 0, "default audio offset");
  require(defaults.hitOffsetIndicatorMode == 0, "default hit offset indicator is disabled");
  require(!defaults.apfcIndicator, "default apfc indicator");
  require(!defaults.judgementDetailDistribution, "default judgement detail distribution");
  require(!defaults.realtimeAccuracy, "default realtime accuracy");
  require(!defaults.scoreJumpEffect, "default score jump effect");
  require(defaults.multiPressHighlight, "default multi press highlight");
  require(!defaults.mirrorX && !defaults.autoplay && !defaults.challengeMode,
      "default play modes");
  require(!defaults.lowResolutionMode && !defaults.antialias && !defaults.showFps,
      "default render toggles");
  require(!defaults.showDebugInfo && !defaults.disableChartShader && !defaults.chartReveal,
      "default debug and chart toggles");
  require(defaults.storyMode, "default story mode");
  require(!defaults.replayEnabled, "default replay recording is off");
  require(defaults.selectedSkin.empty(), "default skin is the built-in one");

  // Every persisted field survives a save/load round trip.
  Settings custom;
  custom.keyScale = 1.23F;
  custom.backgroundDim = 0.4F;
  custom.aspectRatio = 1.5F;
  custom.scrollSpeed = 2.2F;
  custom.judgeLineWidth = 1.7F;
  custom.musicVolume = 3.5F;
  custom.soundEffectVolume = 0.1F;
  custom.musicSpeed = 1.75F;
  custom.audioOffsetMs = -120;
  custom.hitOffsetIndicatorMode = 2;
  custom.apfcIndicator = true;
  custom.judgementDetailDistribution = true;
  custom.realtimeAccuracy = true;
  custom.scoreJumpEffect = true;
  custom.multiPressHighlight = false;
  custom.mirrorX = true;
  custom.autoplay = true;
  custom.challengeMode = true;
  custom.practiceMode = true;
  custom.lowResolutionMode = true;
  custom.antialias = true;
  custom.showFps = true;
  custom.showDebugInfo = true;
  custom.disableChartShader = true;
  custom.chartReveal = true;
  custom.storyMode = false;
  custom.replayEnabled = true;
  custom.selectedSkin = "Skin A";
  require(custom.save(directory / "settings.ini"), "settings are saved");
  Settings loaded;
  require(loaded.load(directory / "settings.ini"), "saved settings load again");
  requireNear(loaded.keyScale, 1.23F, "key scale round trip");
  requireNear(loaded.backgroundDim, 0.4F, "background dim round trip");
  requireNear(loaded.aspectRatio, 1.5F, "stage aspect round trip");
  requireNear(loaded.scrollSpeed, 2.2F, "scroll speed round trip");
  requireNear(loaded.judgeLineWidth, 1.7F, "judge line width round trip");
  requireNear(loaded.musicVolume, 3.5F, "music volume round trip");
  requireNear(loaded.soundEffectVolume, 0.1F, "sound effect volume round trip");
  requireNear(loaded.musicSpeed, 1.75F, "music speed round trip");
  require(loaded.audioOffsetMs == -120, "audio offset round trip");
  require(loaded.hitOffsetIndicatorMode == 2, "hit offset indicator mode round trip");
  require(loaded.apfcIndicator && loaded.judgementDetailDistribution && loaded.realtimeAccuracy
          && loaded.scoreJumpEffect && !loaded.multiPressHighlight,
      "judgement display toggles round trip");
  require(loaded.mirrorX && loaded.autoplay && loaded.challengeMode && loaded.practiceMode,
      "play mode toggles round trip");
  require(loaded.lowResolutionMode && loaded.antialias && loaded.showFps && loaded.showDebugInfo
          && loaded.disableChartShader && loaded.chartReveal,
      "render and debug toggles round trip");
  require(!loaded.storyMode && loaded.replayEnabled, "story and replay toggles round trip");
  require(loaded.selectedSkin == "Skin A", "selected skin round trip");

  // Out-of-range stored values are clamped to the allowed ranges on load.
  const auto write = [&directory](const char* name, const std::string& text) {
    writeText(directory / name, text);
    return directory / name;
  };
  Settings high;
  require(high.load(write("clamp-high.ini",
              "keyScale=5\nscrollSpeed=9\njudgeLineWidth=3\nbackgroundDim=2\nmusicVolume=9\n"
              "soundEffectVolume=9\nmusicSpeed=4\naudioOffsetMs=5000\n"
              "hitOffsetIndicatorMode=7\naspectRatio=12\n")),
      "high clamp file loads");
  requireNear(high.keyScale, 1.5F, "key scale clamps to the top");
  requireNear(high.scrollSpeed, 5.0F, "scroll speed clamps to the top");
  requireNear(high.judgeLineWidth, 2.0F, "judge line width clamps to the top");
  requireNear(high.backgroundDim, 1.0F, "background dim clamps to the top");
  requireNear(high.musicVolume, 5.0F, "music volume clamps to 500 percent");
  requireNear(high.soundEffectVolume, 5.0F, "sound effect volume clamps to 500 percent");
  requireNear(high.musicSpeed, 2.0F, "music speed clamps to the top");
  require(high.audioOffsetMs == 500, "audio offset clamps to the top");
  // The sanitizer maps an out-of-range mode to "disabled" rather than to the nearest valid
  // value, so a stored 7 turns the indicator off instead of into a line mark.
  require(high.hitOffsetIndicatorMode == 0, "out-of-range indicator mode falls back to disabled");
  requireNear(high.aspectRatio, 5.0F, "stage aspect clamps to the top");

  Settings low;
  require(low.load(write("clamp-low.ini",
              "keyScale=0.1\nscrollSpeed=0\njudgeLineWidth=0\nbackgroundDim=-1\n"
              "musicVolume=-2\nsoundEffectVolume=-1\nmusicSpeed=0.1\naudioOffsetMs=-5000\n"
              "hitOffsetIndicatorMode=-3\naspectRatio=-3\n")),
      "low clamp file loads");
  requireNear(low.keyScale, 0.7F, "key scale clamps to the bottom");
  requireNear(low.scrollSpeed, 0.1F, "scroll speed clamps to the bottom");
  requireNear(low.judgeLineWidth, 0.5F, "judge line width clamps to the bottom");
  requireNear(low.backgroundDim, 0.0F, "background dim clamps to the bottom");
  requireNear(low.musicVolume, 0.0F, "music volume clamps to zero");
  requireNear(low.soundEffectVolume, 0.0F, "sound effect volume clamps to zero");
  requireNear(low.musicSpeed, 0.5F, "music speed clamps to the bottom");
  require(low.audioOffsetMs == -500, "audio offset clamps to the bottom");
  require(low.hitOffsetIndicatorMode == 0, "negative indicator mode falls back to disabled");
  requireNear(low.aspectRatio, 0.5F, "stage aspect clamps to the bottom");

  // Zero means "follow the window"; a non-finite stored ratio is repaired to it as well.
  Settings follow;
  require(follow.load(write("aspect-zero.ini", "aspectRatio=0\n")), "zero aspect file loads");
  require(follow.aspectRatio == 0.0F, "zero aspect means follow the window");
  Settings brokenAspect;
  require(brokenAspect.load(write("aspect-nan.ini", "aspectRatio=nan\n")),
      "non-finite aspect file loads");
  require(brokenAspect.aspectRatio == 0.0F, "a non-finite aspect is repaired to follow-window");

  // Revealing the chart detail forces the automatic demonstration on at load time, and both
  // values then persist together.
  Settings reveal;
  require(reveal.load(write("reveal.ini", "chartReveal=1\nautoplay=0\n")), "reveal file loads");
  require(reveal.chartReveal, "reveal is read");
  require(reveal.autoplay, "reveal forces autoplay on load");
  require(reveal.save(directory / "reveal-out.ini"), "reveal pair is saved");
  Settings revealOut;
  require(revealOut.load(directory / "reveal-out.ini"), "reveal pair loads again");
  require(revealOut.chartReveal && revealOut.autoplay, "reveal and autoplay persist together");

  // A missing file reports failure and keeps the constructor defaults.
  Settings missing;
  require(!missing.load(directory / "absent.ini"), "a missing settings file reports failure");
  requireNear(missing.keyScale, 1.0F, "a missing settings file keeps the defaults");
}

// Sidecar discovery for charts played outside the library: only files directly in the
// chart's own directory may be used, so a neighbouring pack's metadata or artwork cannot be
// mistaken for this chart's (the regression that made tests/fixtures/plain.json report the
// skin fixture's info.yml as its metadata).
void testSidecarDiscovery() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-sidecar");
  // The scratch directory survives between runs, so start from a clean tree: this test
  // asserts the absence of sidecars before writing them.
  std::filesystem::remove_all(root);
  const auto chartDirectory = root / "chart";
  std::filesystem::create_directories(chartDirectory);
  writeText(chartDirectory / "plain.json", "{\"formatVersion\":3}");

  // A neighbouring directory that looks like a pack must not supply this chart's sidecars.
  std::filesystem::create_directories(root / "neighbour" / "art");
  writeText(root / "neighbour" / "info.yml",
      "name: Neighbour\nmusic: song.ogg\nillustration: art/cover.png\n");
  writeText(root / "neighbour" / "song.ogg", "OggS");
  writeText(root / "neighbour" / "art" / "cover.png", "PNG");
  require(findSidecarInfoFile(chartDirectory).empty(),
      "a sibling pack's metadata is not this chart's sidecar");
  require(findSidecarMusicFile(chartDirectory).empty(),
      "a sibling pack's audio is not this chart's music");
  require(findSidecarImageFile(chartDirectory).empty(),
      "a sibling pack's artwork is not this chart's illustration");

  // Files nested below the chart directory are not sidecars either.
  std::filesystem::create_directories(chartDirectory / "nested");
  writeText(chartDirectory / "nested" / "info.json", "{\"name\":\"Nested\"}");
  writeText(chartDirectory / "nested" / "song.ogg", "OggS");
  writeText(chartDirectory / "nested" / "cover.png", "PNG");
  require(findSidecarInfoFile(chartDirectory).empty(), "a nested info file is not a sidecar");
  require(findSidecarMusicFile(chartDirectory).empty(), "a nested audio file is not a sidecar");
  require(findSidecarImageFile(chartDirectory).empty(), "a nested image is not a sidecar");

  // Direct files in the chart's own directory are found.
  writeText(chartDirectory / "info.yml", "name: Local\n");
  writeText(chartDirectory / "song.ogg", "OggS");
  writeText(chartDirectory / "cover.png", "PNG");
  require(findSidecarInfoFile(chartDirectory) == chartDirectory / "info.yml",
      "the direct info file is the sidecar");
  require(findSidecarMusicFile(chartDirectory) == chartDirectory / "song.ogg",
      "the direct audio file is the sidecar");
  require(findSidecarImageFile(chartDirectory) == chartDirectory / "cover.png",
      "the direct illustration is the sidecar");

  // Candidates are sorted by path, so the canonical json spelling wins deterministically.
  writeText(chartDirectory / "info.json", "{}");
  require(findSidecarInfoFile(chartDirectory) == chartDirectory / "info.json",
      "info.json sorts before info.yml");
  require(findSidecarInfoFile(root / "missing").empty(), "a missing directory yields no sidecar");
}

// Saved replay rows on the settings page are backed by this store: adding, listing newest
// first and deleting must all work without the interface.
void testReplayStoreRows() {
  using namespace rechigros::app;
  const auto root = rechigros::test::scratchDirectory("app-data-replay-store");
  // The scratch directory survives between runs; start with an empty store so the row
  // counts below are deterministic.
  std::filesystem::remove_all(root / "replays");
  ReplayStore store(root / "replays");

  const auto makeReplay = [](std::int64_t timestamp, const std::string& song, int score) {
    ReplayData data;
    data.meta.chartId = "chart";
    data.meta.songName = song;
    data.meta.difficulty = "IN 15";
    data.meta.score = score;
    data.meta.totalNotes = 1;
    data.meta.timestampMs = timestamp;
    rechigros::game::ReplayJudgement judgement;
    judgement.type = rechigros::game::ReplayJudgement::Type::Tap;
    judgement.noteIndex = 0;
    judgement.judgement = 0;
    judgement.timeSec = 1.0;
    data.judgements.push_back(judgement);
    return data;
  };

  const std::string first = store.save(makeReplay(1700000000000LL, "First Song", 111111));
  require(!first.empty(), "a saved replay gets an identifier");
  const std::string second = store.save(makeReplay(1700000100000LL, "Second Song", 222222));
  require(!second.empty() && second != first, "a second replay gets its own identifier");

  // The same song, the same score and a timestamp inside the duplicate window describe the
  // same play, so a second save is refused rather than adding a copy. Outside the window, or
  // with a different score, it is a different play and must be kept.
  const std::string duplicate =
      store.save(makeReplay(1700000100000LL + 3000, "Second Song", 222222));
  require(duplicate.empty(), "an identical replay is not saved twice");
  const std::string laterLap =
      store.save(makeReplay(1700000100000LL + 60000, "Second Song", 222222));
  require(!laterLap.empty(), "the same score much later is a separate play");
  const std::string betterScore =
      store.save(makeReplay(1700000100000LL + 1000, "Second Song", 999999));
  require(!betterScore.empty(), "a different score is a separate play");
  require(store.remove(laterLap), "the later lap is removed for the count below");
  require(store.remove(betterScore), "the better score is removed for the count below");

  const auto listed = store.list();
  require(listed.size() == 2, "the replay store lists both rows");
  if (listed.size() == 2) {
    require(listed[0].meta.songName == "Second Song", "replay rows list newest first");
    require(listed[0].meta.score == 222222, "a replay row carries its score");
    require(listed[0].meta.difficulty == "IN 15", "a replay row carries its difficulty label");
  }
  const auto found = store.find(first);
  require(found.has_value() && found->meta.songName == "First Song",
      "a replay row is opened by its identifier");

  require(store.remove(first), "the selected replay row is deleted");
  require(!store.find(first).has_value(), "a deleted replay no longer resolves");
  const auto remaining = store.list();
  require(remaining.size() == 1 && remaining[0].id == second,
      "deleting one row keeps the other rows");
  ReplayStore externalWriter(root / "replays");
  const std::string external = externalWriter.save(makeReplay(1700000200000LL, "External Song", 333333));
  require(!external.empty() && store.list().size() == 1,
      "the replay list remains a stable snapshot between refreshes");
  store.invalidate();
  require(store.list().size() == 2 && store.list().front().id == external,
      "an explicit replay refresh observes external additions");
  const auto externallyAdded = makeReplay(1700000300000LL, "External Addition", 444444);
  require(!externalWriter.save(externallyAdded).empty(), "another store adds a replay after the snapshot");
  bool externalDuplicate = false;
  require(store.save(externallyAdded, &externalDuplicate).empty() && externalDuplicate,
      "saving rejects a duplicate added after the display snapshot");
  require(externalWriter.remove(external), "another store removes a cached replay");
  bool deletedDuplicate = false;
  require(!store.save(makeReplay(1700000200000LL, "External Song", 333333), &deletedDuplicate).empty()
          && !deletedDuplicate,
      "saving permits a replay whose cached duplicate was removed externally");
}

// The drawing clock follows the audio stream without copying its reporting steps. These
// tests pin the properties that make that safe: the output never strays more than the
// documented tolerance from the reported position, a steady stream is tracked smoothly, and a
// seek snaps instead of being averaged across.
void testGameplayPresentation() {
  using namespace rechigros;
  game::Chart chart;
  game::Note tap, hold;
  tap.type = game::NOTE_TAP;
  tap.sortedIndex = 0;
  hold.sortedIndex = 1;
  hold.isHold = true;
  chart.allNotesSorted = {&tap, &hold};
  game::JudgementEngine judgement(2);
  app::GameplayPresentation presentation;
  presentation.reset(chart, judgement);
  judgement.setVisualTime(1.0);
  require(judgement.commit(tap, game::JudgementEngine::Judgement::Perfect, 0.0, 1.0),
      "a scheduled judgement commits before its audio is heard");
  presentation.publish(chart, 1.0, judgement, {{0, 0}}, {}, {}, true);
  presentation.advance(0.975);
  require(judgement.combo() == 1 && presentation.judgement().combo() == 0,
      "presentation latency does not change the authoritative judgement or score");
  require(presentation.notes()[0].judgement == -1 && presentation.takeEvents().empty(),
      "a note and its effect stay unjudged before the matching audio position");
  presentation.advance(1.0);
  require(presentation.notes()[0].judgement == 0 && presentation.judgement().combo() == 1
          && presentation.takeEvents().size() == 1,
      "note disappearance, effect and HUD advance together at the heard position");
  require(presentation.takeEvents().empty(), "a presented judgement is consumed only once");
  int visibleMarks = 0;
  for (const auto& mark : presentation.judgement().indicator().marks()) {
    if (!mark.active) continue;
    ++visibleMarks;
    require(game::HitOffsetIndicator::markAge(1.0, mark) == 0.0F,
        "the indicator mark starts at the same presented chart time as the note");
  }
  require(visibleMarks == 1, "the delayed HUD retains the judgement's offset mark");
  hold.clicked = true;
  hold.holdPerfect = true;
  presentation.publish(chart, 1.1, judgement, {}, {{1, 1.1, true}}, {{1, 1.1, true}}, true);
  presentation.advance(1.09);
  require(!presentation.notes()[1].clicked && presentation.takeHeads().empty()
          && presentation.takeBodies().empty(),
      "hold contact and bursts do not precede audible contact");
  presentation.advance(1.1);
  require(presentation.notes()[1].clicked && presentation.notes()[1].holdPerfect
          && presentation.takeHeads().size() == 1 && presentation.takeBodies().size() == 1,
      "hold feedback uses the same presentation boundary");
  presentation.publish(chart, 1.15, judgement, {{0, 0}}, {{1, 1.15, true}}, {{1, 1.15, true}}, true);
  presentation.advance(1.15);
  presentation.publish(chart, 1.2, judgement, {{0, 0}}, {{1, 1.2, true}}, {{1, 1.2, true}}, true);
  tap.judgeResult = -1;
  hold.clicked = false;
  judgement.reset(2);
  presentation.reset(chart, judgement);
  presentation.advance(2.0);
  require(presentation.notes()[0].judgement == -1 && presentation.pendingFrames() == 0
          && presentation.takeEvents().empty() && presentation.takeHeads().empty()
          && presentation.takeBodies().empty() && presentation.judgement().combo() == 0,
      "seeks and restarts discard pending and already-released feedback from the old timeline");
}

void testScheduledPresentationPerNote() {
  using namespace rechigros;
  game::Chart chart;
  game::Note first, second;
  first.type = game::NOTE_TAP;
  first.sortedIndex = 0;
  first.sect = 1.0;
  second.type = game::NOTE_TAP;
  second.sortedIndex = 1;
  second.sect = 1.05;
  chart.allNotesSorted = {&first, &second};
  game::JudgementEngine judgement(2);
  app::GameplayPresentation presentation;
  presentation.reset(chart, judgement);
  require(judgement.commit(first, game::JudgementEngine::Judgement::Perfect, 0.0, 1.0)
          && judgement.commit(second, game::JudgementEngine::Judgement::Perfect, 0.0, 1.05),
      "both notes are judged before either is heard");
  // One publishing frame carries two notes; each is presented at its own time.
  presentation.publish(chart, 1.06, judgement, {{0, 0, 1.0}, {1, 0, 1.05}}, {}, {}, true);
  presentation.advance(1.0);
  require(presentation.notes()[0].judgement == 0 && presentation.notes()[1].judgement == -1
          && presentation.takeEvents().size() == 1,
      "the first note is presented at its own time and the later one waits");
  presentation.advance(1.05);
  require(presentation.notes()[1].judgement == 0 && presentation.takeEvents().size() == 1,
      "the later note is presented at its own time");
  require(presentation.pendingFrames() == 0, "no scheduled frame is left behind");
}

void testImmediateManualFeedback() {
  using namespace rechigros;
  for (const double outputDelay : {0.0, 0.05, 0.12, 0.25, 0.75}) {
    for (const auto result : {game::JudgementEngine::Judgement::Perfect,
             game::JudgementEngine::Judgement::Good, game::JudgementEngine::Judgement::Bad,
             game::JudgementEngine::Judgement::Miss}) {
      game::Chart chart;
      game::Note note;
      note.type = game::NOTE_TAP;
      note.sortedIndex = 0;
      note.sect = 1.0;
      chart.allNotesSorted = {&note};
      game::JudgementEngine judgement(1);
      app::GameplayPresentation view;
      view.reset(chart, judgement);
      const double generated = note.sect;
      const double audible = generated - outputDelay;
      const double manual = view.judgementPlayhead(generated);
      require(audible <= generated && manual == generated,
          "the gameplay clock stays on the generated callback timeline while output catches up");
      require(judgement.calculate(game::NOTE_TAP, std::abs(note.sect - manual))
              == game::JudgementEngine::Judgement::Perfect,
          "the output queue is not treated as a second manual timing offset");
      judgement.setVisualTime(manual);
      judgement.commit(note, result, 0.0, manual);
      view.publish(chart, manual, judgement, {{0, static_cast<int>(result)}}, {}, {}, false);
      require(view.pendingFrames() == 0 && view.notes()[0].judgement == static_cast<int>(result)
              && view.takeEvents().size() == 1,
          "the note and its effect reach the player together");
      require(view.judgement().counts()[static_cast<int>(result)] == 1,
          "the HUD changes with the same boundary");
      require(view.takeEvents().empty(), "manual feedback is not emitted twice");
      game::Note hold;
      hold.type = game::NOTE_HOLD;
      hold.isHold = true;
      hold.sortedIndex = 1;
      chart.allNotesSorted.push_back(&hold);
      view.reset(chart, judgement);
      hold.clicked = hold.holdPerfect = true;
      view.publish(chart, manual, judgement, {}, {{1, manual, true}}, {{1, manual, true}}, false);
      require(view.notes()[1].clicked && view.takeHeads().size() == 1 && view.takeBodies().size() == 1,
          "hold contact and body feedback are released on the same boundary");
    }
  }
}

void testTouchPointer() {
  using namespace rechigros::app;
  const TouchContact first{3, 0x8000000000000042ULL};
  const TouchContact otherDevice{4, first.finger};
  TouchPointer pointer;
  pointer.begin(first);
  require(pointer.accepts(first) && !pointer.accepts(otherDevice),
      "touch identity includes its device and preserves high ID bits");
  TouchSnapshot snapshot{true, {first}, {}};
  require(!pointer.lost(snapshot), "a live primary finger is retained");
  snapshot.live.clear();
  snapshot.pending.push_back(first);
  require(!pointer.lost(snapshot) && !pointer.lost(snapshot),
      "a queued release after the polling sentinel is not cancelled");
  snapshot.pending.clear();
  require(!pointer.lost(snapshot) && pointer.lost(snapshot),
      "a missing release recovers after a complete input batch");
  pointer.reset();
  pointer.begin(otherDevice);
  require(pointer.accepts(otherDevice), "a fresh gesture can claim the recovered pointer");
  snapshot.valid = false;
  require(!pointer.lost(snapshot) && !pointer.lost(snapshot),
      "an unavailable device snapshot does not invent a cancellation");
  pointer.reset();
  require(!pointer.active(), "interruption resets touch ownership");
}

void testBlockTouchFeedback() {
  using rechigros::app::BlockTouchFeedback;
  using Touch = rechigros::game::GameplaySession::BlockedTouch;
  BlockTouchFeedback feedback;
  std::vector<Touch> touches{{-1, 240.0F, 360.0F}};
  require(feedback.update(touches, 1.0).empty(), "a mouse hover starts at zero scale");
  auto points = feedback.update(touches, 1.05);
  require(points.size() == 1 && std::abs(points[0].scale - 0.5F) < 1e-5F,
      "mouse id minus one owns a growing hover disc");
  touches[0].x = 600.0F;
  points = feedback.update(touches, 1.11);
  require(points.size() == 1 && points[0].x == 600.0F && points[0].scale == 1.0F,
      "the held mouse disc follows its pointer and reaches full size");
  touches.clear();
  feedback.update(touches, 1.12);
  points = feedback.update(touches, 1.17);
  require(points.size() == 1 && std::abs(points[0].scale - 0.5F) < 1e-5F &&
          points[0].x == 600.0F,
      "a released mouse disc shrinks at its last position");
  touches.push_back({-1, 700.0F, 300.0F});
  feedback.update(touches, 1.17);
  points = feedback.update(touches, 1.22);
  require(points.size() == 1 && std::abs(points[0].scale - 0.5F) < 1e-5F,
      "a reused pointer id starts a fresh show animation");
  feedback.reset();
  for (int index = 0; index < 12; ++index) touches.push_back({index, 0.0F, 0.0F});
  feedback.update(touches, 2.0);
  require(feedback.update(touches, 2.11).size() == 10,
      "hover allocation stays within its ten-slot capacity");
  feedback.update({}, 2.12);
  touches = {{99, 100.0F, 200.0F}};
  feedback.update(touches, 2.13);
  points = feedback.update(touches, 2.24);
  require(points.size() == 1 && points[0].x == 100.0F && points[0].scale == 1.0F,
      "a fresh press can reuse a slot before its old disc finishes shrinking");
  feedback.reset();
  require(feedback.update({}, 2.2).empty(), "a new run clears all hover discs");
}

void testFrameRateCounter() {
  using rechigros::app::FrameRateCounter;
  for (const double rate : {60.0, 120.0, 240.0}) {
    FrameRateCounter counter;
    for (int frame = 0; frame <= 2400; ++frame) {
      counter.presented(static_cast<double>(frame) / rate);
    }
    require(std::abs(counter.fps() - rate) < 0.01,
        "presentation rate counts real wall time at " + std::to_string(rate));
  }
  FrameRateCounter counter;
  double now = 0.0;
  counter.presented(now);
  for (int frame = 0; frame < 1200; ++frame) {
    now += frame % 3 == 2 ? 0.0125 : 0.00625;
    counter.presented(now);
  }
  require(std::abs(counter.fps() - 120.0F) < 2.0F,
      "short and long presentations do not inflate a 120 Hz counter");
  counter.presented(now);
  counter.presented(std::nan(""));
  require(std::isfinite(counter.fps()) && std::abs(counter.fps() - 120.0F) < 2.0F,
      "zero and non-finite intervals do not add presentations");
  now += 0.2;
  counter.presented(now);
  for (int frame = 0; frame < 240; ++frame) counter.presented(now += 1.0 / 120.0);
  require(std::abs(counter.fps() - 120.0F) < 0.01F,
      "the measured rate recovers after a long frame");
  counter.reset();
  require(counter.fps() == 0.0F, "background/reset drops the previous measurement window");
  now += 30.0;
  counter.presented(now);
  for (int frame = 0; frame < 180; ++frame) counter.presented(now += 1.0 / 120.0);
  require(std::abs(counter.fps() - 120.0F) < 0.01F,
      "foreground time does not include the background gap");
  counter.presented(0.0);
  require(counter.fps() == 0.0F, "a restarted wall clock resets the measurement");
}

void testSmoothingClock() {
  using rechigros::app::SmoothingClock;

  // The first reading is taken as-is; there is no history to correct against.
  {
    SmoothingClock clock;
    const double value = clock.advance(1.0, 0.0, 1.0);
    require(value == 1.0, "the first reading passes through");
    require(clock.valid(), "the clock is valid after the first reading");
  }

  // A stream that reports every frame only needs a tiny correction: the output advances one
  // frame time per frame and stays within a couple of milliseconds of the report.
  {
    SmoothingClock clock;
    clock.reset(0.0, 0.0);
    double previous = 0.0;
    double worst = 0.0;
    for (int frame = 1; frame <= 240; ++frame) {
      const double nowSec = static_cast<double>(frame) / 60.0;
      const double drawn = clock.advance(nowSec, nowSec, 1.0);
      require(drawn + 1.0e-9 >= previous, "the drawing clock never runs backwards");
      worst = std::max(worst, std::abs(drawn - nowSec));
      previous = drawn;
    }
    require(worst <= 0.020, "a per-frame report is tracked within 20 ms");
    require(std::abs(previous - 4.0) < 0.020, "the clock advances at the frame rate");
  }

  // A report every four frames (15 Hz), which is what a stuttering backend produces: the clock
  // keeps moving between reports instead of freezing on the last one, and never steps back.
  {
    SmoothingClock clock;
    clock.reset(0.0, 0.0);
    double totalAdvance = 0.0;
    double previous = 0.0;
    int frames = 0;
    double worstLag = 0.0;
    for (int frame = 1; frame <= 240; ++frame) {
      const double nowSec = static_cast<double>(frame) / 60.0;
      const double reported = std::floor(nowSec * 15.0) / 15.0;
      const double drawn = clock.advance(reported, nowSec, 1.0);
      require(drawn + 1.0e-9 >= previous, "a stepped report never moves the clock back");
      totalAdvance += drawn - previous;
      previous = drawn;
      worstLag = std::max(worstLag, std::abs(drawn - reported));
      ++frames;
    }
    const double meanAdvance = totalAdvance / frames;
    require(std::abs(meanAdvance - 1.0 / 60.0) < 0.002,
        "the drawing clock advances at the frame rate on average");
    require(std::abs(previous - 4.0) < 0.030, "the drawing clock keeps up with the stream");
    require(worstLag <= 0.100, "a stepped report is tracked within one report interval");
  }

  // A late report must not freeze the picture: the clock keeps advancing at a reduced rate
  // until the stream catches up, and the catch-up itself must not step backwards.
  {
    SmoothingClock clock;
    clock.reset(0.0, 0.0);
    double previous = 0.0;
    for (int frame = 1; frame <= 60; ++frame) {
      const double nowSec = static_cast<double>(frame) / 60.0;
      const double drawn = clock.advance(0.6, nowSec, 1.0);
      require(drawn + 1.0e-9 >= previous, "a stalled report does not move the clock back");
      require(drawn >= nowSec * 0.4, "a stalled report still advances the clock");
      previous = drawn;
    }
    for (int frame = 61; frame <= 240; ++frame) {
      const double nowSec = static_cast<double>(frame) / 60.0;
      const double drawn = clock.advance(nowSec, nowSec, 1.0);
      require(drawn + 1.0e-9 >= previous, "the catch-up never steps backwards");
      previous = drawn;
    }
    require(std::abs(previous - 4.0) < 0.030, "the clock re-locks after a stall");
  }

  // Real streams report with small backward jitter around the callback boundary. The drawing
  // clock is a presentation clock, so it must hold through that jitter instead of stepping
  // back: a one-frame regression is exactly the twitch this clock exists to prevent.
  {
    SmoothingClock clock;
    clock.reset(0.0, 0.0);
    double previous = 0.0;
    for (int frame = 1; frame <= 480; ++frame) {
      const double nowSec = static_cast<double>(frame) / 120.0;
      const double drift = std::sin(static_cast<double>(frame) * 0.37) * 0.003;
      const double reported = nowSec * 0.2 + drift;
      const double drawn = clock.advance(reported, nowSec, 0.2);
      require(drawn + 1.0e-9 >= previous, "the drawing clock holds through backward jitter");
      previous = drawn;
    }
    require(std::abs(previous - 0.8) < 0.030, "the drawing clock tracks a jittered stream");
  }

  // A seek backwards past the discontinuity threshold snaps to the new position and drops the
  // history, so the correction does not drag the clock back towards the old one.
  {
    SmoothingClock clock;
    clock.reset(10.0, 0.0);
    for (int frame = 1; frame <= 30; ++frame) {
      (void)clock.advance(10.0, static_cast<double>(frame) / 60.0, 1.0);
    }
    const double afterSeek = clock.advance(2.0, 0.5, 1.0);
    require(std::abs(afterSeek - 2.0) < 1.0e-9, "a backwards seek snaps to the reported position");
  }

  // A playback speed other than one is accounted for in the prediction.
  {
    SmoothingClock clock;
    clock.reset(0.0, 0.0);
    double drawn = 0.0;
    for (int frame = 1; frame <= 60; ++frame) {
      const double nowSec = static_cast<double>(frame) / 60.0;
      // At half speed the stream reports 0.5 s after 1 s of wall time.
      drawn = clock.advance(nowSec * 0.5, nowSec, 0.5);
    }
    require(std::abs(drawn - 0.5) < 0.0100001, "the prediction follows the playback speed");
  }

  // A non-finite reading must not poison the clock.
  {
    SmoothingClock clock;
    clock.reset(3.0, 0.0);
    const double drawn = clock.advance(std::nan(""), 0.016, 1.0);
    require(std::isfinite(drawn), "a non-finite reading is handled");
  }

  // A small forward seek must take effect immediately. The clock's discontinuity detection
  // only fires on a large or backwards jump, so a practice-mode nudge of a fraction of a
  // second would otherwise be treated as normal advance and the drawn position would keep
  // running ahead of where the run actually is. The app resets the clock on every seek; this
  // pins the reset itself.
  {
    SmoothingClock clock;
    clock.reset(5.0, 0.0);
    for (int frame = 1; frame <= 30; ++frame) {
      (void)clock.advance(5.0, static_cast<double>(frame) / 60.0, 1.0);
    }
    clock.reset(5.2, 0.5);
    const double afterSeek = clock.advance(5.2, 0.516, 1.0);
    require(std::abs(afterSeek - 5.2) < 0.0100001,
        "a small forward seek is adopted immediately");
    // The next frames continue from the seek point rather than from the pre-seek position.
    const double next = clock.advance(5.2333, 0.533, 1.0);
    require(next > 5.2 && next < 5.25, "the clock keeps advancing from the seek point");
  }
}
} // namespace

int main() {
  testDifficultyNormalisation();  testSettingsAspectRatio();
  testReplaySerialisation();
  testReplayPlaybackResultMerge();
  testInfoFileFormats();
  testChartLibraryPackDetection();
  testImportPersistsAcrossReload();
  testLibraryRecoversAfterInvalidate();
  testLibraryScoreUpdatesAndWarmUpLifetime();
  testNestedArchiveImport();
  testIncompleteMetadataNestedArchive();
  testLocalSettingsPersistence();
  testOffsetInputValidation();
  testLocalSettingsAttachDefault();
#ifdef _WIN32
  testFoldTransientOccupation();
#endif
  testSettingsDefaultsPersistenceAndClamps();
  testSidecarDiscovery();
  testReplayStoreRows();
  testGameplayPresentation();
  testScheduledPresentationPerNote();
  testImmediateManualFeedback();
  testTouchPointer();
  testBlockTouchFeedback();
  testFrameRateCounter();
  testSmoothingClock();
  if (g_failures != 0) {
    std::cerr << g_failures << " application data test(s) failed\n";
    return 1;
  }
  std::cout << "All ReChigros application data tests passed\n";
  return 0;
}
