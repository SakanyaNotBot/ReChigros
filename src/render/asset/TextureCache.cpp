#include "rechigros/render/asset/TextureCache.hpp"

#include "rechigros/platform/Gif.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include "rechigros/platform/AssetManager.hpp"

#include <SDL3/SDL_log.h>
#include <stb_image.h>

#include <algorithm>

namespace rechigros::render::asset {

// Per-asset cost of the startup texture load, so the largest block of the launch can be
// attributed. Enabled with RECHIGROS_TEXTURE_LOG so a normal run pays nothing.
bool textureLoadLogEnabled() {
  static const bool enabled = std::getenv("RECHIGROS_TEXTURE_LOG") != nullptr;
  return enabled;
}

gl::Texture& TextureCache::white() {
  if (!white_.valid()) {
    const std::uint8_t pixel[4] = {255, 255, 255, 255};
    white_.uploadRgba(1, 1, pixel);
    white_.setFilter(false);
  }
  return white_;
}

gl::Texture* TextureCache::store(const std::string& key, Image image, bool white) {
  const auto uploadStart = std::chrono::steady_clock::now();
  auto it = textures_.find(key);
  if (it != textures_.end()) {
    if (it->second.valid()) return &it->second;
    textures_.erase(it);
  }
  if (!image.valid()) return nullptr;
  const int imageWidth = image.width;
  const int imageHeight = image.height;
  if (white) forceWhite(image);
  const bool large = image.pixels.size() >= 16U * 1024U * 1024U;
  premultiply(image);
  const auto gpuStart = std::chrono::steady_clock::now();
  gl::Texture texture;
  const bool uploaded = image.dualChannel
      ? texture.uploadDualChannel(image.width, image.height, image.pixels.data())
      : texture.uploadRgba(image.width, image.height, image.pixels.data());
  if (!uploaded) return nullptr;
  const auto gpuEnd = std::chrono::steady_clock::now();
  texture.setFilter(true);
  const auto inserted = textures_.emplace(key, std::move(texture));
  if (large || textureLoadLogEnabled()) {
    const double uploadMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - uploadStart).count();
    const double gpuMs = std::chrono::duration<double, std::milli>(gpuEnd - gpuStart).count();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[tex] upload %-40s %6.1f ms gpu=%6.1f ms %dx%d",
        key.c_str(), uploadMs, gpuMs, imageWidth, imageHeight);
  }
  return &inserted.first->second;
}

namespace {
std::string fileKey(const std::filesystem::path& path) {
  const auto utf8 = path.generic_u8string();
  return "file:" + std::string(utf8.begin(), utf8.end());
}

struct PendingTaskGuard {
  std::atomic<std::size_t>& counter;
  ~PendingTaskGuard() { counter.fetch_sub(1, std::memory_order_release); }
};
} // namespace

void TextureCache::beginPrefetchAssets(const std::vector<std::string>& relativePaths) {
  std::vector<PrefetchRequest> requested;
  requested.reserve(relativePaths.size());
  for (const auto& path : relativePaths) requested.push_back({"asset:" + path, path, {}});
  beginPrefetch(std::move(requested));
}

void TextureCache::beginPrefetchFiles(const std::vector<std::filesystem::path>& paths) {
  std::vector<PrefetchRequest> requested;
  requested.reserve(paths.size());
  for (const auto& path : paths) requested.push_back({fileKey(path), {}, path});
  beginPrefetch(std::move(requested));
}

