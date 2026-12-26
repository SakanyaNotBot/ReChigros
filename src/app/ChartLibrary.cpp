#include "rechigros/app/ChartLibrary.hpp"

#include "rechigros/platform/Archive.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace rechigros::app {
namespace {

std::string toLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
      [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return value;
}

std::string readHead(const std::filesystem::path& file, std::size_t maximum) {
  std::ifstream input(file, std::ios::binary);
  if (!input) return {};
  std::string head(maximum, '\0');
  input.read(head.data(), static_cast<std::streamsize>(head.size()));
  head.resize(static_cast<std::size_t>(input.gcount()));
  return head;
}

// Moves one extracted entry out of a wrapper directory. A freshly written file can be held for
// a moment by another process, which makes the move fail with a transient access/sharing error;
// a few short retries absorb that without abandoning the fold. Only the move is retried, and the
// total wait is bounded so an import never stalls on it.
bool moveChildWithRetry(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::error_code error;
  for (int attempt = 0;; ++attempt) {
    std::filesystem::rename(from, to, error);
    if (!error) return true;
    const bool transient = error == std::errc::permission_denied
        || error == std::errc::device_or_resource_busy;
    if (!transient || attempt >= 3) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

bool foldSingleWrapperDirectory(const std::filesystem::path& root) {
  std::error_code error;
  std::vector<std::filesystem::path> directories;
  bool hasFile = false;
  for (std::filesystem::directory_iterator entry(root, error), end; !error && entry != end;
       entry.increment(error)) {
    if (entry->is_directory(error)) {
      directories.push_back(entry->path());
    } else {
      hasFile = true;
    }
  }
  if (error || hasFile || directories.size() != 1) return false;
  const auto wrapper = directories.front();
  std::vector<std::filesystem::path> children;
  for (std::filesystem::directory_iterator entry(wrapper, error), end; !error && entry != end;
       entry.increment(error)) {
    children.push_back(entry->path());
  }
  if (error || children.empty()) return false;
  for (const auto& child : children) {
    if (std::filesystem::exists(root / child.filename(), error)) return false;
  }
  // Entries are moved one at a time; a move that still fails after its retries leaves the
  // remaining entries inside the wrapper, so nothing is dropped or overwritten.
  for (const auto& child : children) {
    if (!moveChildWithRetry(child, root / child.filename())) return false;
  }
  std::filesystem::remove(wrapper, error);
  return !error;
}

} // namespace

void ChartLibrary::foldWrapperDirectories(const std::filesystem::path& root) {
  for (int depth = 0; depth < 32 && foldSingleWrapperDirectory(root); ++depth) {
  }
}

namespace {

std::string relativize(const std::filesystem::path& base, const std::filesystem::path& file) {
  // Pack assets are usually paths constructed beneath the pack root. Avoid canonicalizing
  // the root and every parent component of each asset just to serialize those paths.
  auto relative = file.lexically_relative(base);
  if (relative.empty() || std::find(relative.begin(), relative.end(), "..") != relative.end()) {
    std::error_code error;
    relative = std::filesystem::relative(file, base, error);
    if (error || relative.empty()) return platform::pathToUtf8(file.filename());
  }
  auto utf8 = platform::pathToUtf8(relative);
  std::replace(utf8.begin(), utf8.end(), '\\', '/');
  return utf8;
}

std::filesystem::path resolveRelative(const std::filesystem::path& root,
    const std::string& relativePath) {
  if (relativePath.empty()) return {};
  std::string cleaned = relativePath;
  while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '\t' ||
                                 cleaned.back() == '\r' || cleaned.back() == '\n')) {
    cleaned.pop_back();
  }
  while (!cleaned.empty() && (cleaned.front() == ' ' || cleaned.front() == '\t' ||
                                 cleaned.front() == '\r' || cleaned.front() == '\n')) {
    cleaned.erase(cleaned.begin());
  }
  if (cleaned.empty()) return {};
  std::replace(cleaned.begin(), cleaned.end(), '\\', '/');
  while (!cleaned.empty() && cleaned.front() == '/') cleaned.erase(cleaned.begin());
  while (cleaned.rfind("./", 0) == 0) cleaned.erase(0, 2);
  if (cleaned.empty()) return {};
  return platform::joinPortable(root, cleaned);
}

std::vector<std::filesystem::path> listRegularFiles(const std::filesystem::path& directory) {
  return platform::listFiles(directory);
}

std::filesystem::path chooseShortestPath(const std::vector<std::filesystem::path>& files) {
  if (files.empty()) return {};
  std::filesystem::path best = files.front();
  for (const auto& file : files) {
    if (platform::pathToUtf8(file).size() < platform::pathToUtf8(best).size()) best = file;
  }
  return best;
}

// Chooses the candidate closest to a preferred directory. The importer returns the
// first file in archive order that lives beside the metadata file and only then falls back to
// the first candidate anywhere; extraction order is not preserved by the platform listing, so
// the stable (sorted) order stands in for it.
std::filesystem::path choosePreferredPath(const std::vector<std::filesystem::path>& files,
    const std::filesystem::path& preferDirectory) {
  if (files.empty()) return {};
  if (!preferDirectory.empty()) {
    for (const auto& file : files) {
      if (file.parent_path() == preferDirectory) return file;
    }
  }
  return files.front();
}

bool looksLikeChartJson(const std::string& head) {
  if (head.empty()) return false;
  const bool judgeLines = head.find("\"judgeLineList\"") != std::string::npos
      || head.find("\"JudgeLineList\"") != std::string::npos;
  if (!judgeLines) return false;
  return head.find("\"formatVersion\"") != std::string::npos
      || head.find("\"BPMList\"") != std::string::npos
      || head.find("\"META\"") != std::string::npos
      || head.find("\"RPEVersion\"") != std::string::npos;
}

bool looksLikeEditorChartText(const std::string& head) {
  if (head.empty()) return false;
  const std::string lowered = toLower(head);
  return lowered.rfind("bp ", 0) == 0 || lowered.find("\nbp ") != std::string::npos
      || lowered.find("\ncv ") != std::string::npos || lowered.find("\ncp ") != std::string::npos
      || lowered.find("\ncm ") != std::string::npos || lowered.find("\nn1 ") != std::string::npos
      || lowered.find("\nn2 ") != std::string::npos || lowered.find("\nn3 ") != std::string::npos
      || lowered.find("\nn4 ") != std::string::npos;
}

bool isLikelyChartFile(const std::filesystem::path& file) {
  if (!platform::fileExists(file)) return false;
  const std::string extension = toLower(file.extension().string());
  if (extension == ".json") return looksLikeChartJson(readHead(file, 64 * 1024));
  if (extension == ".pec" || extension == ".rpe") return true;
  return looksLikeEditorChartText(readHead(file, 32 * 1024));
}

std::filesystem::path findPackChartIn(const std::vector<std::filesystem::path>& files,
    const std::filesystem::path& preferDirectory) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isLikelyChartFile(file)) found.push_back(file);
  }
  return choosePreferredPath(found, preferDirectory);
}

