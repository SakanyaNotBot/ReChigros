#include "ImportCore.hpp"

#include "rechigros/app/ChartLibrary.hpp"
#include "rechigros/app/InfoFile.hpp"
#include "rechigros/app/Replay.hpp"
#include "rechigros/chart/RpePackage.hpp"
#include "rechigros/platform/Archive.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/asset/ImageCache.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <optional>
#include <system_error>

namespace rechigros::app {
namespace {

using Json = nlohmann::json;

constexpr const char* kChartSuccess = "谱面导入成功";
constexpr const char* kChartExists = "本地已存在该谱面";
constexpr const char* kReplaySuccess = "回放导入成功";
constexpr const char* kSkinSuccess = "皮肤导入成功";

std::string lowerExtension(const std::filesystem::path& path) {
  std::string extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
      [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return extension;
}

std::string lowerFileName(const std::filesystem::path& path) {
  std::string name = platform::pathToUtf8(path.filename());
  std::transform(name.begin(), name.end(), name.begin(),
      [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return name;
}

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// A unique scratch directory under the application cache. Importers always remove it, and
// the counter keeps two imports in one session from sharing state.
std::filesystem::path scratchDirectory(const char* prefix) {
  static unsigned counter = 0;
  std::error_code error;
  const auto root = platform::cacheRoot();
  std::filesystem::create_directories(root, error);
  return root / (std::string(prefix) + "-" + std::to_string(nowMilliseconds()) + "-"
      + std::to_string(++counter));
}

std::string failureMessage(const char* prefix, const std::exception& exception) {
  std::string message(prefix);
  const std::string detail = exception.what();
  if (!detail.empty()) message += detail;
  return message;
}

// ---------------------------------------------------------------------------
// Reference replay documents
// ---------------------------------------------------------------------------

int jsonInt(const Json& node, const char* key, int fallback) {
  const auto iterator = node.find(key);
  return iterator != node.end() && iterator->is_number() ? iterator->get<int>() : fallback;
}

double jsonNumber(const Json& node, const char* key, double fallback) {
  const auto iterator = node.find(key);
  return iterator != node.end() && iterator->is_number() ? iterator->get<double>() : fallback;
}

bool jsonBool(const Json& node, const char* key, bool fallback) {
  const auto iterator = node.find(key);
  return iterator != node.end() && iterator->is_boolean() ? iterator->get<bool>() : fallback;
}

std::string jsonString(const Json& node, const char* key) {
  const auto iterator = node.find(key);
  return iterator != node.end() && iterator->is_string() ? iterator->get<std::string>()
                                                         : std::string{};
}

// Reads a replay document that the store's reader does not understand on its own. The
// reference package stores a judgement-entry document, which the replay reader accepts
// directly, so this fallback only carries the metadata of unusual uploads.
std::optional<ReplayData> parseReferenceReplayDocument(const std::string& content) {
  const Json root = Json::parse(content, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::nullopt;

  const Json* meta = &root;
  const auto metaNode = root.find("meta");
  if (metaNode != root.end() && metaNode->is_object()) meta = &*metaNode;

  const bool hasMeta = meta->is_object()
      && (meta->contains("songName") || meta->contains("score") || meta->contains("accuracy")
          || meta->contains("totalNotes"));
  const auto entriesNode = root.find("entries");
  const bool hasEntries = entriesNode != root.end() && entriesNode->is_array();
  if (!hasMeta && !hasEntries) return std::nullopt;

  ReplayData data;
  ReplayMeta& out = data.meta;
  out.songName = jsonString(*meta, "songName");
  out.difficulty = jsonString(*meta, "difficulty");
  out.chartId = jsonString(*meta, "chartId");
  out.score = jsonInt(*meta, "score", 0);
  out.accuracy = jsonNumber(*meta, "accuracy", 0.0);
  out.maxCombo = jsonInt(*meta, "maxCombo", 0);
  out.totalNotes = jsonInt(*meta, "totalNotes", 0);
  out.perfect = jsonInt(*meta, "perfect", 0);
  out.good = jsonInt(*meta, "good", 0);
  out.bad = jsonInt(*meta, "bad", 0);
  out.miss = jsonInt(*meta, "miss", 0);
  out.timestampMs = static_cast<std::int64_t>(
      jsonNumber(*meta, "timestamp", static_cast<double>(nowMilliseconds())));
  out.autoplay = jsonBool(*meta, "autoplay", false);
  out.challenge = jsonBool(*meta, "challenge", false);
  out.mirrorX = jsonBool(*meta, "mirrorX", false);
  out.practice = jsonBool(*meta, "practice", false);
  out.musicSpeed = static_cast<float>(jsonNumber(*meta, "musicSpeed", 1.0));
  out.scrollSpeed = static_cast<float>(jsonNumber(*meta, "scrollSpeed", 1.0));
  return data;
}

// Finds the replay document inside an extracted replay package. The package stores it
// together with the play resources, so the shallowest match wins.
std::filesystem::path findReplayDocument(const std::filesystem::path& root) {
  std::filesystem::path best;
  std::size_t bestDepth = static_cast<std::size_t>(-1);
  for (const auto& file : platform::listFiles(root)) {
    if (lowerFileName(file) != "replay.json") continue;
    const auto relative = file.lexically_relative(root);
    const auto depth = static_cast<std::size_t>(
        std::distance(relative.begin(), relative.end()));
    if (depth < bestDepth) {
      bestDepth = depth;
      best = file;
    }
  }
  return best;
}

std::optional<ReplayData> loadReplayDocument(const std::filesystem::path& file) {
  if (auto parsed = readReplayFile(file)) return parsed;
  return parseReferenceReplayDocument(platform::readTextFile(file));
}

std::string skinNameFromConfig(const std::string& text, bool isJson) {
  if (isJson) {
    const Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return {};
    return jsonString(root, "name");
  }
  // The YAML-like metadata file is read line by line: only a top-level `name:` entry is
  // used, and simple quote styles are stripped.
  std::size_t cursor = 0;
  while (cursor < text.size()) {
    const auto end = text.find('\n', cursor);
    std::string line = text.substr(cursor, end == std::string::npos ? std::string::npos
                                                                   : end - cursor);
    cursor = end == std::string::npos ? text.size() : end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    std::string key = line.substr(0, colon);
    while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();
    if (key != "name") continue;
    std::string value = line.substr(colon + 1);
    const auto first = value.find_first_not_of(" \t");
    value = first == std::string::npos ? std::string{} : value.substr(first);
    if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"')
                                 || (value.front() == '\'' && value.back() == '\''))) {
      value = value.substr(1, value.size() - 2);
    }
    return value;
  }
  return {};
}

} // namespace

PackageKind classifyPackageArchive(const std::filesystem::path& archive) {
  if (!platform::fileExists(archive)) return PackageKind::Unknown;
  // The replay container uses its own extension, so it is identified before the archive
  // is opened; a corrupt file then reports a replay error instead of a chart error.
  if (lowerExtension(archive) == ".cgrp") return PackageKind::Replay;

  std::vector<platform::ArchiveEntry> entries;
  try {
    entries = platform::listArchive(archive);
  } catch (const std::exception&) {
    return PackageKind::Unknown;
  }
  if (entries.empty()) return PackageKind::Unknown;

  bool hasReplay = false;
  bool hasSkinConfig = false;
  bool hasInfo = false;
  bool hasSkinAsset = false;
  for (const auto& entry : entries) {
    const auto name = lowerFileName(platform::pathFromUtf8(entry.name));
    if (name == "replay.json") {
      hasReplay = true;
    } else if (name == "respack.json" || name == "skin.json") {
      hasSkinConfig = true;
    } else if (name == "info.yml" || name == "info.yaml") {
      hasInfo = true;
    } else if (name == "click.png" || name == "hit_fx.png" || name == "drag.png"
        || name == "flick.png" || name == "hold.png") {
      hasSkinAsset = true;
    }
  }
  if (hasReplay) return PackageKind::Replay;
  // A resource pack has a material table, or the skin metadata beside its note artwork.
  if (hasSkinConfig || (hasInfo && hasSkinAsset)) return PackageKind::Skin;
  return PackageKind::Chart;
}

ImportOutcome importChartPackage(ChartLibrary& library, const std::filesystem::path& archive,
    bool requireComplete) {
  if (!platform::fileExists(archive)) {
    return {false, "处理压缩包失败：文件不存在", {}};
  }
  try {
    const auto result = library.importZip(archive, requireComplete);
    ImportOutcome outcome;
    outcome.imported = result.imported;
    outcome.chartId = result.record.id;
    outcome.message = result.imported ? kChartSuccess : kChartExists;
    return outcome;
  } catch (const std::exception& exception) {
    return {false, failureMessage("处理压缩包失败：", exception), {}};
  }
}

ImportOutcome importChartDirectory(ChartLibrary& library,
    const std::filesystem::path& directory) {
  if (!platform::directoryExists(directory)) {
    return {false, "处理压缩包失败：目录不存在", {}};
  }
  try {
    const auto result = library.importDirectory(directory);
    ImportOutcome outcome;
    outcome.imported = result.imported;
    outcome.chartId = result.record.id;
    outcome.message = result.imported ? kChartSuccess : kChartExists;
    return outcome;
  } catch (const std::exception& exception) {
    return {false, failureMessage("处理压缩包失败：", exception), {}};
  }
}

ImportOutcome importLooseChartFiles(ChartLibrary& library,
    const std::vector<std::filesystem::path>& files) {
  std::vector<std::filesystem::path> charts;
  std::vector<std::filesystem::path> audioTracks;
  std::vector<std::filesystem::path> images;
  for (const auto& file : files) {
    if (!platform::fileExists(file)) continue;
    if (isChartCandidate(file)) {
      charts.push_back(file);
    } else if (isAudioCandidate(file)) {
      audioTracks.push_back(file);
    } else if (isImageCandidate(file)) {
      images.push_back(file);
    }
  }

  // A loose import is a chart document, an audio track and an illustration selected as
  // three independent files. Requiring one of each keeps an accidental extra selection
  // from silently choosing the wrong track or artwork.
  if (charts.empty()) return {false, "请选择谱面文件（.json/.pec/.rpe）", {}};
  if (charts.size() > 1) return {false, "只能选择一个谱面文件", {}};
  if (audioTracks.empty()) return {false, "请选择音频文件", {}};
  if (audioTracks.size() > 1) return {false, "只能选择一个音频文件", {}};
  if (images.empty()) return {false, "请选择背景图片", {}};
  if (images.size() > 1) return {false, "只能选择一张背景图片", {}};

  const auto chartFile = charts.front();
  const auto musicFile = audioTracks.front();
  const auto bgFile = images.front();

  const auto staging = scratchDirectory("loose-chart");
  std::error_code error;
  std::filesystem::create_directories(staging, error);
  if (error) return {false, "处理压缩包失败：无法创建临时目录", {}};

  try {
    for (const auto& relative : chart::collectRpeAssets(chartFile)) {
      const auto target = staging / relative;
      std::filesystem::create_directories(target.parent_path());
      std::filesystem::copy_file(chartFile.parent_path() / relative, target);
    }
  } catch (const std::exception& exception) {
    platform::removeRecursively(staging);
    return {false, failureMessage("收集谱面资源失败：", exception), {}};
  }

  // Role files share the chart directory with authored resources and use a free filename.
  // Metadata chooses the selected audio and illustration explicitly.
  const auto meta = readInfoFromChartFile(chartFile);
  ChartInfo info;
  info.name = meta.name.empty() ? platform::pathToUtf8(musicFile.stem()) : meta.name;
  bool copyFailed = false;
  const auto copy = [&](const std::filesystem::path& source, const char* stem) {
    const auto extension = source.extension().string();
    auto target = staging / (std::string(stem) + extension);
    for (unsigned suffix = 1; std::filesystem::exists(target); ++suffix) {
      target = staging / (std::string(stem) + "-" + std::to_string(suffix) + extension);
    }
    std::error_code copyError;
    std::filesystem::copy_file(source, target, std::filesystem::copy_options::none, copyError);
    if (copyError) copyFailed = true;
    return target;
  };
  const auto chartTarget = copy(chartFile, "chart");
  const auto musicTarget = copy(musicFile, "music");
  const auto bgTarget = copy(bgFile, "background");
  if (copyFailed) {
    platform::removeRecursively(staging);
    return {false, "处理压缩包失败：无法写入临时目录", {}};
  }
  info.chart = platform::pathToUtf8(chartTarget.filename());
  info.music = platform::pathToUtf8(musicTarget.filename());
  info.illustration = platform::pathToUtf8(bgTarget.filename());
  if (!writeInfoJson(staging / "info.json", info)) {
    platform::removeRecursively(staging);
    return {false, "处理压缩包失败：无法写入元数据", {}};
  }

  try {
    const auto result = library.importDirectory(staging);
    platform::removeRecursively(staging);
    ImportOutcome outcome;
    outcome.imported = result.imported;
    outcome.chartId = result.record.id;
    outcome.message = result.imported ? kChartSuccess : kChartExists;
    return outcome;
  } catch (const std::exception& exception) {
    platform::removeRecursively(staging);
    return {false, failureMessage("处理压缩包失败：", exception), {}};
  }
}

ImportOutcome importReplayArchive(const std::filesystem::path& archive, ReplayStore& replays) {
  if (!platform::fileExists(archive)) {
    return {false, "导入回放失败：文件不存在", {}};
  }
  const std::string extension = lowerExtension(archive);
  try {
    std::optional<ReplayData> data;
    if (extension == ".json") {
      data = loadReplayDocument(archive);
    } else {
      const auto staging = scratchDirectory("replay-import");
      std::error_code error;
      std::filesystem::create_directories(staging, error);
      if (error) return {false, "导入回放失败：无法创建临时目录", {}};
      std::filesystem::path document;
      try {
        (void)platform::extractArchive(archive, staging);
        document = findReplayDocument(staging);
      } catch (const std::exception& exception) {
        platform::removeRecursively(staging);
        return {false, failureMessage("导入回放失败：", exception), {}};
      }
      if (document.empty()) {
        platform::removeRecursively(staging);
        return {false, "导入回放失败：回放文件损坏：缺少 replay.json", {}};
      }
      data = loadReplayDocument(document);
      platform::removeRecursively(staging);
    }
    if (!data) {
      return {false, "导入回放失败：回放文件损坏", {}};
    }
    if (data->meta.timestampMs <= 0) data->meta.timestampMs = nowMilliseconds();
    bool duplicate = false;
    const std::string id = replays.save(*data, &duplicate);
    if (duplicate) {
      return {false, "本地已存在该回放", {}, true};
    }
    if (id.empty()) {
      return {false, "导入回放失败：无法创建回放目录", {}};
    }
    return {true, kReplaySuccess, {}};
  } catch (const std::exception& exception) {
    return {false, failureMessage("导入回放失败：", exception), {}};
  }
}

SkinImportOutcome importSkinPackage(const std::filesystem::path& archive,
    const std::filesystem::path& skinsRoot) {
  if (!platform::fileExists(archive)) {
    return {false, "导入皮肤失败：文件不存在", {}};
  }
  try {
    platform::ArchiveReader reader(archive);
    const auto& entries = reader.entries();
    if (entries.empty()) {
      return {false, "导入皮肤失败：压缩包为空或无法解析", {}};
    }

    // Display name: the first skin metadata file found in the package decides it.
    std::string displayName;
    for (const auto& entry : entries) {
      const std::string name = lowerFileName(platform::pathFromUtf8(entry.name));
      if (name != "skin.json" && name != "info.yml" && name != "info.yaml") continue;
      const auto bytes = reader.readEntry(entry.name);
      if (bytes.empty()) continue;
      // Skin metadata may carry the legacy code page; decode it like every other metadata
      // document so the display name is not mojibake.
      const std::string text = platform::decodeLegacyText(
          std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
      displayName = skinNameFromConfig(text, name == "skin.json");
      if (!displayName.empty()) break;
    }
    std::string folderName = platform::sanitiseFileName(
        displayName.empty() ? platform::pathToUtf8(archive.stem()) : displayName);
    if (folderName.empty()) folderName = "skin";
    const auto destination = skinsRoot / platform::pathFromUtf8(folderName);
    platform::removeRecursively(destination);
    std::error_code error;
    std::filesystem::create_directories(destination, error);
    if (error) return {false, "导入皮肤失败：无法创建皮肤目录", {}};

    // The renderer loads the skin from an unpacked, flat directory, so archive paths are
    // reduced to their leaf names the way the reference importer stores them.
    std::size_t written = 0;
    for (const auto& entry : entries) {
      if (!entry.name.empty() && entry.name.back() == '/') continue;
      const auto leaf = platform::sanitiseFileName(platform::pathToUtf8(
          platform::pathFromUtf8(entry.name).filename()));
      if (leaf.empty()) continue;
      const auto bytes = reader.readEntry(entry.name);
      if (bytes.empty()) continue;
      if (!platform::writeBinaryFile(destination / platform::pathFromUtf8(leaf), bytes)) {
        platform::removeRecursively(destination);
        return {false, "导入皮肤失败：无法写入皮肤文件", {}};
      }
      ++written;
    }
    if (written == 0) {
      platform::removeRecursively(destination);
      return {false, "导入皮肤失败：压缩包内没有皮肤文件", {}};
    }
    if (platform::fileExists(destination / "hit_fx.png")) {
      (void)render::asset::prepareImageCache(destination / "hit_fx.png");
    }
    SkinImportOutcome outcome;
    outcome.imported = true;
    outcome.message = kSkinSuccess;
    outcome.skinId = folderName;
    return outcome;
  } catch (const std::exception& exception) {
    return {false, failureMessage("导入皮肤失败：", exception), {}};
  }
}

} // namespace rechigros::app