void TextureCache::beginPrefetch(std::vector<PrefetchRequest> requested) {
  auto paths = std::make_shared<std::vector<PrefetchRequest>>();
  paths->reserve(requested.size());
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    for (auto& request : requested) {
      if (textures_.contains(request.key) || decoded_.contains(request.key)
          || failed_.contains(request.key) || prefetching_.contains(request.key)) continue;
      prefetching_.insert(request.key);
      paths->push_back(std::move(request));
    }
  }
  if (paths->empty()) return;
  const unsigned cores = std::thread::hardware_concurrency();
  const std::size_t workers = std::min<std::size_t>(paths->size(),
      std::clamp<std::size_t>(cores == 0 ? 2U : cores, 1U, 4U));
  auto next = std::make_shared<std::atomic<std::size_t>>(0);
  prefetchThreads_.reserve(prefetchThreads_.size() + workers);
  prefetchPending_.fetch_add(paths->size(), std::memory_order_release);
  for (std::size_t worker = 0; worker < workers; ++worker) {
    try {
      prefetchThreads_.emplace_back([this, next, paths] {
        for (;;) {
          const std::size_t index = next->fetch_add(1, std::memory_order_relaxed);
          if (index >= paths->size()) return;
          const auto& request = (*paths)[index];
          PendingTaskGuard guard{prefetchPending_};
          Image image;
          try {
            if (request.file.empty()) {
              const auto bytes = platform::AssetManager::readBinary(assetRoot_, request.asset);
              if (!bytes.empty()) image = decodeImageMemory(bytes.data(), bytes.size());
            } else {
              image = decodeImage(request.file, request.file.filename() == "hit_fx.png");
            }
            if (image.valid()) {
              premultiply(image);
              optimizeChannels(image);
            }
          } catch (const std::exception& error) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "[tex] prefetch failed %s: %s",
                request.key.c_str(), error.what());
          }
          std::lock_guard<std::mutex> guardLock(prefetchMutex_);
          if (image.valid()) {
            decoded_.emplace(request.key, std::move(image));
          } else {
            failed_.insert(request.key);
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "[tex] image unavailable: %s",
                request.key.c_str());
          }
          prefetching_.erase(request.key);
        }
      });
    } catch (const std::exception& error) {
      SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "[tex] prefetch worker unavailable: %s", error.what());
      // Already-started workers consume the shared queue, including the remaining requests.
      if (worker == 0) {
        std::lock_guard<std::mutex> guard(prefetchMutex_);
        for (const auto& request : *paths) {
          prefetching_.erase(request.key);
          failed_.insert(request.key);
        }
        prefetchPending_.fetch_sub(paths->size(), std::memory_order_release);
      }
      break;
    }
  }
}

bool TextureCache::failed(const std::string& key) const {
  std::lock_guard<std::mutex> guard(prefetchMutex_);
  return failed_.contains(key);
}

void TextureCache::markFailed(const std::string& key) {
  std::lock_guard<std::mutex> guard(prefetchMutex_);
  failed_.insert(key);
}

void TextureCache::retryFailedPrefetch() {
  std::lock_guard<std::mutex> guard(prefetchMutex_);
  failed_.clear();
  std::erase_if(animated_, [](const auto& entry) { return !entry.second.valid(); });
}

std::size_t TextureCache::failedPrefetches() const {
  std::lock_guard<std::mutex> guard(prefetchMutex_);
  return failed_.size();
}

TextureCache::~TextureCache() { awaitPrefetchAssets(); }

void TextureCache::awaitPrefetchAssets() {
  for (auto& thread : prefetchThreads_) {
    if (thread.joinable()) thread.join();
  }
  prefetchThreads_.clear();
}

