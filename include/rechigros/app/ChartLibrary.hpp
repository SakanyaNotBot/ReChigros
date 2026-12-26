#pragma once

#include "rechigros/app/InfoFile.hpp"
#include "rechigros/game/PlayResult.hpp"

#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rechigros::app {

// One installed chart pack. `id` is the directory name beneath the packs root.
struct ChartRecord {
  std::string id;
  std::filesystem::path rootDir;
  std::filesystem::path chartFile;
  std::filesystem::path musicFile;
  std::filesystem::path bgFile;
  std::filesystem::path infoFile;
  ChartInfo info;
  std::string songName;
  std::string difficulty;
  int chartOffsetMs{};
  int bestScore{};
  // Best accuracy scaled by 10000 (987600 = 98.76%), or -1 without a ranked result.
  int bestAcc{-1};
  std::int64_t lastPlayedAtMs{};
  std::int64_t modifiedAtMs{};

  [[nodiscard]] bool complete() const noexcept;
  // Grade index used by the grade artwork: 0 F, 1 C, 2 B, 3 A, 4 S, 5 V, 6 FC, 7 AP.
  [[nodiscard]] int gradeIndex() const noexcept;
  [[nodiscard]] int bestGradeIndex() const noexcept;
  [[nodiscard]] const char* gradeName() const noexcept;
  [[nodiscard]] const char* bestGradeName() const noexcept;
};

// Reads the selected pack's original sidecars (and, as a fallback, its chart metadata).
// This is independent of the library index and can run on a worker when the dialog opens.
[[nodiscard]] std::string readChartIntroduction(const ChartRecord& record);

class ChartLibrary final {
public:
  ChartLibrary(std::filesystem::path packsRoot, std::filesystem::path scoreFile);
  ~ChartLibrary();

  [[nodiscard]] const std::filesystem::path& packsRoot() const noexcept { return packsRoot_; }
  [[nodiscard]] const std::filesystem::path& scoreFile() const noexcept { return scoreFile_; }

  // Rebuilds the index when needed and returns the sorted records.
  [[nodiscard]] const std::vector<ChartRecord>& records(bool force = false);
  [[nodiscard]] std::optional<ChartRecord> find(const std::string& id);
  [[nodiscard]] std::optional<ChartRecord> loadRecord(const std::string& id);
  [[nodiscard]] std::string findIdForPath(const std::filesystem::path& path);

  struct ImportResult {
    ChartRecord record;
    bool imported{};
  };
  // Extracts and installs one package. Throws std::runtime_error on failure;
  // `requireComplete` rejects packs without chart, audio or illustration.
  [[nodiscard]] ImportResult importZip(const std::filesystem::path& archive,
      bool requireComplete = true);
  // Installs a pack that already exists as an unpacked directory.
  [[nodiscard]] ImportResult importDirectory(const std::filesystem::path& directory);

  bool remove(const std::vector<std::string>& ids);
  bool updateInfo(const std::string& id, const std::string& name, const std::string& difficulty,
      int chartOffsetMs);

  // Persists the per-chart play settings (delay, RPE dialect) without
  // touching the name, difficulty or credits. On success the indexed record is refreshed so the
  // detail page and the next run read the new values. `rpeDialect` uses the stored spelling
  // ("" = auto, "legacy", "next") and is always assigned.
  bool updateLocalSettings(const std::string& id, int chartOffsetMs,
      const std::string& rpeDialect);

  // Folds single-wrapper directories into `root`, the layout normalisation used by import.
  // Exposed so its behaviour under a transient file hold can be exercised deterministically.
  static void foldWrapperDirectories(const std::filesystem::path& root);

  void recordBestResult(const std::string& id, const game::PlayResult& result);
  void recordPlayTime(const std::string& id, std::int64_t timestampMs);
  // Records one completed run with one persistence write. A score-only change updates the
  // indexed record directly and preserves the parsed metadata of every installed pack.
  void recordResult(const std::string& id, std::int64_t timestampMs,
      const game::PlayResult* bestResult);

  void invalidate() noexcept;

  // Warm the index on a worker thread. The first screen does not need the pack list, and
  // the scan reads and parses every package, so running it before the first frame turns
  // launch into a multi-second black screen. Callers that need the records still go
  // through records(), which waits for this warm-up when it is already running.
  void warmUpAsync();
  // True when the index can be read without waiting for the warm-up. A screen that polls
  // this can draw a scanning state instead of stalling its first frame on a large library.
  [[nodiscard]] bool ready();

private:
  struct ScoreEntry {
    int bestScore{};
    int bestAcc{-1};
    std::int64_t lastPlayedAtMs{};
  };

  struct IndexSnapshot {
    std::vector<ChartRecord> records;
    std::unordered_map<std::string, ScoreEntry> scores;
  };

  void rebuildIndex();
  void finishWarmUp();
  void updateIndexedScore(const std::string& id);
  [[nodiscard]] std::optional<ChartRecord> loadRecordInternal(const std::string& id,
      bool knownDirectory = false);
  [[nodiscard]] ImportResult installDirectory(const std::filesystem::path& temporary,
      const std::string& id, const std::string& fallbackName, bool requireComplete);
  void loadScores();
  void saveScores() const;
  [[nodiscard]] ScoreEntry scoreFor(const std::string& id) const;
  void sortRecords();

  std::filesystem::path packsRoot_;
  std::filesystem::path scoreFile_;
  std::vector<ChartRecord> records_;
  std::unordered_map<std::string, ScoreEntry> scores_;
  bool loaded_{};
  bool scoresLoaded_{};
  // The worker owns an independent index. Only the caller publishes a finished snapshot.
  std::future<IndexSnapshot> warmUp_;
  std::uint64_t generation_{};
  std::uint64_t warmUpGeneration_{};
};

// Formats one score with the fixed seven digit width used throughout the UI.
[[nodiscard]] std::string formatScore(int score);
// Formats an accuracy percentage as "98.76%".
[[nodiscard]] std::string formatAccuracy(double percent);
// Maps a run result to the grade artwork index.
[[nodiscard]] int gradeIndexForScore(int score, bool fullCombo);

// Sidecar discovery for a chart file that is played outside the library (command line, drag
// and drop, batch captures). Only regular files that sit directly in `directory` are
// considered: those runs have no pack root, so a neighbouring directory's metadata or
// artwork must never be mistaken for this chart's own. The pack path in `detectPack` stays
// recursive, matching the pack layout search.
[[nodiscard]] std::filesystem::path findSidecarInfoFile(const std::filesystem::path& directory);
[[nodiscard]] std::filesystem::path findSidecarMusicFile(const std::filesystem::path& directory);
[[nodiscard]] std::filesystem::path findSidecarImageFile(const std::filesystem::path& directory);

} // namespace rechigros::app
