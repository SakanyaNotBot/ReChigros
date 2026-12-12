#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <new>
#include <vector>

namespace rechigros::audio {

// Opt-in diagnostic of the PCM this app submits. Storage is allocated before
// device start and written to disk only after the device callback has stopped.
class OutputPcmProbe final {
public:
  bool open(const std::filesystem::path& path, std::uint32_t rate) {
    if (path.empty() || !rate) return false;
    std::error_code error;
    if (std::filesystem::exists(path, error) || error) return false;
    try {
      samples_.resize(static_cast<std::size_t>(rate) * 2 * 30);
      path_ = path;
    } catch (const std::bad_alloc&) { samples_.clear(); return false; }
    used_ = 0;
    return true;
  }
  void append(const float* stereo, std::uint32_t frames) noexcept {
    const auto count = std::min(samples_.size() - used_, static_cast<std::size_t>(frames) * 2);
    if (count) { std::copy_n(stereo, count, samples_.data() + used_); used_ += count; }
  }
  void close() {
    if (used_ && !path_.empty()) {
      std::ofstream file(path_, std::ios::binary);
      if (file) file.write(reinterpret_cast<const char*>(samples_.data()),
          static_cast<std::streamsize>(used_ * sizeof(float)));
    }
    std::vector<float>().swap(samples_);
    used_ = 0;
    path_.clear();
  }
private:
  std::filesystem::path path_;
  std::vector<float> samples_;
  std::size_t used_{};
};

} // namespace rechigros::audio