std::filesystem::path findPackChart(const std::filesystem::path& root,
    const std::filesystem::path& preferDirectory) {
  return findPackChartIn(listRegularFiles(root), preferDirectory);
}

std::filesystem::path findPackAudioIn(const std::vector<std::filesystem::path>& files,
    const std::filesystem::path& preferDirectory) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isAudioCandidate(file)) found.push_back(file);
  }
  return choosePreferredPath(found, preferDirectory);
}

std::filesystem::path findPackAudio(const std::filesystem::path& root,
    const std::filesystem::path& preferDirectory) {
  return findPackAudioIn(listRegularFiles(root), preferDirectory);
}

std::filesystem::path findPackImageIn(const std::vector<std::filesystem::path>& files,
    const std::filesystem::path& preferDirectory) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isImageCandidate(file)) found.push_back(file);
  }
  return choosePreferredPath(found, preferDirectory);
}

std::filesystem::path findPackImage(const std::filesystem::path& root,
    const std::filesystem::path& preferDirectory) {
  return findPackImageIn(listRegularFiles(root), preferDirectory);
}


bool isInfoName(const std::string& lowerName) {
  return lowerName == "info.json" || lowerName == "info.yml" || lowerName == "info.yaml"
      || lowerName == "info.txt" || lowerName == "info.csv";
}

template <typename Listing>
std::filesystem::path findInfoFile(const std::filesystem::path& root, const Listing& listing) {
  static constexpr const char* kNames[] = {"info.json", "info.yml", "info.yaml", "info.txt",
      "info.csv"};
  for (const char* name : kNames) {
    const auto candidate = root / name;
    if (platform::fileExists(candidate)) return candidate;
  }
  std::vector<std::filesystem::path> found;
  for (const auto& file : listing()) {
    if (isInfoName(toLower(platform::pathToUtf8(file.filename())))) {
      found.push_back(file);
    }
  }
  return chooseShortestPath(found);
}

std::filesystem::path findChartFileIn(const std::vector<std::filesystem::path>& files) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isChartCandidate(file)) found.push_back(file);
  }
  return chooseShortestPath(found);
}

std::filesystem::path findChartFile(const std::filesystem::path& root) {
  return findChartFileIn(listRegularFiles(root));
}

std::filesystem::path findAudioFileIn(const std::vector<std::filesystem::path>& files) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isAudioCandidate(file)) found.push_back(file);
  }
  return chooseShortestPath(found);
}

std::filesystem::path findAudioFile(const std::filesystem::path& root) {
  return findAudioFileIn(listRegularFiles(root));
}

std::filesystem::path findImageFileIn(const std::vector<std::filesystem::path>& files) {
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (isImageCandidate(file)) found.push_back(file);
  }
  return chooseShortestPath(found);
}

std::filesystem::path findImageFile(const std::filesystem::path& root) {
  return findImageFileIn(listRegularFiles(root));
}

std::filesystem::path findByInfoNameIn(const std::vector<std::filesystem::path>& files,
    const std::string& name, bool (*predicate)(const std::filesystem::path&)) {
  if (name.empty()) return {};
  std::string normalized = name;
  std::replace(normalized.begin(), normalized.end(), '\\', '/');
  const auto slash = normalized.find_last_of('/');
  const std::string fileName = slash == std::string::npos ? normalized : normalized.substr(slash + 1);
  if (fileName.empty()) return {};
  std::vector<std::filesystem::path> found;
  for (const auto& file : files) {
    if (toLower(platform::pathToUtf8(file.filename())) == toLower(fileName) && predicate(file)) {
      found.push_back(file);
    }
  }
  return chooseShortestPath(found);
}

std::filesystem::path findByInfoName(const std::filesystem::path& root, const std::string& name,
    bool (*predicate)(const std::filesystem::path&)) {
  return findByInfoNameIn(listRegularFiles(root), name, predicate);
}

std::int64_t lastModified(const std::filesystem::path& file) {
  std::error_code error;
  const auto time = std::filesystem::last_write_time(file, error);
  if (error) return 0;
  return static_cast<std::int64_t>(time.time_since_epoch().count());
}

