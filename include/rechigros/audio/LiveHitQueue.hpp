#pragma once

#include "rechigros/audio/Decoder.hpp"
#include "rechigros/audio/EventQueue.hpp"
#include "rechigros/audio/Mixer.hpp"

#include <array>
#include <cstdint>

namespace rechigros::audio {

// One publication per judgement frame. A callback can see either the whole chord or
// none of it. PCM is pinned by the engine's exclusive bank-swap window.
struct LiveHitBatch {
  struct Hit { const AudioBuffer* bank{}; int noteIndex{-1}; };
  std::array<Hit, mixer::EffectVoices::kCapacity> hits{};
  std::uint32_t count{};
  std::uint64_t epoch{}, serial{};
  std::int64_t submittedNs{};

  void add(const AudioBuffer* bank, int index) noexcept {
    if (!bank || count == hits.size()) return;
    for (std::uint32_t i = 0; i < count; ++i) if (index >= 0 && hits[i].noteIndex == index) return;
    hits[count++] = {bank, index};
  }
};

class LiveHitQueue final {
public:
  bool submit(const LiveHitBatch& batch) noexcept {
    return batch.count && batch.count <= batch.hits.size() && queue_.push(batch);
  }

  template<class Fill>
  bool fill(Fill fillBatch) noexcept {
    return queue_.tryWrite([&](LiveHitBatch& batch) {
      batch.count = 0;
      fillBatch(batch);
      return batch.count != 0;
    });
  }

  void clear() noexcept { queue_.clear(); }

  void discardBefore(std::uint64_t epoch) noexcept {
    for (std::uint32_t i = 0; i < Queue::kUsableCapacity; ++i) {
      if (!queue_.consume([epoch](const LiveHitBatch& batch) { return batch.epoch < epoch; })) break;
    }
  }

  template<class Started>
  void startDue(std::uint64_t epoch, mixer::EffectVoices& voices, Started started) noexcept {
    for (std::uint32_t i = 0; i < Queue::kUsableCapacity; ++i) {
      if (!queue_.consume([&](const LiveHitBatch& batch) {
            if (batch.epoch > epoch) return false;
            if (batch.epoch == epoch) {
              for (std::uint32_t j = 0; j < batch.count; ++j) {
                const auto& bank = *batch.hits[j].bank;
                voices.start(bank.data(), bank.frameCount());
              }
              started(batch);
            }
            return true;
          })) break;
    }
  }
private:
  using Queue = EventQueue<LiveHitBatch, 64>;
  Queue queue_;
};

} // namespace rechigros::audio