gl::Texture* TextureCache::loadAsset(const std::string& relativePath, bool white) {
  const std::string key = "asset:" + relativePath + (white ? "#w" : "");
  if (const auto it = textures_.find(key); it != textures_.end() && it->second.valid()) {
    return &it->second;
  }
  if (failed("asset:" + relativePath)) return nullptr;
  // An image decoded ahead of time only needs its upload, which is the part that has to be here.
  Image prefetched;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(key); ready != decoded_.end()) {
      prefetched = std::move(ready->second);
      decoded_.erase(ready);
    }
  }
  if (prefetched.valid()) return store(key, std::move(prefetched), white);
  const auto started = std::chrono::steady_clock::now();
  const auto bytes = platform::AssetManager::readBinary(assetRoot_, relativePath);
  if (bytes.empty()) return nullptr;
  const auto decodedAt = std::chrono::steady_clock::now();
  auto image = decodeImageMemory(bytes.data(), bytes.size());
  const auto uploadedAt = std::chrono::steady_clock::now();
  gl::Texture* result = store(key, std::move(image), white);
  if (textureLoadLogEnabled()) {
    const auto ms = [](auto from, auto to) {
      return std::chrono::duration<double, std::milli>(to - from).count();
    };
    const auto finished = std::chrono::steady_clock::now();
    std::printf("[tex] %-44s read=%.1f decode=%.1f upload=%.1f ms bytes=%zu\n",
        relativePath.c_str(), ms(started, decodedAt), ms(decodedAt, uploadedAt),
        ms(uploadedAt, finished), bytes.size());
  }
  return result;
}

gl::Texture* TextureCache::loadAssetDeferred(const std::string& relativePath) {
  const std::string key = "asset:" + relativePath;
  if (const auto it = textures_.find(key); it != textures_.end() && it->second.valid()) {
    return &it->second;
  }
  if (failed(key)) return nullptr;
  Image image;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(key); ready != decoded_.end()) {
      image = std::move(ready->second);
      decoded_.erase(ready);
    }
  }
  if (!image.valid()) {
    const auto bytes = platform::AssetManager::readBinary(assetRoot_, relativePath);
    if (bytes.empty()) return nullptr;
    image = decodeImageMemory(bytes.data(), bytes.size());
  }
  premultiply(image);
  optimizeChannels(image);
  if (!image.valid()) return nullptr;
  return defer(key, std::move(image));
}

gl::Texture* TextureCache::loadFileDeferred(const std::filesystem::path& path) {
  const std::string key = fileKey(path);
  if (const auto it = textures_.find(key); it != textures_.end() && it->second.valid()) {
    return &it->second;
  }
  if (failed(key)) return nullptr;
  Image image;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(key); ready != decoded_.end()) {
      image = std::move(ready->second);
      decoded_.erase(ready);
    }
  }
  if (!image.valid()) image = decodeImage(path);
  premultiply(image);
  optimizeChannels(image);
  if (!image.valid()) return nullptr;
  return defer(key, std::move(image), path);
}

gl::Texture* TextureCache::defer(const std::string& key, Image image,
    const std::filesystem::path& source) {
  // The handle must stay valid when either calibration or gameplay finishes the upload.
  auto& texture = textures_[key];
  if (!texture.allocateStorage(image.width, image.height, image.dualChannel)) {
    textures_.erase(key);
    return nullptr;
  }
  deferred_.emplace(key, DeferredUpload{std::move(image), &texture, 0, source});
  return &texture;
}

void TextureCache::advanceDeferredUploads(double budgetMs) {
  const auto started = std::chrono::steady_clock::now();
  for (auto it = deferred_.begin(); it != deferred_.end();) {
    auto& upload = it->second;
    const int channels = upload.image.dualChannel ? 2 : 4;
    while (upload.nextRow < static_cast<std::size_t>(upload.image.height)) {
      const int row = static_cast<int>(upload.nextRow);
      // Amortize driver calls without letting one chunk monopolize a UI frame.
      const int chunkRows = std::max(1, (512 * 1024) / channels / upload.image.width);
      const int rows = std::min(chunkRows, upload.image.height - row);
      const auto offset = upload.nextRow * static_cast<std::size_t>(upload.image.width) * channels;
      upload.texture->updateRows(row, rows, upload.image.pixels.data() + offset,
          upload.image.dualChannel);
      upload.nextRow += static_cast<std::size_t>(rows);
      const double elapsed = std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - started).count();
      if (elapsed >= budgetMs && upload.nextRow < static_cast<std::size_t>(upload.image.height)) {
        return;
      }
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[tex] deferred upload complete %s %dx%d",
        it->first.c_str(), upload.image.width, upload.image.height);
    // Hand off the existing buffer without copying it. Compression and release of
    // large atlases must not block the frame which makes the texture visible.
    if (upload.image.pixels.size() >= 16U * 1024U * 1024U) {
      std::erase_if(atlasWriters_, [](auto& work) {
        return work.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
      });
      try {
        const auto path = upload.image.pendingCacheHash ? upload.source : std::filesystem::path{};
        atlasWriters_.push_back(std::async(std::launch::async, finishImageCache, path,
            std::move(upload.image)));
      } catch (const std::exception& error) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "[tex] atlas cache unavailable: %s", error.what());
      }
    }
    it = deferred_.erase(it);
    if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count()
        >= budgetMs) {
      return;
    }
  }
}

