#include "RpeResourceResolver.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>
#include <utility>

namespace rechigros::chart {
namespace {

std::string toUtf8(const std::filesystem::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

std::filesystem::path fromUtf8(std::string_view text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

char lowerByte(char value) {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
}

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), lowerByte);
  return text;
}

// Collapses `.` and `..`, drops empty components and lowercases, so two spellings of the same
// pack-relative path compare equal. Mirrors the package asset lookup's normalisation.
std::string normalizeRelative(std::string_view text) {
  std::vector<std::string> parts;
  std::string token;
  const auto flush = [&]() {
    if (token == "..") {
      if (!parts.empty()) parts.pop_back();
    } else if (!token.empty() && token != ".") {
      parts.push_back(token);
    }
    token.clear();
  };
  for (const char character : text) {
    if (character == '/' || character == '\\') flush();
    else token.push_back(character);
  }
  flush();
  std::string out;
  for (std::size_t index = 0; index < parts.size(); ++index) {
    if (index != 0) out.push_back('/');
    for (const char character : parts[index]) out.push_back(lowerByte(character));
  }
  return out;
}

bool startsWithParent(const std::filesystem::path& path) {
  return !path.empty() && *path.begin() == std::filesystem::path("..");
}

std::filesystem::path canonicalOrSelf(const std::filesystem::path& path) {
  std::error_code error;
  auto canonical = std::filesystem::weakly_canonical(path, error);
  return error ? path : canonical;
}

} // namespace

RpeResourceResolver::RpeResourceResolver(std::filesystem::path chartDirectory,
    std::filesystem::path packRoot)
    : chartDir_(std::move(chartDirectory)), packRoot_(std::move(packRoot)) {
  if (!packRoot_.empty() && !chartDir_.empty()) {
    const auto relative = chartDir_.lexically_relative(packRoot_);
    if (!startsWithParent(relative)) chartDirRel_ = relative;
  }
}

void RpeResourceResolver::ensureIndex() {
  if (indexed_ || packRoot_.empty()) return;
  indexed_ = true;
  std::error_code error;
  std::filesystem::recursive_directory_iterator walk(packRoot_,
      std::filesystem::directory_options::skip_permission_denied, error);
  if (error) return;
  const std::filesystem::recursive_directory_iterator end;
  for (; walk != end; walk.increment(error)) {
    if (error) break;
    const auto& entry = *walk;
    std::error_code entryError;
    if (!entry.is_regular_file(entryError)) continue;
    const auto relative = entry.path().lexically_relative(packRoot_);
    byPath_[normalizeRelative(toUtf8(relative))].push_back(entry.path());
    byBase_[lowercase(toUtf8(entry.path().filename()))].push_back(entry.path());
  }
}

std::filesystem::path RpeResourceResolver::resolve(std::string_view reference,
    bool allowBasename) {
  if (reference.empty()) return {};
  const std::string key = std::string(allowBasename ? "media:" : "shader:") + std::string(reference);
  if (const auto cached = cache_.find(key); cached != cache_.end()) return cached->second;

  const auto given = fromUtf8(reference);
  std::error_code error;
  std::filesystem::path result;
  // An absolute reference is taken as written; a relative one is the authored pack reference,
  // anchored at the chart directory first. The search name is what the pack-root ladder uses.
  std::filesystem::path name;
  if (given.is_absolute()) {
    if (std::filesystem::is_regular_file(given, error)) {
      result = canonicalOrSelf(given);
    } else {
      name = given.lexically_relative(chartDir_);
      if (name.empty() || startsWithParent(name)) name = given.filename();
    }
  } else {
    name = given;
    const auto chartCandidate = chartDir_ / given;
    if (std::filesystem::is_regular_file(chartCandidate, error)) {
      result = canonicalOrSelf(chartCandidate);
    }
  }
  if (result.empty() && !packRoot_.empty()) {
    const auto rootCandidate = packRoot_ / name;
    if (!startsWithParent(name) && std::filesystem::is_regular_file(rootCandidate, error)) {
      result = canonicalOrSelf(rootCandidate);
    } else {
      ensureIndex();
      std::vector<std::filesystem::path> hits;
      const auto collect = [&](const std::string& normalized) {
        const auto found = byPath_.find(normalized);
        if (found == byPath_.end()) return;
        for (const auto& path : found->second) hits.push_back(path);
      };
      collect(normalizeRelative(toUtf8(name)));
      if (!chartDirRel_.empty()) {
        collect(normalizeRelative(toUtf8(chartDirRel_ / name)));
      }
      std::sort(hits.begin(), hits.end());
      hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
      if (hits.size() == 1) {
        result = canonicalOrSelf(hits.front());
      } else if (allowBasename) {
        const auto found = byBase_.find(lowercase(toUtf8(name.filename())));
        if (found != byBase_.end() && found->second.size() == 1) {
          result = canonicalOrSelf(found->second.front());
        }
      }
    }
  }
  cache_.emplace(key, result);
  return result;
}

std::filesystem::path RpeResourceResolver::resolveMedia(std::string_view reference) {
  return resolve(reference, true);
}

std::filesystem::path RpeResourceResolver::resolveShader(std::string_view reference) {
  return resolve(reference, false);
}

} // namespace rechigros::chart