// Batch check for the file import flows.
//
// Creates synthetic chart, replay and skin packages in a scratch directory, runs each
// import flow from ImportCore against a temporary library / replay store, and verifies the
// installed state. The application calls the same functions from its import actions, so a
// passing run covers the non-interactive part of every import path.
#include "ImportCore.hpp"

#include "rechigros/app/ChartLibrary.hpp"
#include "rechigros/app/InfoFile.hpp"
#include "rechigros/app/Replay.hpp"
#include "rechigros/chart/ChartLoader.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <miniz.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using rechigros::app::ChartLibrary;
using rechigros::app::ImportOutcome;
using rechigros::app::ReplayStore;
using rechigros::app::SkinImportOutcome;

int g_failures = 0;

void report(bool ok, const std::string& name, const std::string& detail = {}) {
  std::string line = ok ? "PASS  " : "FAIL  ";
  line += name;
  if (!detail.empty()) {
    line += "  [";
    line += detail;
    line += ']';
  }
  std::printf("%s\n", line.c_str());
  if (!ok) ++g_failures;
}

bool writeZip(const std::filesystem::path& archive,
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

const char* kChartJson = R"JSON({
  "formatVersion": 3,
  "offset": 0.0,
  "judgeLineList": [
    {
      "bpm": 120.0,
      "notesAbove": [
        {"type": 1, "time": 32.0, "positionX": 0.0},
        {"type": 1, "time": 64.0, "positionX": 0.2}
      ],
      "notesBelow": []
    }
  ]
}
)JSON";

const char* kInfoYaml =
    "name: Import Check\n"
    "composer: Import Composer\n"
    "charter: Tester\n"
    "level: IN 14\n"
    "chart: chart.json\n"
    "music: music.ogg\n"
    "illustration: cover.png\n";

// The reference replay package stores its judgement entries under the chart's note index;
// this check uses the same document shape.
const char* kReplayJson = R"JSON({
  "v": 1,
  "meta": {
    "songName": "Import Check",
    "difficulty": "IN Lv.14",
    "score": 998877,
    "accuracy": 0.9876,
    "maxCombo": 120,
    "totalNotes": 125,
    "perfect": 120,
    "good": 4,
    "bad": 1,
    "miss": 0,
    "goodEarly": 2,
    "goodLate": 2,
    "stdDevMs": 12.5,
    "timestamp": 1729000000000,
    "mirrorX": false,
    "challenge": true,
    "autoplay": false,
    "practice": false,
    "musicSpeed": 1.0,
    "scrollSpeed": 1.0
  },
  "entries": [
    {"t": 1, "ni": 12, "j": 0, "ts": 1.25}
  ]
}
)JSON";

void checkChartPackage(const std::filesystem::path& root, ChartLibrary& library) {
  const auto archive = root / "chart-pack.zip";
  const bool written = writeZip(archive,
      {{"info.yml", kInfoYaml},
          {"chart.json", kChartJson},
          {"music.ogg", std::string(2048, 'M')},
          {"cover.png", std::string(512, 'C')}});
  report(written, "chart package written", archive.string());
  const ImportOutcome first = rechigros::app::importChartPackage(library, archive);
  report(first.imported, "chart package import", first.message);
  report(first.message == "谱面导入成功", "chart package success message", first.message);
  const ImportOutcome second = rechigros::app::importChartPackage(library, archive);
  report(!second.imported && second.chartId == first.chartId,
      "chart package duplicate deduplicated", second.message);
  report(second.message == "本地已存在该谱面", "chart package duplicate message", second.message);

  // Persistence: the pack lives in the library root, no temporary install directory is
  // left behind, and a fresh library over the same root (the shape of an application
  // restart) still indexes it with its metadata.
  const auto packsRoot = library.packsRoot();
  report(rechigros::platform::fileExists(packsRoot / first.chartId / "info.json"),
      "chart package installed under the persistent packs root", first.chartId);
  bool sawTemporary = false;
  std::error_code error;
  if (std::filesystem::is_directory(packsRoot, error)) {
    for (const auto& entry : std::filesystem::directory_iterator(packsRoot, error)) {
      if (entry.path().extension() == ".tmp") sawTemporary = true;
    }
  }
  report(!sawTemporary, "chart import leaves no temporary pack directory");
  ChartLibrary reopened(packsRoot, library.scoreFile());
  const auto persisted = reopened.find(first.chartId);
  report(persisted.has_value(), "fresh library lists the imported chart (restart)",
      first.chartId);
  if (persisted) {
    report(persisted->songName == "Import Check", "persisted chart name",
        persisted->songName);
    report(persisted->difficulty.find("IN") != std::string::npos, "persisted chart level",
        persisted->difficulty);
    report(persisted->info.composer == "Import Composer", "persisted chart composer",
        persisted->info.composer);
  }
}