std::int64_t recordModifiedAt(const std::filesystem::path& root,
    const std::filesystem::path& chartFile, const std::filesystem::path& musicFile,
    const std::filesystem::path& bgFile, const std::filesystem::path& infoFile) {
  std::int64_t newest = lastModified(root);
  for (const auto& file : {chartFile, musicFile, bgFile, infoFile}) {
    if (file.empty()) continue;
    newest = std::max(newest, lastModified(file));
  }
  return newest;
}

std::string hashFile(const std::filesystem::path& file, std::uint64_t& sizeOut) {
  std::ifstream input(file, std::ios::binary);
  if (!input) throw std::runtime_error("Cannot open package: " + platform::pathToUtf8(file));
  std::uint64_t hash = 1469598103934665603ULL;
  std::uint64_t size = 0;
  std::array<char, 64 * 1024> buffer{};
  while (input) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = static_cast<std::size_t>(input.gcount());
    for (std::size_t index = 0; index < count; ++index) {
      hash ^= static_cast<unsigned char>(buffer[index]);
      hash *= 1099511628211ULL;
    }
    size += count;
  }
  sizeOut = size;
  char text[32];
  std::snprintf(text, sizeof(text), "%016llx%08llx",
      static_cast<unsigned long long>(hash), static_cast<unsigned long long>(size));
  return text;
}

void hashBytes(std::uint64_t& hash, const char* data, std::size_t size) {
  for (std::size_t index = 0; index < size; ++index) {
    hash ^= static_cast<unsigned char>(data[index]);
    hash *= 1099511628211ULL;
  }
}

// The identity of a directory import is its content, not the path it was copied to. A
// picker hands the same folder a fresh temporary name on every selection, and the loose
// file flow always stages through a new directory; both must still recognize an installed
// pack instead of adding a second copy with a different id.
std::string hashDirectory(const std::filesystem::path& directory) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const auto& file : platform::listFiles(directory)) {
    const auto relative = file.lexically_relative(directory);
    const auto generic = relative.generic_u8string();
    hashBytes(hash, reinterpret_cast<const char*>(generic.data()), generic.size());
    const char separator = '\0';
    hashBytes(hash, &separator, 1);

    std::ifstream input(file, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read chart file: " + platform::pathToUtf8(file));
    std::array<char, 64 * 1024> buffer{};
    while (input) {
      input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
      const auto count = static_cast<std::size_t>(input.gcount());
      hashBytes(hash, buffer.data(), count);
    }
  }
  char text[32];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
  return text;
}

struct DetectedPack {
  std::filesystem::path infoFile;
  std::filesystem::path chartFile;
  std::filesystem::path musicFile;
  std::filesystem::path bgFile;
};

DetectedPack detectPack(const std::filesystem::path& root,
    const std::vector<std::filesystem::path>& extracted) {
  DetectedPack pack;
  const auto baseName = [](const std::filesystem::path& file) {
    return toLower(platform::pathToUtf8(file.filename()));
  };

  // First pass: match the conventional file names.
  for (const auto& file : extracted) {
    const std::string name = baseName(file);
    if (pack.infoFile.empty() && isInfoName(name)) pack.infoFile = file;
    if (pack.chartFile.empty()
        && (name == "chart.json" || name == "chart.pec" || name == "chart.rpe")) {
      pack.chartFile = file;
    }
    if (pack.bgFile.empty() && isImageCandidate(file)
        && (name == "image.png" || name == "bg.png" || name.find("image") != std::string::npos
            || name.find("bg") != std::string::npos)) {
      pack.bgFile = file;
    }
    if (pack.musicFile.empty() && isAudioCandidate(file)
        && (name.find("music") != std::string::npos || name.find("song") != std::string::npos)) {
      pack.musicFile = file;
    }
  }

  // Second pass: any file with a matching extension.
  for (const auto& file : extracted) {
    if (pack.musicFile.empty() && isAudioCandidate(file)) pack.musicFile = file;
    if (pack.bgFile.empty() && isImageCandidate(file)) pack.bgFile = file;
    if (pack.infoFile.empty() && isInfoName(baseName(file))) pack.infoFile = file;
  }

  // Third pass: detect the chart from its content. Metadata and replay files are never
  // charts even when their payload looks similar.
  if (pack.chartFile.empty() || !isLikelyChartFile(pack.chartFile)) {
    pack.chartFile.clear();
    for (const auto& file : extracted) {
      const std::string name = baseName(file);
      if (name == "info.json" || name == "extra.json" || name == "respack.json"
          || name == "replay.json") {
        continue;
      }
      if (isLikelyChartFile(file)) {
        pack.chartFile = file;
        break;
      }
    }
  }

  // Resolve the references the metadata file declares; when a declared path does not exist,
  // look for the file by name and then for any matching file beside the metadata file.
  bool infoHasBg = false;
  bool infoHasMusic = false;
  if (!pack.infoFile.empty()) {
    const auto info = readInfoFile(pack.infoFile);
    const auto infoDir = pack.infoFile.parent_path();

    const auto chartFromInfo = resolveRelative(infoDir, info.chart);
    if (!chartFromInfo.empty() && platform::fileExists(chartFromInfo)
        && isLikelyChartFile(chartFromInfo)) {
      pack.chartFile = chartFromInfo;
    } else if (!chartFromInfo.empty() && !platform::fileExists(chartFromInfo)) {
      auto found = findByInfoName(root, info.chart, isLikelyChartFile);
      if (found.empty()) found = findPackChart(root, infoDir);
      if (!found.empty()) pack.chartFile = found;
    }

    const auto musicFromInfo = resolveRelative(infoDir, info.music);
    if (!musicFromInfo.empty() && platform::fileExists(musicFromInfo)) {
      pack.musicFile = musicFromInfo;
      infoHasMusic = true;
    } else if (!musicFromInfo.empty()) {
      auto found = findByInfoName(root, info.music, isAudioCandidate);
      if (found.empty()) found = findPackAudio(root, infoDir);
      if (!found.empty()) {
        pack.musicFile = found;
        infoHasMusic = true;
      }
    }

    const auto bgFromInfo = resolveRelative(infoDir, info.illustration);
    if (!bgFromInfo.empty() && platform::fileExists(bgFromInfo)) {
      pack.bgFile = bgFromInfo;
      infoHasBg = true;
    } else if (!bgFromInfo.empty()) {
      auto found = findByInfoName(root, info.illustration, isImageCandidate);
      if (found.empty()) found = findPackImage(root, infoDir);
      if (!found.empty()) {
        pack.bgFile = found;
        infoHasBg = true;
      }
    }
  }

  // Chart-embedded metadata fills the background (unless the metadata file declared one) and
  // a missing music track.
  if (!pack.chartFile.empty() && isLikelyChartFile(pack.chartFile)) {
    const auto meta = readInfoFromChartFile(pack.chartFile);
    const auto chartDir = pack.chartFile.parent_path();

    if (!infoHasBg) {
      const auto bgFromMeta = resolveRelative(chartDir, meta.illustration);
      if (!bgFromMeta.empty() && platform::fileExists(bgFromMeta)) {
        pack.bgFile = bgFromMeta;
      } else if (!bgFromMeta.empty()) {
        auto found = findByInfoName(root, meta.illustration, isImageCandidate);
        if (found.empty()) found = findPackImage(root, chartDir);
        if (!found.empty()) pack.bgFile = found;
      } else {
        auto found = findPackImage(root, chartDir);
        if (!found.empty()) pack.bgFile = found;
      }
    }

    // The chart's own music reference outranks a name-based guess when the info file did
    // not declare a track, so a custom hit sound is not mistaken for the song.
    if (!infoHasMusic) {
      const auto musicFromMeta = resolveRelative(chartDir, meta.music);
      if (!musicFromMeta.empty() && platform::fileExists(musicFromMeta)) {
        pack.musicFile = musicFromMeta;
      } else if (!musicFromMeta.empty()) {
        auto found = findByInfoName(root, meta.music, isAudioCandidate);
        if (!found.empty()) pack.musicFile = found;
      }
    }
  }

  // Final safety net: scan everything once more, preferring files at the package root.
  if (pack.chartFile.empty() || !isLikelyChartFile(pack.chartFile)) {
    pack.chartFile = findPackChart(root, root);
  }
  if (pack.musicFile.empty() || !platform::fileExists(pack.musicFile)) {
    pack.musicFile = findPackAudio(root, root);
  }
  if (pack.bgFile.empty() || !platform::fileExists(pack.bgFile)) {
    pack.bgFile = findPackImage(root, root);
  }
  return pack;
}

} // namespace