void TextureCache::completeDeferredUploads() {
  while (!deferred_.empty()) advanceDeferredUploads(std::numeric_limits<double>::max());
}

bool TextureCache::prepareDeferred(const std::filesystem::path& file, const char* fallback,
    double budgetMs, gl::Texture*& result) {
  result = nullptr;
  const auto key = file.empty() ? std::string("asset:") + fallback : fileKey(file);
  if (!textures_.contains(key)) {
    bool request{};
    {
      std::lock_guard lock(prefetchMutex_);
      if (prefetching_.contains(key)) return false;
      if (failed_.contains(key)) return true;
      request = !decoded_.contains(key);
    }
    if (request) {
      if (file.empty()) beginPrefetchAssets({fallback});
      else beginPrefetchFiles({file});
      return false;
    }
    if (!(file.empty() ? loadAssetDeferred(fallback) : loadFileDeferred(file))) {
      markFailed(key);
      return true;
    }
  }
  if (deferred_.contains(key)) {
    advanceDeferredUploads(budgetMs);
    if (deferred_.contains(key)) return false;
  }
  if (const auto it = textures_.find(key); it != textures_.end()) result = &it->second;
  return true;
}

gl::Texture* TextureCache::loadAssetFlipped(const std::string& relativePath) {
  const std::string key = "asset:" + relativePath;
  if (const auto it = textures_.find(key); it != textures_.end() && it->second.valid()) {
    return &it->second;
  }
  Image source;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(key); ready != decoded_.end()) {
      source = std::move(ready->second);
      decoded_.erase(ready);
    }
  }
  if (!source.valid()) {
    const auto bytes = platform::AssetManager::readBinary(assetRoot_, relativePath);
    if (bytes.empty()) return nullptr;
    source = decodeImageMemory(bytes.data(), bytes.size());
  }
  if (!source.valid()) return nullptr;
  expandChannels(source);
  Image flipped;
  flipped.width = source.width;
  flipped.height = source.height;
  flipped.premultiplied = source.premultiplied;
  flipped.pixels.resize(source.pixels.size());
  const auto rowBytes = static_cast<std::size_t>(source.width) * 4U;
  for (int row = 0; row < source.height; ++row) {
    std::copy_n(source.pixels.data() + static_cast<std::size_t>(source.height - 1 - row) * rowBytes,
        rowBytes, flipped.pixels.data() + static_cast<std::size_t>(row) * rowBytes);
  }
  return store(key, std::move(flipped), false);
}

Image TextureCache::imageForFile(const std::filesystem::path& path) {
  if (failed(fileKey(path))) return {};
  Image image;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(fileKey(path)); ready != decoded_.end()) {
      image = ready->second;
    }
  }
  if (!image.valid()) image = decodeImage(path);
  expandChannels(image);
  return image;
}

gl::Texture* TextureCache::loadFile(const std::filesystem::path& path, bool white) {
  const std::string key = fileKey(path) + (white ? "#w" : "");
  if (const auto it = textures_.find(key); it != textures_.end() && it->second.valid()) {
    return &it->second;
  }
  const std::string sourceKey = fileKey(path);
  if (failed(sourceKey)) return nullptr;
  Image prefetched;
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    if (const auto ready = decoded_.find(sourceKey); ready != decoded_.end()) {
      prefetched = std::move(ready->second);
      decoded_.erase(ready);
    }
  }
  if (!prefetched.valid()) prefetched = decodeImage(path);
  auto* texture = store(key, std::move(prefetched), white);
  if (texture == nullptr) markFailed(sourceKey);
  return texture;
}