void checkLooseFiles(const std::filesystem::path& root, ChartLibrary& library) {
  const auto folder = root / "loose";
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  rechigros::platform::writeTextFile(folder / "loose-chart.json", kChartJson);
  rechigros::platform::writeBinaryFile(folder / "loose-music.ogg",
      std::vector<std::uint8_t>(1024, 'M'));
  rechigros::platform::writeBinaryFile(folder / "loose-cover.png",
      std::vector<std::uint8_t>(256, 'C'));
  const ImportOutcome outcome = rechigros::app::importLooseChartFiles(library,
      {folder / "loose-chart.json", folder / "loose-music.ogg", folder / "loose-cover.png"});
  report(outcome.imported, "loose file import", outcome.message);
  if (outcome.imported) {
    const auto record = library.find(outcome.chartId);
    report(record.has_value(), "loose file pack installed", outcome.chartId);
    if (record) {
      report(record->complete(), "loose file pack complete", record->id);
      report(record->songName == "loose-music", "loose file song name from audio",
          record->songName);
    }
  }
  const ImportOutcome partial = rechigros::app::importLooseChartFiles(library,
      {folder / "loose-chart.json"});
  report(!partial.imported && partial.message == "请选择音频文件",
      "loose file import names the missing audio track", partial.message);
  const ImportOutcome duplicate = rechigros::app::importLooseChartFiles(library,
      {folder / "loose-chart.json", folder / "loose-music.ogg", folder / "loose-cover.png"});
  report(!duplicate.imported && duplicate.chartId == outcome.chartId
          && duplicate.message == "本地已存在该谱面",
      "loose file import deduplicates the same three files", duplicate.message);
}

