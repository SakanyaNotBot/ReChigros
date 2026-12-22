#pragma once

#include "rechigros/render/gl/Texture.hpp"
#include "rechigros/render/asset/ImageCache.hpp"

#include <cstdint>
#include <filesystem>
#include <future>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rechigros::render::asset {

// An animated image decoded from a GIF: one texture per frame plus the timing needed to
// pick the frame for a moment in time.
class AnimatedTexture final {
public:
  AnimatedTexture() = default;
  ~AnimatedTexture() = default;
  AnimatedTexture(const AnimatedTexture&) = delete;
  AnimatedTexture& operator=(const AnimatedTexture&) = delete;
  AnimatedTexture(AnimatedTexture&& other) noexcept = default;
  AnimatedTexture& operator=(AnimatedTexture&& other) noexcept = default;

  [[nodiscard]] bool valid() const noexcept { return !frames_.empty(); }
  [[nodiscard]] std::size_t frameCount() const noexcept { return frames_.size(); }
  [[nodiscard]] int width() const noexcept;
  [[nodiscard]] int height() const noexcept;
  [[nodiscard]] gl::Texture& frameAt(std::size_t index) noexcept;
  [[nodiscard]] const gl::Texture& frameAt(std::size_t index) const noexcept;

  // Frame for a normal playback time, wrapping on the total duration.
  [[nodiscard]] std::size_t frameForTime(double elapsedSec) const noexcept;
  // Frame pinned by a storyboard GIF event, where `position` is progress in [0,1].
  [[nodiscard]] std::size_t frameForPosition(float position) const noexcept;

  void addFrame(gl::Texture texture, int delayMs);
  void clear() noexcept;

private:
  std::vector<gl::Texture> frames_;
  std::vector<int> delaysMs_;
  int totalMs_{};
};

// Loads texture files from disk and the packaged asset tree, caching by path.
class TextureCache final {
public:
  ~TextureCache();
  void setAssetRoot(std::filesystem::path root) { assetRoot_ = std::move(root); }
  [[nodiscard]] const std::filesystem::path& assetRoot() const noexcept { return assetRoot_; }

  // Texture from the packaged asset root, e.g. "res/click.png"; null when missing.
  gl::Texture* loadAsset(const std::string& relativePath, bool white = false);
  gl::Texture* loadAssetFlipped(const std::string& relativePath);

  // Starts decoding the named assets on worker threads. Decoding is pure computation on bytes and
  // is the expensive half of a texture load, so it runs beside whatever the caller does next; the
  // upload still happens on the caller's thread, which owns the graphics context. Failed names
  // stay settled until the caller starts a new load with retryFailedPrefetch().
  //
  // Split in two so the work can overlap a stage that does not load textures: begin, do that
  // stage, then await. Starting and waiting back to back is still correct, just not overlapped.
  void beginPrefetchAssets(const std::vector<std::string>& relativePaths);
  // Starts decoding absolute image paths on worker threads, for example every file in a skin.
  void beginPrefetchFiles(const std::vector<std::filesystem::path>& paths);
  // True when every task handed to beginPrefetchAssets/beginPrefetchFiles has finished decoding.
  bool prefetchFinished() const noexcept { return prefetchPending_.load(std::memory_order_acquire) == 0; }
  // Waits for a started prefetch. Every decoded image is then available to loadAsset, which only
  // has to upload it.
  void awaitPrefetchAssets();
  void retryFailedPrefetch();
  [[nodiscard]] std::size_t failedPrefetches() const;
  // A copy of the prefetched pixels, used by material crops before the texture upload consumes them.
  Image imageForFile(const std::filesystem::path& path);
  gl::Texture* loadAssetDeferred(const std::string& relativePath);
  gl::Texture* loadFileDeferred(const std::filesystem::path& path);
  void advanceDeferredUploads(double budgetMs);
  void completeDeferredUploads();
  // A null result with a true return value means the image could not be decoded.
  bool prepareDeferred(const std::filesystem::path& file, const char* fallback,
      double budgetMs, gl::Texture*& result);
  [[nodiscard]] bool deferredUploadsComplete() const noexcept { return deferred_.empty(); }
  // Texture from an absolute path on disk.
  gl::Texture* loadFile(const std::filesystem::path& path, bool white = false);
  // Animated texture from a GIF on disk; null when the file is not a decodable GIF.
  AnimatedTexture* loadGifFile(const std::filesystem::path& path);
  // True when `path` names a GIF, decided by its extension.
  [[nodiscard]] static bool isGifPath(const std::filesystem::path& path);
  // Uploads raw RGBA pixels under a synthetic cache key.
  gl::Texture* loadPixels(const std::string& key, Image image);
  // Shared 1x1 white texture used by untextured geometry.
  gl::Texture& white();

  void clear() noexcept;

private:
  struct PrefetchRequest {
    std::string key;
    std::string asset;
    std::filesystem::path file;
  };
  void beginPrefetch(std::vector<PrefetchRequest> requested);
  [[nodiscard]] bool failed(const std::string& key) const;
  void markFailed(const std::string& key);
  gl::Texture* store(const std::string& key, Image image, bool white);
  gl::Texture* defer(const std::string& key, Image image, const std::filesystem::path& source = {});

  std::filesystem::path assetRoot_;
  // Decoded but not yet uploaded images, keyed the same way as the textures. Filled by
  // prefetchAssets so the startup load only has to upload.
  std::unordered_map<std::string, Image> decoded_;
  std::vector<std::thread> prefetchThreads_;
  std::vector<std::future<void>> atlasWriters_;
  mutable std::mutex prefetchMutex_;
  std::unordered_set<std::string> prefetching_;
  std::unordered_set<std::string> failed_;
  std::atomic<std::size_t> prefetchPending_{0};
  struct DeferredUpload {
    Image image;
    gl::Texture* texture{};
    std::size_t nextRow{};
    std::filesystem::path source;
  };
  std::unordered_map<std::string, gl::Texture> textures_;
  std::unordered_map<std::string, DeferredUpload> deferred_;
  std::unordered_map<std::string, AnimatedTexture> animated_;
  gl::Texture white_;
};

} // namespace rechigros::render::asset