gl::Texture* TextureCache::loadPixels(const std::string& key, Image image) {
  return store(key, std::move(image), false);
}

void TextureCache::clear() noexcept {
  awaitPrefetchAssets();
  {
    std::lock_guard<std::mutex> guard(prefetchMutex_);
    decoded_.clear();
    prefetching_.clear();
    failed_.clear();
  }
  deferred_.clear();
  textures_.clear();
  animated_.clear();
  white_.reset();
}


// --- AnimatedTexture --------------------------------------------------------

int AnimatedTexture::width() const noexcept {
  return frames_.empty() ? 0 : frames_.front().width();
}

int AnimatedTexture::height() const noexcept {
  return frames_.empty() ? 0 : frames_.front().height();
}

gl::Texture& AnimatedTexture::frameAt(std::size_t index) noexcept {
  return frames_[std::min(index, frames_.size() - 1)];
}

const gl::Texture& AnimatedTexture::frameAt(std::size_t index) const noexcept {
  return frames_[std::min(index, frames_.size() - 1)];
}

std::size_t AnimatedTexture::frameForTime(double elapsedSec) const noexcept {
  if (frames_.empty()) return 0;
  if (totalMs_ <= 0) return 0;
  const double durationMs = static_cast<double>(totalMs_);
  double remaining = std::fmod(elapsedSec * 1000.0, durationMs);
  if (remaining < 0.0) remaining += durationMs;
  for (std::size_t index = 0; index < frames_.size(); ++index) {
    const double delay = static_cast<double>(delaysMs_[index]);
    if (remaining < delay) return index;
    remaining -= delay;
  }
  return frames_.size() - 1;
}

std::size_t AnimatedTexture::frameForPosition(float position) const noexcept {
  if (frames_.empty()) return 0;
  if (!(position >= 0.0F && position <= 1.0F)) return 0;
  const float scaled = position * static_cast<float>(frames_.size() - 1);
  const auto index = static_cast<std::size_t>(std::lround(scaled));
  return std::min(index, frames_.size() - 1);
}

void AnimatedTexture::addFrame(gl::Texture texture, int delayMs) {
  delaysMs_.push_back(std::max(1, delayMs));
  totalMs_ += std::max(1, delayMs);
  frames_.push_back(std::move(texture));
}

void AnimatedTexture::clear() noexcept {
  frames_.clear();
  delaysMs_.clear();
  totalMs_ = 0;
}

bool TextureCache::isGifPath(const std::filesystem::path& path) {
  auto extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
      [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
  return extension == ".gif";
}

AnimatedTexture* TextureCache::loadGifFile(const std::filesystem::path& path) {
  if (path.empty()) return nullptr;
  const auto key = platform::pathToUtf8(path);
  if (const auto cached = animated_.find(key); cached != animated_.end()) {
    return cached->second.valid() ? &cached->second : nullptr;
  }

  const auto bytes = platform::readBinaryFile(path);
  if (bytes.empty()) {
    animated_.emplace(key, AnimatedTexture{});
    return nullptr;
  }

  platform::GifImage decoded;
  if (!platform::decodeGif(bytes, decoded) || decoded.frames.empty()) {
    animated_.emplace(key, AnimatedTexture{});
    return nullptr;
  }

  AnimatedTexture animated;
  for (auto& frame : decoded.frames) {
    gl::Texture texture;
    if (!texture.uploadRgba(decoded.width, decoded.height, frame.rgba.data())) continue;
    animated.addFrame(std::move(texture), frame.delayMs);
  }
  auto& stored = animated_.emplace(key, std::move(animated)).first->second;
  return stored.valid() ? &stored : nullptr;
}
} // namespace rechigros::render::asset
