#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <SDL3/SDL.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <fstream>
#include <stdexcept>

namespace rechigros::platform {
namespace {
std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const auto size = input.tellg();
  if (size <= 0) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), size);
  return input ? bytes : std::vector<std::uint8_t>{};
}

std::vector<std::uint8_t> readSdlAsset(const std::string& path) {
  SDL_IOStream* stream = SDL_IOFromFile(path.c_str(), "rb");
  if (!stream) return {};
  const auto size = SDL_GetIOSize(stream);
  if (size <= 0) { SDL_CloseIO(stream); return {}; }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  const auto count = SDL_ReadIO(stream, bytes.data(), bytes.size());
  SDL_CloseIO(stream);
  if (count != bytes.size()) return {};
  return bytes;
}
} // namespace

std::vector<std::uint8_t> AssetManager::readBinary(const std::filesystem::path& root,
    std::string_view relative) {
  const auto relativePath = std::filesystem::path(std::u8string(
      reinterpret_cast<const char8_t*>(relative.data()),
      reinterpret_cast<const char8_t*>(relative.data() + relative.size())));
  if (auto bytes = readFile(root / relativePath); !bytes.empty()) return bytes;
  auto generic = pathToUtf8(relativePath);
  if (auto bytes = readSdlAsset(generic); !bytes.empty()) return bytes;
  return readSdlAsset("assets/" + generic);
}

std::filesystem::path AssetManager::materialize(const std::filesystem::path& root,
    std::string_view relative) {
  const auto relativePath = std::filesystem::path(std::u8string(
      reinterpret_cast<const char8_t*>(relative.data()),
      reinterpret_cast<const char8_t*>(relative.data() + relative.size())));
  const auto direct = root / relativePath;
  std::error_code error;
  if (std::filesystem::is_regular_file(direct, error)) return direct;
  const auto bytes = readBinary(root, relative);
  if (bytes.empty()) return {};
  char* preference = SDL_GetPrefPath("com.wuying", "ReChigros");
  if (!preference) return {};
  const auto target = pathFromUtf8(preference) / "asset-cache" / relativePath;
  SDL_free(preference);
  std::filesystem::create_directories(target.parent_path(), error);
  if (error) return {};
  if (std::filesystem::is_regular_file(target, error)
      && std::filesystem::file_size(target, error) == bytes.size()) return target;
  std::ofstream output(target, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return output ? target : std::filesystem::path{};
}
std::vector<std::filesystem::path> AssetManager::fallbackFonts(const std::filesystem::path& root) {
#if defined(_WIN32)
  static const std::filesystem::path candidates[] = {
      L"C:/Windows/Fonts/seguisym.ttf", L"C:/Windows/Fonts/arialuni.ttf"};
#elif defined(__ANDROID__)
  static const std::filesystem::path candidates[] = {
      "/system/fonts/NotoSansSymbols2-Regular.ttf",
      "/system/fonts/NotoSansSymbols-Regular-Subsetted2.ttf",
      "/system/fonts/NotoSansSymbols-Regular-Subsetted.ttf",
      "/system/fonts/NotoSansSymbols-Regular.ttf",
      "/system/fonts/NotoSansCJK-Regular.ttc"};
#elif defined(__OHOS__)
  static const std::filesystem::path candidates[] = {
      "/system/fonts/HarmonyOS_Sans_SC_Regular.ttf",
      "/system/fonts/NotoSansSymbols2-Regular.ttf",
      "/system/fonts/NotoSansSymbols-Regular.ttf",
      "/system/fonts/NotoSansCJK-Regular.ttc",
      "/system/fonts/HarmonyOS_Sans_Regular.ttf"};
#elif defined(__APPLE__) && TARGET_OS_IPHONE
  static const std::filesystem::path candidates[] = {
      "/System/Library/Fonts/Core/AppleSymbols.ttf",
      "/System/Library/Fonts/Apple Symbols.ttf",
      "/System/Library/Fonts/Core/ArialUnicode.ttf"};
#elif defined(__APPLE__)
  static const std::filesystem::path candidates[] = {
      "/System/Library/Fonts/Supplemental/Apple Symbols.ttf",
      "/System/Library/Fonts/Supplemental/Arial Unicode.ttf"};
#else
  static const std::filesystem::path candidates[] = {
      "/usr/share/fonts/opentype/noto/NotoSansSymbols2-Regular.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"};
#endif
  std::vector<std::filesystem::path> result;
  for (const auto& candidate : candidates) {
    if (!fileExists(candidate)) continue;
    result.push_back(candidate);
    break;
  }
  const auto text = materialize(root, "res/font-fallback.ttf");
  if (!text.empty()) result.push_back(text);
  return result;
}
} // namespace rechigros::platform