std::string readChartIntroduction(const ChartRecord& record) {
  if (record.rootDir.empty()) return {};
  const auto chartDir = record.chartFile.parent_path();
  // Old indexes may contain an empty intro or the block indicator copied verbatim from YAML.
  const auto read = [](const std::filesystem::path& file) {
    auto intro = readInfoFile(file).intro;
    if (intro.find_first_not_of(" \t\r\n") == std::string::npos || intro == "|" || intro == "|-"
        || intro == "|+" || intro == ">" || intro == ">-" || intro == ">+") return std::string{};
    return intro;
  };
  static constexpr std::array<std::string_view, 5> kNames{
      "info.yml", "info.yaml", "info.json", "info.txt", "info.csv"};
  // The authored YAML can still contain an intro missing from the installed info.json.
  const auto readDirect = [&](std::string_view name) {
    auto intro = read(record.rootDir / name);
    if (intro.empty() && !chartDir.empty() && chartDir != record.rootDir) {
      intro = read(chartDir / name);
    }
    return intro;
  };
  for (const auto name : {kNames[0], kNames[1]}) {
    if (auto intro = readDirect(name); !intro.empty()) return intro;
  }

  // A wrapped pack may keep its original metadata in a sibling directory. Collect only the
  // sidecars from one listing to retain the same format precedence for those files.
  const auto files = listRegularFiles(record.rootDir);
  std::array<std::vector<const std::filesystem::path*>, kNames.size()> nested;
  for (const auto& file : files) {
    const auto name = platform::pathToUtf8(file.filename());
    const auto format = std::find(kNames.begin(), kNames.end(), toLower(name));
    if (format == kNames.end()) continue;
    const auto parent = file.parent_path();
    if (name == *format && (parent == record.rootDir || parent == chartDir)) continue;
    nested[static_cast<std::size_t>(format - kNames.begin())].push_back(&file);
  }
  for (std::size_t index = 0; index < kNames.size(); ++index) {
    if (index >= 2) {
      if (auto intro = readDirect(kNames[index]); !intro.empty()) return intro;
    }
    for (const auto* file : nested[index]) {
      if (auto intro = read(*file); !intro.empty()) return intro;
    }
  }
  return readInfoFromChartFile(record.chartFile).intro;
}

bool ChartRecord::complete() const noexcept {
  return platform::fileExists(chartFile) && platform::fileExists(musicFile)
      && platform::fileExists(bgFile);
}

int ChartRecord::gradeIndex() const noexcept {
  return gradeIndexForScore(bestScore, false);
}

int ChartRecord::bestGradeIndex() const noexcept {
  return bestScore > 0 ? gradeIndexForScore(bestScore, false) : -1;
}

const char* ChartRecord::gradeName() const noexcept {
  static constexpr const char* kNames[] = {"F", "C", "B", "A", "S", "V", "FC", "AP"};
  return kNames[gradeIndexForScore(bestScore, false)];
}