// Loose import of an RPE chart whose play resources sit beside the chart document: a still and
// a GIF line texture, a note hitsound, a file shader carried by the extra.json sidecar together
// with its @texture/#include companions, and a noise skin directory holding both performance
// channels. The installed pack keeps every referenced resource at its authored relative path,
// leaves unreferenced and out-of-root files behind, and a role file never overwrites a
// same-named resource.
void checkLooseRpeFiles(const std::filesystem::path& root, ChartLibrary& library) {
  namespace fs = std::filesystem;
  const auto chartDir = root / "loose-rpe";
  const auto chartFile = chartDir / "chart.json";
  const auto musicFile = root / "loose-rpe-music.ogg";
  const auto imageFile = root / "loose-rpe-cover.png";

  const auto writeText = [&](const fs::path& path, std::string_view content) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    rechigros::platform::writeTextFile(path, content);
  };
  const auto writeBytes = [&](const fs::path& path, char marker, std::size_t count) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    rechigros::platform::writeBinaryFile(path,
        std::vector<std::uint8_t>(count, static_cast<std::uint8_t>(marker)));
  };
  const auto readBytes = [](const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::string{};
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
  };
  const auto utf8Path = [](std::string_view text) {
    return fs::path(std::u8string(text.begin(), text.end()));
  };

  // The still line texture shares its name with the background role file; distinct bytes make
  // an overwrite of the resource by the role copy visible.
  const std::string backgroundBytes(64, 'X');
  const std::string illustrationBytes(64, 'Y');
  const std::string customShader =
      "#include \"shared.glsl\"\n"
      "uniform sampler2D t; // @texture dep.png\n"
      "void main(){}\n";

  writeText(chartFile, R"JSON({
  "META": {"RPEVersion": 230, "name": "Loose RPE", "level": "IN Lv.14"},
  "BPMList": [{"bpm": 120, "startTime": [0, 0, 1]}],
  "judgeLineList": [
    {"Texture": "background.png", "notes": [
      {"type": 1, "startTime": [0, 0, 1], "endTime": [0, 0, 1], "speed": 1, "positionX": 0, "hitsound": "hit.ogg"},
      {"type": 1, "startTime": [1, 0, 1], "endTime": [1, 0, 1], "speed": 1, "positionX": 0, "hitsound": "../outside.ogg"}
    ]},
    {"Texture": "anim.gif", "isGif": true}
  ],
  "noiseAreaLayers": [{"id": "default", "name": "default", "skin": "skins/myskin"}],
  "blockAreaList": [{"Name": "area", "layerId": "default",
    "bottomLeft": {"x": 0, "y": 0}, "topRight": {"x": 1, "y": 1},
    "appearTime": [0, 0, 1], "disappearTime": [4, 0, 1]}]
})JSON");
  writeText(chartDir / "extra.json", R"JSON({
  "bpm": [{"time": [0, 0, 1], "bpm": 120}],
  "effects": [{"shader": "/shaders/custom.glsl", "start": [0, 0, 1], "end": [4, 0, 1]}]
})JSON");
  writeBytes(chartDir / "background.png", 'X', backgroundBytes.size());
  writeBytes(chartDir / "anim.gif", 'G', 32);
  writeBytes(chartDir / "hit.ogg", 'H', 48);
  writeBytes(chartDir / "unreferenced.png", 'U', 16);
  writeText(chartDir / "shaders" / "custom.glsl", customShader);
  writeText(chartDir / "shaders" / "shared.glsl", "void helper(){}\n");
  writeBytes(chartDir / "shaders" / "dep.png", 'P', 24);
  writeText(chartDir / "skins" / "myskin" / "main.glsl", "void main(){}\n");
  writeText(chartDir / "skins" / "myskin" / "config.json", R"JSON({
  "normal": {"passes": [{"shader": "normal.glsl", "output": "$screen"}]},
  "lowPerformance": {"passes": [{"shader": "low.glsl", "output": "$screen"}]}
})JSON");
  writeText(chartDir / "skins" / "myskin" / "normal.glsl",
      "uniform sampler2D n; // @texture noise.png\nvoid main(){}\n");
  writeText(chartDir / "skins" / "myskin" / "low.glsl", "void main(){}\n");
  writeBytes(chartDir / "skins" / "myskin" / "noise.png", 'N', 20);
  // The second note points at a sibling of the chart root; it exists but must not be collected.
  writeBytes(root / "outside.ogg", 'O', 40);
  writeBytes(musicFile, 'M', 128);
  writeBytes(imageFile, 'Y', illustrationBytes.size());

  const ImportOutcome outcome = rechigros::app::importLooseChartFiles(library,
      {chartFile, musicFile, imageFile});
  report(outcome.imported, "loose RPE import", outcome.message);
  if (!outcome.imported) return;
  const auto record = library.find(outcome.chartId);
  report(record.has_value(), "loose RPE pack installed", outcome.chartId);
  if (!record) return;
  const auto pack = record->rootDir;
  report(record->complete(), "loose RPE pack complete", record->id);

  const auto has = [&](const char* relative) {
    return rechigros::platform::fileExists(pack / relative);
  };
  report(has("background.png"), "loose RPE still texture kept", "background.png");
  report(has("anim.gif"), "loose RPE GIF texture kept", "anim.gif");
  report(has("hit.ogg"), "loose RPE hitsound kept", "hit.ogg");
  report(has("extra.json"), "loose RPE sidecar kept", "extra.json");
  report(has("shaders/custom.glsl"), "loose RPE file shader kept", "shaders/custom.glsl");
  report(has("shaders/shared.glsl"), "loose RPE shader include kept", "shaders/shared.glsl");
  report(has("shaders/dep.png"), "loose RPE shader texture kept", "shaders/dep.png");
  report(has("skins/myskin/main.glsl"), "loose RPE skin main kept", "skins/myskin/main.glsl");
  report(has("skins/myskin/config.json"), "loose RPE skin config kept", "skins/myskin/config.json");
  report(has("skins/myskin/normal.glsl"), "loose RPE skin normal channel kept",
      "skins/myskin/normal.glsl");
  report(has("skins/myskin/low.glsl"), "loose RPE skin low channel kept", "skins/myskin/low.glsl");
  report(has("skins/myskin/noise.png"), "loose RPE skin texture kept", "skins/myskin/noise.png");

  const auto containsName = [&](std::string_view name) {
    for (const auto& file : rechigros::platform::listFiles(pack)) {
      if (rechigros::platform::pathToUtf8(file.filename()) == name) return true;
    }
    return false;
  };
  report(!containsName("unreferenced.png"), "loose RPE unreferenced file left behind");
  report(!containsName("outside.ogg"), "loose RPE out-of-root hitsound left behind");

  // The background role yields its name to the same-named resource rather than overwriting it.
  report(has("chart.json") && has("music.ogg"), "loose RPE role chart and music installed");
  report(readBytes(pack / "background.png") == backgroundBytes,
      "loose RPE same-named resource not overwritten", "background.png");
  const auto info = rechigros::app::readInfoFile(pack / "info.json");
  const auto roleBackground = pack / utf8Path(info.illustration);
  report(info.illustration != "background.png"
          && rechigros::platform::fileExists(roleBackground)
          && readBytes(roleBackground) == illustrationBytes,
      "loose RPE background role uses a unique name", info.illustration);

  // Re-reading the installed pack resolves the media and reads the file shader source.
  const auto chart = rechigros::chart::ChartLoader::loadFromFile(pack / "chart.json", {}, {},
      true, rechigros::game::RpeDialect::Auto, pack);
  report(chart != nullptr, "loose RPE installed chart reloads");
  if (chart) {
    report(chart->judgeLineList.size() == 2, "loose RPE two lines reload");
    if (chart->judgeLineList.size() == 2) {
      const auto& still = *chart->judgeLineList[0];
      const auto& gif = *chart->judgeLineList[1];
      report(fs::exists(utf8Path(still.texture)), "loose RPE still texture resolves on reload",
          still.texture);
      report(fs::exists(utf8Path(gif.texture)) && gif.textureIsGif,
          "loose RPE GIF texture resolves on reload", gif.texture);
      report(!still.notes.empty() && fs::exists(utf8Path(still.notes.front().hitSound)),
          "loose RPE hitsound resolves on reload");
    }
    const auto source = chart->prprShaderSources.find("/shaders/custom.glsl");
    report(source != chart->prprShaderSources.end() && source->second == customShader,
        "loose RPE file shader source readable on reload");
  }

  const ImportOutcome duplicate = rechigros::app::importLooseChartFiles(library,
      {chartFile, musicFile, imageFile});
  report(!duplicate.imported && duplicate.chartId == outcome.chartId
          && duplicate.message == "本地已存在该谱面",
      "loose RPE import deduplicates with its resources", duplicate.message);
}

