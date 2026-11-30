#pragma once

#include <cmath>
#include <cstddef>

namespace rechigros::app {

// Counts completed presentations over wall time. Averaging instantaneous reciprocals
// overweights short frames when the compositor alternates short and long waits.
class FrameRateCounter final {
public:
  void reset() noexcept { *this = FrameRateCounter{}; }

  void presented(double nowSec) noexcept {
    if (!std::isfinite(nowSec)) return;
    if (!valid_ || nowSec < previousSec_) {
      windowSec_ = previousSec_ = nowSec;
      frames_ = 0;
      fps_ = 0.0F;
      valid_ = true;
      return;
    }
    if (nowSec == previousSec_) return;
    previousSec_ = nowSec;
    ++frames_;
    const double duration = nowSec - windowSec_;
    if (duration >= 0.5) {
      fps_ = static_cast<float>(static_cast<double>(frames_) / duration);
      windowSec_ = nowSec;
      frames_ = 0;
    }
  }

  [[nodiscard]] float fps() const noexcept { return fps_; }

private:
  double windowSec_{};
  double previousSec_{};
  std::size_t frames_{};
  float fps_{};
  bool valid_{};
};

} // namespace rechigros::app