const char* ChartRecord::bestGradeName() const noexcept {
  static constexpr const char* kNames[] = {"F", "C", "B", "A", "S", "V", "FC", "AP"};
  return kNames[gradeIndexForScore(bestScore, false)];
}

std::string formatScore(int score) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%07d", std::clamp(score, 0, 9999999));
  return buffer;
}

std::string formatAccuracy(double percent) {
  const int hundredths = static_cast<int>(std::lround(std::clamp(percent, 0.0, 100.0) * 100.0));
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%d.%02d%%", hundredths / 100, hundredths % 100);
  return buffer;
}

int gradeIndexForScore(int score, bool fullCombo) {
  if (score >= 1000000) return 7;
  if (fullCombo) return 6;
  if (score < 700000) return 0;
  if (score < 820000) return 1;
  if (score < 880000) return 2;
  if (score < 920000) return 3;
  if (score < 960000) return 4;
  return 5;
}

ChartLibrary::ChartLibrary(std::filesystem::path packsRoot, std::filesystem::path scoreFile)
    : packsRoot_(std::move(packsRoot)), scoreFile_(std::move(scoreFile)) {}

ChartLibrary::~ChartLibrary() {
  if (warmUp_.valid()) warmUp_.wait();
}

void ChartLibrary::invalidate() noexcept {
  ++generation_;
  loaded_ = false;
}

void ChartLibrary::rebuildIndex() {
  if (!scoresLoaded_) loadScores();
  std::vector<ChartRecord> records;
  std::error_code error;
  std::filesystem::create_directories(packsRoot_, error);
  if (std::filesystem::is_directory(packsRoot_, error)) {
    for (const auto& entry : std::filesystem::directory_iterator(packsRoot_, error)) {
      if (error) break;
      if (!entry.is_directory(error)) continue;
      const std::string id = platform::pathToUtf8(entry.path().filename());
      if (id.size() > 4 && id.compare(id.size() - 4, 4, ".tmp") == 0) continue;
      auto record = loadRecordInternal(id, true);
      // Discovery has already validated these paths or obtained them from a regular-file listing.
      if (record && !record->chartFile.empty() && !record->musicFile.empty()
          && !record->bgFile.empty()) {
        std::string{}.swap(record->info.intro);
        records.push_back(std::move(*record));
      }
    }
  }
  records_ = std::move(records);
  sortRecords();
  loaded_ = true;
}

void ChartLibrary::warmUpAsync() {
  if (loaded_ || warmUp_.valid()) return;
  warmUpGeneration_ = generation_;
  warmUp_ = std::async(std::launch::async, [packs = packsRoot_, scores = scoreFile_] {
    ChartLibrary index(packs, scores);
    index.rebuildIndex();
    return IndexSnapshot{std::move(index.records_), std::move(index.scores_)};
  });
}

void ChartLibrary::finishWarmUp() {
  if (!warmUp_.valid()) return;
  try {
    IndexSnapshot snapshot = warmUp_.get();
    if (warmUpGeneration_ != generation_) return;
    records_ = std::move(snapshot.records);
    scores_ = std::move(snapshot.scores);
    scoresLoaded_ = true;
    loaded_ = true;
  } catch (...) {
    // A failed asynchronous scan leaves the index available for a synchronous retry.
  }
}

bool ChartLibrary::ready() {
  if (loaded_) return true;
  if (warmUp_.valid()
      && warmUp_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    finishWarmUp();
    if (loaded_) return true;
  }
  warmUpAsync();
  return false;
}

const std::vector<ChartRecord>& ChartLibrary::records(bool force) {
  finishWarmUp();
  if (!loaded_ || force) rebuildIndex();
  return records_;
}

std::optional<ChartRecord> ChartLibrary::find(const std::string& id) {
  const auto& all = records();
  for (const auto& record : all) {
    if (record.id == id) return record;
  }
  return std::nullopt;
}

std::optional<ChartRecord> ChartLibrary::loadRecord(const std::string& id) {
  finishWarmUp();
  if (!scoresLoaded_) loadScores();
  return loadRecordInternal(id);
}

std::string ChartLibrary::findIdForPath(const std::filesystem::path& path) {
  std::error_code error;
  const auto target = std::filesystem::weakly_canonical(path, error);
  if (error) return {};
  const auto root = std::filesystem::weakly_canonical(packsRoot_, error);
  if (error) return {};
  const auto relative = std::filesystem::relative(target, root, error);
  if (error || relative.empty() || *relative.begin() == ".." || *relative.begin() == ".") return {};
  return platform::pathToUtf8(*relative.begin());
}