void checkChartFolder(const std::filesystem::path& root, ChartLibrary& library) {
  const auto folder = root / "pack-folder";
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  rechigros::platform::writeTextFile(folder / "info.yml", kInfoYaml);
  rechigros::platform::writeTextFile(folder / "chart.json", kChartJson);
  rechigros::platform::writeBinaryFile(folder / "music.ogg",
      std::vector<std::uint8_t>(1024, 'M'));
  rechigros::platform::writeBinaryFile(folder / "cover.png",
      std::vector<std::uint8_t>(256, 'C'));
  const ImportOutcome outcome = rechigros::app::importChartDirectory(library, folder);
  report(outcome.imported, "chart folder import", outcome.message);

  // The picker copies a folder to a new temporary path on every selection. The installed
  // pack is identified by its content, so the same folder under another path is a duplicate.
  const auto copied = root / "pack-folder-copy";
  std::filesystem::copy(folder, copied, std::filesystem::copy_options::recursive, error);
  const ImportOutcome duplicate = rechigros::app::importChartDirectory(library, copied);
  report(!duplicate.imported && duplicate.chartId == outcome.chartId
          && duplicate.message == "本地已存在该谱面",
      "chart folder import is independent of its temporary path", duplicate.message);
}

void checkReplay(const std::filesystem::path& root, ReplayStore& replays) {
  const auto archive = root / "replay.cgrp";
  const bool written = writeZip(archive,
      {{"replay.json", kReplayJson},
          {"chart.json", kChartJson},
          {"music.ogg", std::string(1024, 'M')},
          {"cover.png", std::string(256, 'C')}});
  report(written, "replay package written", archive.string());
  const ImportOutcome outcome = rechigros::app::importReplayArchive(archive, replays);
  report(outcome.imported, "replay package import", outcome.message);
  report(outcome.message == "回放导入成功", "replay success message", outcome.message);
  const auto list = replays.list();
  report(list.size() == 1, "replay stored", "count=" + std::to_string(list.size()));
  if (!list.empty()) {
    report(list.front().meta.songName == "Import Check", "replay metadata song name",
        list.front().meta.songName);
    report(list.front().meta.score == 998877, "replay metadata score",
        std::to_string(list.front().meta.score));
    const auto stored = rechigros::app::readReplayFile(list.front().file);
    report(stored.has_value() && stored->judgements.size() == 1,
        "replay judgement entries preserved",
        stored ? std::to_string(stored->judgements.size()) : std::string("unreadable"));
    if (stored && !stored->judgements.empty()) {
      report(stored->judgements.front().noteIndex == 12
              && stored->judgements.front().type == rechigros::game::ReplayJudgement::Type::Tap,
          "replay judgement fields mapped");
    }
  }

  // A plain replay document takes the same path. Shift its timestamp outside the duplicate
  // window so it describes a second play rather than the same recording again.
  const auto plain = root / "plain-replay.json";
  std::string plainJson = kReplayJson;
  const std::string originalTimestamp = "\"timestamp\": 1729000000000";
  const auto timestampAt = plainJson.find(originalTimestamp);
  report(timestampAt != std::string::npos, "plain replay fixture has a timestamp");
  if (timestampAt != std::string::npos) {
    plainJson.replace(timestampAt, originalTimestamp.size(), "\"timestamp\": 1729000060000");
  }
  rechigros::platform::writeTextFile(plain, plainJson);
  const ImportOutcome plainOutcome = rechigros::app::importReplayArchive(plain, replays);
  report(plainOutcome.imported && !plainOutcome.duplicate, "plain replay import",
      plainOutcome.message);
  report(replays.list().size() == 2, "plain replay stored",
      "count=" + std::to_string(replays.list().size()));

  const ImportOutcome plainDuplicate = rechigros::app::importReplayArchive(plain, replays);
  report(!plainDuplicate.imported && plainDuplicate.duplicate
          && plainDuplicate.message == "本地已存在该回放",
      "duplicate plain replay is recognized", plainDuplicate.message);
  report(replays.list().size() == 2, "duplicate plain replay is not stored again",
      "count=" + std::to_string(replays.list().size()));

  // A package without a replay document must be rejected with the reference wording.
  const auto broken = root / "broken.cgrp";
  writeZip(broken, {{"chart.json", kChartJson}});
  const ImportOutcome brokenOutcome = rechigros::app::importReplayArchive(broken, replays);
  report(!brokenOutcome.imported, "replay package without document rejected",
      brokenOutcome.message);
}

