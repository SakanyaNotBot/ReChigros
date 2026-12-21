#pragma once

#include "rechigros/game/RpeNoiseArea.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rechigros::game { struct RpeCameraFrame; }

namespace rechigros::render::fx {

struct RpeNoiseTouch {
  std::int64_t id{-1};
  float x{};
  float y{};
};

struct RpeNoiseTouchSample {
  float x{};
  float y{};
  float age{};
  float scale{1.0F};
  bool held{};
};

class RpeNoiseTouchTimeline final {
public:
  const std::vector<RpeNoiseTouchSample>& update(const std::vector<RpeNoiseTouch>& touches,
      double seconds, double releaseDuration, bool admitNew = true);
  [[nodiscard]] bool contains(std::int64_t id) const noexcept;
  [[nodiscard]] bool empty() const noexcept { return samples_.empty(); }
  void reset();

private:
  struct Slot {
    std::int64_t id{-1};
    float x{}, y{};
    double start{}, release{};
    float startScale{}, endScale{}, scale{};
    bool held{};
    bool seen{};
    bool occupied{};
  };
  std::array<Slot, 32> slots_;
  std::vector<RpeNoiseTouchSample> samples_;
  double lastSeconds{-1.0e300};
};

struct RpeNoiseCoverage {
  int width{}, height{};
  bool empty{true};
  unsigned guardSides{};
  std::vector<std::uint8_t> skin;
  std::vector<std::uint8_t> active;
  std::vector<std::uint8_t> base;
  std::vector<std::uint8_t> aux;
};

struct RpeNoiseRasterGrid {
  int width{}, height{};
  int paddingX{}, paddingY{};
};

RpeNoiseCoverage buildRpeNoiseCoverage(int width, int height,
    const std::vector<game::RpeNoiseArea>& areas, const std::string& layerId, double seconds,
    float stageX, float stageY, float stageWidth, float stageHeight, bool singleInversion,
    const game::RpeCameraFrame* camera, float cameraViewScale,
    const std::vector<game::RpeNoiseRuntime>* runtimes = nullptr,
    float viewportWidth = 0.0F, float viewportHeight = 0.0F,
    const RpeNoiseRasterGrid* grid = nullptr);

} // namespace rechigros::render::fx