std::optional<ChartRecord> ChartLibrary::loadRecordInternal(const std::string& id,
    bool knownDirectory) {
  if (id.empty()) return std::nullopt;
  const auto root = packsRoot_ / platform::pathFromUtf8(id);
  std::error_code error;
  if (!knownDirectory && !std::filesystem::is_directory(root, error)) return std::nullopt;

  // The referenced names handle a conventional pack without walking its asset tree. Only a
  // pack whose metadata leaves a reference out pays for one directory listing, and every
  // fallback then reuses that same listing instead of walking the tree once per file kind.
  std::vector<std::filesystem::path> files;
  bool filesListed = false;
  const auto listing = [&]() -> const std::vector<std::filesystem::path>& {
    if (!filesListed) {
      files = listRegularFiles(root);
      filesListed = true;
    }
    return files;
  };

  const auto canonicalInfo = root / "info.json";
  const auto infoFile = findInfoFile(root, listing);
  ChartInfo info = infoFile.empty() ? ChartInfo{} : readInfoFile(infoFile);
  const bool infoDeclaredMusic = !info.music.empty();

  auto chartFile = resolveRelative(root, info.chart);
  if (!chartFile.empty() && !platform::fileExists(chartFile)) chartFile.clear();
  auto musicFile = resolveRelative(root, info.music);
  if (!musicFile.empty() && !platform::fileExists(musicFile)) musicFile.clear();
  auto bgFile = resolveRelative(root, info.illustration);
  if (!bgFile.empty() && !platform::fileExists(bgFile)) bgFile.clear();
  if (chartFile.empty()) chartFile = findByInfoNameIn(listing(), info.chart, isChartCandidate);
  if (musicFile.empty()) musicFile = findByInfoNameIn(listing(), info.music, isAudioCandidate);
  if (bgFile.empty()) bgFile = findByInfoNameIn(listing(), info.illustration, isImageCandidate);
  if (chartFile.empty()) chartFile = findChartFileIn(listing());
  if (musicFile.empty()) musicFile = findAudioFileIn(listing());
  if (bgFile.empty()) bgFile = findImageFileIn(listing());

  bool needsWrite = infoFile != canonicalInfo;
  const auto normalizeReference = [&](const std::filesystem::path& file, std::string& reference) {
    if (file.empty()) return;
    auto relative = relativize(root, file);
    if (relative == reference) return;
    reference = std::move(relative);
    needsWrite = true;
  };
  normalizeReference(chartFile, info.chart);
  normalizeReference(musicFile, info.music);
  normalizeReference(bgFile, info.illustration);
  // The chart's own metadata block back-fills every field the metadata file left out, one
  // field at a time; it is not gated on the song name being absent. Only the fields the
  // list and the play action need justify parsing a whole chart: optional credits are
  // already written into the canonical info at import time, and re-reading every chart for
  // them made a large library scan take seconds.
  if (!chartFile.empty()
      && (info.name.empty() || (info.level.empty() && info.difficulty.empty())
          || info.music.empty() || info.illustration.empty())) {
    const auto meta = readInfoFromChartFile(chartFile);
    const auto fill = [&needsWrite](std::string& target, const std::string& candidate) {
      if (!target.empty() || candidate.empty()) return;
      target = candidate;
      needsWrite = true;
    };
    fill(info.name, meta.name);
    fill(info.level, meta.level);
    fill(info.difficulty, meta.difficulty);
    fill(info.composer, meta.composer);
    fill(info.charter, meta.charter);
    fill(info.illustrator, meta.illustrator);
    fill(info.music, meta.music);
    fill(info.illustration, meta.illustration);
    // When the info file left the track out, the chart's own music reference outranks the
    // generic audio scan so a custom hit sound is not mistaken for the song.
    if (!infoDeclaredMusic && !meta.music.empty()) {
      auto metaMusic = resolveRelative(root, meta.music);
      if (metaMusic.empty() || !platform::fileExists(metaMusic)) {
        metaMusic = findByInfoNameIn(listing(), meta.music, isAudioCandidate);
      }
      if (!metaMusic.empty() && platform::fileExists(metaMusic)) {
        musicFile = metaMusic;
        info.music = relativize(root, metaMusic);
        needsWrite = true;
      }
    }
  }
  if (info.name.empty()) {
    info.name = chartFile.empty() ? id : platform::pathToUtf8(chartFile.stem());
    needsWrite = true;
  }
  if (!info.hasChartOffset) {
    info.chartOffsetMs = 0;
    needsWrite = true;
  }
  if (needsWrite) writeInfoJson(canonicalInfo, info);

  ChartRecord record;
  record.id = id;
  record.rootDir = root;
  record.chartFile = chartFile;
  record.musicFile = musicFile;
  record.bgFile = bgFile;
  record.infoFile = canonicalInfo;
  record.songName = info.name;
  record.difficulty = buildDifficultyLabel(info, chartFile);
  if (record.difficulty.empty()) record.difficulty = std::string("SP") + "\xE2\x80\x82" + "Lv.?";
  record.chartOffsetMs = info.chartOffsetMs;
  const auto scores = scoreFor(id);
  record.bestScore = scores.bestScore;
  record.bestAcc = scores.bestAcc;
  record.lastPlayedAtMs = scores.lastPlayedAtMs;
  record.modifiedAtMs = recordModifiedAt(root, chartFile, musicFile, bgFile, canonicalInfo);
  record.info = std::move(info);
  return record;
}

ChartLibrary::ImportResult ChartLibrary::importZip(const std::filesystem::path& archive,
    bool requireComplete) {
  finishWarmUp();
  if (!platform::fileExists(archive)) throw std::runtime_error("Package not found");
  std::uint64_t size = 0;
  const std::string id = hashFile(archive, size);
  std::error_code error;
  std::filesystem::create_directories(packsRoot_, error);
  const auto destination = packsRoot_ / platform::pathFromUtf8(id);
  if (std::filesystem::is_directory(destination, error)) {
    if (auto existing = loadRecordInternal(id); existing && existing->complete()) {
      return ImportResult{std::move(*existing), false};
    }
  }
  const auto temporary = packsRoot_ / (id + ".tmp");
  platform::removeRecursively(temporary);
  std::filesystem::create_directories(temporary, error);
  if (error) throw std::runtime_error("Cannot create import directory");
  try {
    platform::extractArchive(archive, temporary);
    foldWrapperDirectories(temporary);
    return installDirectory(temporary, id, platform::pathToUtf8(archive.stem()), requireComplete);
  } catch (...) {
    platform::removeRecursively(temporary);
    throw;
  }
}

