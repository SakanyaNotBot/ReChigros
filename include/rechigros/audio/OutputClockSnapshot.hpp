#pragma once

#include <atomic>
#include <cstdint>

namespace rechigros::audio {

struct OutputClockSample {
  double frame{};
  double bufferFrames{};
  double lastMusicFrame{};
  std::int64_t sampledNs{};
  std::uint64_t generation{};
  std::uint32_t rate{};
  bool deviceClock{};

  [[nodiscard]] bool freshAt(std::int64_t now, std::uint64_t expectedGeneration) const noexcept {
    // The control thread samples a live stream every 8 ms. A blocked or retired stream
    // must not keep extrapolating its last timestamp across a longer interruption.
    return rate != 0 && sampledNs != 0 && generation == expectedGeneration && now >= sampledNs
        && now - sampledNs <= 50'000'000;
  }

  [[nodiscard]] double frameAt(std::int64_t now) const noexcept {
    return frame + static_cast<double>(now - sampledNs) * 1.0e-9 * rate;
  }
};

// One writer (the output control thread), multiple nonblocking readers.
class OutputClockSnapshot final {
public:
  void publish(const OutputClockSample& sample) noexcept {
    sequence_.fetch_add(1);
    frame_.store(sample.frame);
    bufferFrames_.store(sample.bufferFrames);
    lastMusicFrame_.store(sample.lastMusicFrame);
    sampledNs_.store(sample.sampledNs);
    generation_.store(sample.generation);
    rate_.store(sample.rate);
    deviceClock_.store(sample.deviceClock);
    sequence_.fetch_add(1);
  }

  [[nodiscard]] OutputClockSample read() const noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
      const auto sequence = sequence_.load();
      if (sequence & 1U) continue;
      OutputClockSample sample{frame_.load(), bufferFrames_.load(), lastMusicFrame_.load(),
          sampledNs_.load(), generation_.load(), rate_.load(), deviceClock_.load()};
      if (sequence_.load() == sequence) return sample;
    }
    return {};
  }

private:
  std::atomic<std::uint32_t> sequence_{0};
  std::atomic<double> frame_{0.0}, bufferFrames_{0.0}, lastMusicFrame_{0.0};
  std::atomic<std::int64_t> sampledNs_{0};
  std::atomic<std::uint64_t> generation_{0};
  std::atomic<std::uint32_t> rate_{0};
  std::atomic<bool> deviceClock_{false};
};

} // namespace rechigros::audio
