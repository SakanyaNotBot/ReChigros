#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rechigros::chart {

// Resolves RPE pack resources once, during chart load. A media reference (a line texture or a
// note hitsound) is first taken as written relative to the chart directory, then relative to
// the pack root, then through a unique case-insensitive path match, and finally through a
// unique basename match. A shader file resolves strictly against the chart directory and the
// pack root with a unique case-insensitive path match; it is never guessed by basename.
//
// The recursive index over the pack root is built lazily, the first time a reference fails its
// direct lookup, and is confined to the pack root subtree. A chart whose resources all resolve
// directly never scans the disk, and no resolution happens after load: callers store the
// returned absolute path and the render/audio paths only read it.
class RpeResourceResolver final {
public:
  RpeResourceResolver(std::filesystem::path chartDirectory, std::filesystem::path packRoot);

  // Resolves a texture or hitsound reference, stored as the UTF-8 chart-relative (or absolute)
  // path the parser produced. Returns an absolute path that exists, or empty when unresolved.
  [[nodiscard]] std::filesystem::path resolveMedia(std::string_view reference);

  // Resolves a shader file reference with the strict ladder (no basename fallback).
  [[nodiscard]] std::filesystem::path resolveShader(std::string_view reference);

  // True once the pack-root index has been built. A fully resolved chart leaves this false.
  [[nodiscard]] bool indexed() const noexcept { return indexed_; }

private:
  std::filesystem::path resolve(std::string_view reference, bool allowBasename);
  void ensureIndex();

  std::filesystem::path chartDir_;
  std::filesystem::path packRoot_;
  // Chart directory expressed relative to the pack root, empty when it is not inside it.
  std::filesystem::path chartDirRel_;
  bool indexed_{false};
  // Normalised pack-relative path and lowercased basename, each to the files that carry it.
  // A bucket with more than one entry is ambiguous and never selected.
  std::unordered_map<std::string, std::vector<std::filesystem::path>> byPath_;
  std::unordered_map<std::string, std::vector<std::filesystem::path>> byBase_;
  // Resolved references, including empty results, so a repeated hitsound is looked up once.
  std::unordered_map<std::string, std::filesystem::path> cache_;
};

} // namespace rechigros::chart