ChartLibrary::ImportResult ChartLibrary::importDirectory(const std::filesystem::path& directory) {
  finishWarmUp();
  if (!platform::directoryExists(directory)) throw std::runtime_error("Directory not found");
  const auto absolute = std::filesystem::weakly_canonical(directory);
  const std::string id = hashDirectory(absolute);
  std::error_code error;
  std::filesystem::create_directories(packsRoot_, error);
  const auto destination = packsRoot_ / platform::pathFromUtf8(id);
  if (std::filesystem::is_directory(destination, error)) {
    if (auto existing = loadRecordInternal(id); existing && existing->complete()) {
      return ImportResult{std::move(*existing), false};
    }
  }
  const auto temporary = packsRoot_ / (id + ".tmp");
  platform::removeRecursively(temporary);
  std::filesystem::create_directories(temporary, error);
  if (error) throw std::runtime_error("Cannot create import directory");
  try {
    std::filesystem::copy(directory, temporary,
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
        error);
    if (error) throw std::runtime_error("Cannot copy chart directory");
    foldWrapperDirectories(temporary);
    return installDirectory(temporary, id, platform::pathToUtf8(absolute.filename()), false);
  } catch (...) {
    platform::removeRecursively(temporary);
    throw;
  }
}

ChartLibrary::ImportResult ChartLibrary::installDirectory(const std::filesystem::path& temporary,
    const std::string& id, const std::string& fallbackName, bool requireComplete) {
  const auto extracted = platform::listFiles(temporary);
  const DetectedPack pack = detectPack(temporary, extracted);
  const bool complete = !pack.chartFile.empty() && !pack.musicFile.empty() && !pack.bgFile.empty();
  if (requireComplete && !complete) throw std::runtime_error("Package is missing required files");

  ChartInfo info = pack.infoFile.empty() ? ChartInfo{} : readInfoFile(pack.infoFile);
  const ChartInfo meta =
      pack.chartFile.empty() ? ChartInfo{} : readInfoFromChartFile(pack.chartFile);
  const auto fill = [](std::string& target, const std::string& candidate) {
    if (target.empty() && !candidate.empty()) target = candidate;
  };
  fill(info.name, meta.name);
  fill(info.level, meta.level);
  fill(info.difficulty, meta.difficulty);
  fill(info.composer, meta.composer);
  fill(info.charter, meta.charter);
  fill(info.illustrator, meta.illustrator);
  fill(info.intro, meta.intro);
  if (info.name.empty()) info.name = fallbackName.empty() ? id : fallbackName;
  if (!pack.chartFile.empty()) info.chart = relativize(temporary, pack.chartFile);
  if (!pack.musicFile.empty()) info.music = relativize(temporary, pack.musicFile);
  if (!pack.bgFile.empty()) info.illustration = relativize(temporary, pack.bgFile);
  if (!info.hasChartOffset) {
    info.chartOffsetMs = 0;
    info.hasChartOffset = true;
  }
  const std::string label = buildDifficultyLabel(info, pack.chartFile);
  if (info.level.empty() && !label.empty()) info.level = label;
  writeInfoJson(temporary / "info.json", info);

  const auto destination = packsRoot_ / platform::pathFromUtf8(id);
  platform::removeRecursively(destination);
  std::error_code error;
  std::filesystem::rename(temporary, destination, error);
  if (error) {
    std::error_code copyError;
    std::filesystem::copy(temporary, destination,
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
        copyError);
    if (copyError) throw std::runtime_error("Cannot install package");
    platform::removeRecursively(temporary);
  }
  auto record = loadRecordInternal(id);
  if (!record || !record->complete()) {
    platform::removeRecursively(destination);
    throw std::runtime_error("Package is missing required files");
  }
  invalidate();
  return ImportResult{std::move(*record), true};
}

bool ChartLibrary::remove(const std::vector<std::string>& ids) {
  finishWarmUp();
  if (!scoresLoaded_) loadScores();
  bool removed = false;
  for (const auto& id : ids) {
    if (id.empty()) continue;
    const auto directory = packsRoot_ / platform::sanitiseFileName(id);
    if (!platform::removeRecursively(directory)) continue;
    removed = true;
    scores_.erase(id);
    std::erase_if(records_, [&](const ChartRecord& record) { return record.id == id; });
  }
  if (removed) {
    ++generation_;
    saveScores();
  }
  return removed;
}

bool ChartLibrary::updateInfo(const std::string& id, const std::string& name,
    const std::string& difficulty, int chartOffsetMs) {
  finishWarmUp();
  auto record = loadRecordInternal(id);
  if (!record) return false;
  auto info = record->info;
  info.name = name;
  info.level = difficulty;
  info.difficulty = difficulty;
  info.chartOffsetMs = chartOffsetMs;
  info.hasChartOffset = true;
  if (!writeInfoJson(record->rootDir / "info.json", info)) return false;
  invalidate();
  return true;
}

bool ChartLibrary::updateLocalSettings(const std::string& id, int chartOffsetMs,
    const std::string& rpeDialect) {
  finishWarmUp();
  auto record = loadRecordInternal(id);
  if (!record) return false;
  // Only the per-chart play settings change; the name, difficulty and credits already resolved
  // into `info` are written back untouched.
  auto info = record->info;
  info.chartOffsetMs = chartOffsetMs;
  info.hasChartOffset = true;
  info.rpeDialect = rpeDialect;
  if (!writeInfoJson(record->rootDir / "info.json", info)) return false;
  // Refresh the cached record in place so the detail page and the next run see the new values
  // without rescanning the whole library.
  if (loaded_) {
    for (auto& indexed : records_) {
      if (indexed.id != id) continue;
      indexed.info = info;
      indexed.info.intro.clear();
      indexed.chartOffsetMs = info.chartOffsetMs;
      break;
    }
  }
  return true;
}