void checkSkin(const std::filesystem::path& root, const std::filesystem::path& skinsRoot) {
  const auto archive = root / "skin.zip";
  const bool written = writeZip(archive,
      {{"skin.json", R"JSON({"name": "Import Skin", "hitFxScale": 1.2})JSON"},
          {"respack.json", R"JSON({"hitFx": [8, 2]})JSON"},
          {"note.png", std::string(256, 'N')},
          {"assets/nested-image.png", std::string(128, 'I')}});
  report(written, "skin package written", archive.string());
  const SkinImportOutcome outcome = rechigros::app::importSkinPackage(archive, skinsRoot);
  report(outcome.imported, "skin package import", outcome.message);
  report(outcome.message == "皮肤导入成功", "skin success message", outcome.message);
  report(outcome.skinId == "Import Skin", "skin name from config", outcome.skinId);
  const auto destination = skinsRoot / outcome.skinId;
  report(std::filesystem::is_directory(destination), "skin directory installed",
      destination.string());
  report(rechigros::platform::fileExists(destination / "respack.json"),
      "skin respack installed");
  report(rechigros::platform::fileExists(destination / "nested-image.png"),
      "skin nested asset flattened");
}

void checkClassification(const std::filesystem::path& root) {
  report(rechigros::app::classifyPackageArchive(root / "chart-pack.zip")
          == rechigros::app::PackageKind::Chart,
      "archive classification: chart package");
  report(rechigros::app::classifyPackageArchive(root / "replay.cgrp")
          == rechigros::app::PackageKind::Replay,
      "archive classification: replay package");
  report(rechigros::app::classifyPackageArchive(root / "skin.zip")
          == rechigros::app::PackageKind::Skin,
      "archive classification: skin package");
  report(rechigros::app::classifyPackageArchive(root / "missing.zip")
          == rechigros::app::PackageKind::Unknown,
      "archive classification: unreadable file");
}

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::filesystem::path root;
  if (argc > 1 && argv[1] != nullptr) {
    root = std::filesystem::path(std::string(argv[1]));
  } else {
    std::error_code error;
    root = std::filesystem::current_path(error) / "import-check-data";
  }
  rechigros::platform::removeRecursively(root);
  std::error_code error;
  std::filesystem::create_directories(root, error);
  if (error) {
    std::printf("FAIL  cannot create scratch directory: %s\n", root.string().c_str());
    return 1;
  }

  const auto packs = root / "packs";
  const auto replaysRoot = root / "replays";
  const auto skinsRoot = root / "skins";
  ChartLibrary library(packs, root / "library.txt");
  ReplayStore replays(replaysRoot);

  checkChartPackage(root, library);
  checkLooseFiles(root, library);
  checkLooseRpeFiles(root, library);
  checkChartFolder(root, library);
  checkReplay(root, replays);
  checkSkin(root, skinsRoot);
  checkClassification(root);

  const auto records = library.records(true);
  report(records.size() >= 3, "library holds every imported chart",
      "count=" + std::to_string(records.size()));

  rechigros::platform::removeRecursively(root);
  if (g_failures == 0) {
    std::printf("IMPORT-CHECK PASS\n");
    return 0;
  }
  std::printf("IMPORT-CHECK FAIL (%d checks)\n", g_failures);
  return 1;
}