void ChartLibrary::updateIndexedScore(const std::string& id) {
  if (!loaded_) return;
  const ScoreEntry score = scoreFor(id);
  for (auto& record : records_) {
    if (record.id != id) continue;
    record.bestScore = score.bestScore;
    record.bestAcc = score.bestAcc;
    record.lastPlayedAtMs = score.lastPlayedAtMs;
    sortRecords();
    return;
  }
}

void ChartLibrary::recordResult(const std::string& id, std::int64_t timestampMs,
    const game::PlayResult* bestResult) {
  if (id.empty()) return;
  finishWarmUp();
  if (!scoresLoaded_) loadScores();
  auto& entry = scores_[id];
  entry.lastPlayedAtMs = std::max(entry.lastPlayedAtMs, timestampMs);
  if (bestResult != nullptr) {
    entry.bestScore = std::max(entry.bestScore, bestResult->score);
    const int accuracy = static_cast<int>(std::lround(bestResult->accuracy * 10000.0));
    entry.bestAcc = std::max(entry.bestAcc, accuracy);
  }
  saveScores();
  updateIndexedScore(id);
}

void ChartLibrary::recordBestResult(const std::string& id, const game::PlayResult& result) {
  recordResult(id, 0, &result);
}

void ChartLibrary::recordPlayTime(const std::string& id, std::int64_t timestampMs) {
  recordResult(id, timestampMs, nullptr);
}

ChartLibrary::ScoreEntry ChartLibrary::scoreFor(const std::string& id) const {
  const auto iterator = scores_.find(id);
  return iterator == scores_.end() ? ScoreEntry{} : iterator->second;
}

void ChartLibrary::loadScores() {
  if (scoresLoaded_) return;
  scoresLoaded_ = true;
  scores_.clear();
  std::ifstream input(scoreFile_, std::ios::binary);
  if (!input) return;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::istringstream stream(line);
    std::string id;
    long long bestScore = 0;
    long long bestAcc = -1;
    long long lastPlayed = 0;
    if (!std::getline(stream, id, '\t')) continue;
    stream >> bestScore >> bestAcc >> lastPlayed;
    if (id.empty()) continue;
    ScoreEntry entry;
    entry.bestScore = static_cast<int>(bestScore);
    entry.bestAcc = static_cast<int>(bestAcc);
    entry.lastPlayedAtMs = lastPlayed;
    scores_[id] = entry;
  }
}

void ChartLibrary::saveScores() const {
  std::ostringstream stream;
  std::vector<std::string> ids;
  ids.reserve(scores_.size());
  for (const auto& [id, entry] : scores_) {
    if (entry.bestScore == 0 && entry.bestAcc < 0 && entry.lastPlayedAtMs == 0) continue;
    ids.push_back(id);
  }
  std::sort(ids.begin(), ids.end());
  for (const auto& id : ids) {
    const auto& entry = scores_.at(id);
    stream << id << '\t' << entry.bestScore << '\t' << entry.bestAcc << '\t'
           << entry.lastPlayedAtMs << '\n';
  }
  platform::writeTextFile(scoreFile_, stream.str());
}

void ChartLibrary::sortRecords() {
  std::sort(records_.begin(), records_.end(), [](const ChartRecord& left, const ChartRecord& right) {
    const bool leftPlayed = left.lastPlayedAtMs > 0;
    const bool rightPlayed = right.lastPlayedAtMs > 0;
    if (leftPlayed != rightPlayed) return leftPlayed;
    if (leftPlayed && left.lastPlayedAtMs != right.lastPlayedAtMs) {
      return left.lastPlayedAtMs > right.lastPlayedAtMs;
    }
    if (left.modifiedAtMs != right.modifiedAtMs) return left.modifiedAtMs > right.modifiedAtMs;
    const std::string leftName = toLower(left.songName);
    const std::string rightName = toLower(right.songName);
    if (leftName != rightName) return leftName < rightName;
    return toLower(left.id) < toLower(right.id);
  });
}

namespace {

// One candidate from the directory itself, sorted by path so parallel files resolve the same
// way on every platform. Subdirectories are deliberately not visited.
template <typename Predicate>
std::filesystem::path sidecarDirectFile(
    const std::filesystem::path& directory, Predicate predicate) {
  if (directory.empty()) return {};
  std::error_code error;
  if (!std::filesystem::is_directory(directory, error)) return {};
  std::vector<std::filesystem::path> found;
  for (std::filesystem::directory_iterator iterator(directory, error), end; iterator != end;
       iterator.increment(error)) {
    if (error) break;
    if (!iterator->is_regular_file(error)) continue;
    const std::filesystem::path path = iterator->path();
    if (predicate(path)) found.push_back(path);
  }
  std::sort(found.begin(), found.end());
  return found.empty() ? std::filesystem::path{} : found.front();
}

bool isInfoFileName(const std::filesystem::path& file) {
  const std::string name = toLower(platform::pathToUtf8(file.filename()));
  return name == "info.json" || name == "info.yml" || name == "info.yaml" || name == "info.txt"
      || name == "info.csv";
}

} // namespace

std::filesystem::path findSidecarInfoFile(const std::filesystem::path& directory) {
  return sidecarDirectFile(directory, isInfoFileName);
}

std::filesystem::path findSidecarMusicFile(const std::filesystem::path& directory) {
  return sidecarDirectFile(directory, isAudioCandidate);
}

std::filesystem::path findSidecarImageFile(const std::filesystem::path& directory) {
  return sidecarDirectFile(directory, isImageCandidate);
}

} // namespace rechigros::app
