#include "RpeNoiseMaterial.hpp"

#include "rechigros/game/RpeCamera.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace rechigros::render::fx {
namespace {

struct Shape {
  std::array<game::RpeNoisePoint, 4> points;
  bool invert{};
  game::RpeNoiseState state{};
  game::RpeNoiseSample sample;
  const game::RpeNoiseArea* area{};
};

} // namespace

const std::vector<RpeNoiseTouchSample>& RpeNoiseTouchTimeline::update(
    const std::vector<RpeNoiseTouch>& touches, double seconds, double releaseDuration, bool admitNew) {
  if (seconds < lastSeconds) reset();
  lastSeconds = seconds;
  for (auto& slot : slots_) {
    slot.seen = false;
    if (!slot.occupied) continue;
    const double progress = std::clamp((seconds - slot.start) / 0.1, 0.0, 1.0);
    slot.scale = static_cast<float>(slot.startScale + (slot.endScale - slot.startScale) * progress);
    if (!slot.held && seconds - slot.release > std::max(0.0, releaseDuration)) slot.occupied = false;
  }
  for (const auto& touch : touches) {
    auto found = std::find_if(slots_.begin(), slots_.end(),
        [&](const Slot& slot) { return slot.occupied && slot.id == touch.id; });
    if (found == slots_.end()) {
      if (!admitNew) continue;
      found = std::find_if(slots_.begin(), slots_.end(), [](const Slot& slot) { return !slot.occupied; });
    }
    if (found == slots_.end()) continue;
    if (!found->occupied) {
      *found = {};
      found->occupied = true;
      found->id = touch.id;
      found->start = seconds;
      found->startScale = 0.0F;
      found->endScale = 1.0F;
      found->scale = 0.0F;
    } else if (!found->held) {
      // The same finger came back before the release animation retired its slot. Grow it
      // from the current scale again; leaving endScale at zero would fade a held touch out.
      found->held = true;
      found->start = seconds;
      found->startScale = found->scale;
      found->endScale = 1.0F;
    }
    found->x = touch.x;
    found->y = touch.y;
    found->held = true;
    found->seen = true;
  }
  for (auto& slot : slots_) {
    if (slot.occupied && !slot.seen && slot.held) {
      slot.held = false;
      slot.release = seconds;
      slot.start = seconds;
      slot.startScale = slot.scale;
      slot.endScale = 0.0F;
    }
  }
  std::vector<const Slot*> ordered;
  for (const auto& slot : slots_) if (slot.occupied) ordered.push_back(&slot);
  std::sort(ordered.begin(), ordered.end(), [](const Slot* a, const Slot* b) { return a->id < b->id; });
  samples_.clear();
  for (const Slot* slot : ordered) {
    samples_.push_back({slot->x, slot->y,
        static_cast<float>(seconds - (slot->held ? slot->start : slot->release)), slot->scale,
        slot->held});
  }
  return samples_;
}

bool RpeNoiseTouchTimeline::contains(std::int64_t id) const noexcept {
  return std::any_of(slots_.begin(), slots_.end(), [id](const Slot& slot) {
    return slot.occupied && slot.id == id;
  });
}

void RpeNoiseTouchTimeline::reset() {
  slots_ = {};
  samples_.clear();
  lastSeconds = -1.0e300;
}

RpeNoiseCoverage buildRpeNoiseCoverage(int width, int height,
    const std::vector<game::RpeNoiseArea>& areas, const std::string& layerId, double seconds,
    float stageX, float stageY, float stageWidth, float stageHeight, bool singleInversion,
    const game::RpeCameraFrame* camera, float cameraViewScale,
    const std::vector<game::RpeNoiseRuntime>* runtimes, float viewportWidth, float viewportHeight,
    const RpeNoiseRasterGrid* grid) {
  RpeNoiseCoverage result;
  result.width = std::max(1, width);
  result.height = std::max(1, height);
  width = result.width;
  height = result.height;
  const std::size_t count = static_cast<std::size_t>(width) * height;
  result.skin.resize(count * 4U, 0U);
  result.active.resize(count, 0U);
  result.base.resize(count * 4U, 0U);
  result.aux.resize(count * 4U, 0U);
  std::vector<Shape> shapes;
  for (std::size_t index = 0; index < areas.size(); ++index) {
    const auto& area = areas[index];
    if (area.layerId != layerId || seconds < area.appear || seconds >= area.disappear) continue;
    auto sample = runtimes != nullptr ? (*runtimes)[index].sample(seconds)
        : game::RpeNoiseRuntime(area).sample(seconds);
    if (sample.state == game::RpeNoiseState::HiddenBefore ||
        sample.state == game::RpeNoiseState::HiddenAfter ||
        sample.scaleX == 0.0 || sample.scaleY == 0.0 ||
        area.left == area.right || area.bottom == area.top) continue;
    const auto display = game::rpeNoiseDisplaySample(sample, stageWidth / stageHeight);
    shapes.push_back({display.points, area.invert, sample.state, display, &area});
  }
  std::vector<float> sampleX(width), sampleY(height);
  for (int x = 0; x < width; ++x) {
    sampleX[x] = x + 0.5F;
    if (grid != nullptr) {
      const float source = (x + 0.5F - grid->paddingX) / grid->width * stageWidth;
      sampleX[x] = grid->paddingX + (std::floor(source) + 0.5F) * grid->width / stageWidth;
    }
  }
  for (int y = 0; y < height; ++y) {
    sampleY[y] = y + 0.5F;
    if (grid != nullptr) {
      const float source = (grid->height + grid->paddingY - y - 0.5F) / grid->height * stageHeight;
      sampleY[y] = grid->paddingY + (stageHeight - std::floor(source) - 0.5F) * grid->height / stageHeight;
    }
  }
  const float viewWidth = viewportWidth > 0.0F ? viewportWidth : stageWidth;
  const float viewHeight = viewportHeight > 0.0F ? viewportHeight : stageHeight;
  const float displayScale = std::max(stageWidth / 1350.0F, stageHeight / 900.0F);
  std::vector<std::optional<std::array<double, 2>>> plane;
  if (camera != nullptr && camera->active) {
    plane.resize(count);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        auto point = camera->planeAt(sampleX[x] * viewWidth / width - stageX,
            sampleY[y] * viewHeight / height - stageY, stageWidth, stageHeight, cameraViewScale);
        if (point) {
          (*point)[0] *= cameraViewScale / displayScale;
          (*point)[1] *= cameraViewScale / displayScale;
        }
        plane[static_cast<std::size_t>(y) * width + x] = point;
      }
    }
  }
  const int stride = width + 1;
  std::array<std::vector<int>, 1> normal, inverted;
  normal[0].resize(stride * height);
  inverted[0].resize(stride * height);
  std::array<std::vector<std::uint8_t>, 3> covered;
  for (auto& plane : covered) plane.resize(count);
  const bool perspective = camera != nullptr && camera->active;
  constexpr int kGroupOrder[3] = {1, 2, 0};
  for (const int group : kGroupOrder) {
    for (auto& plane : normal) std::fill(plane.begin(), plane.end(), 0);
    for (auto& plane : inverted) std::fill(plane.begin(), plane.end(), 0);
    for (const auto& shape : shapes) {
      const bool eligible = group == 0 ? shape.state == game::RpeNoiseState::Active
          : group == 1 ? shape.state != game::RpeNoiseState::Active
          : shape.state == game::RpeNoiseState::Ready;
      if (!eligible) continue;
      auto& diff = shape.invert ? inverted[0] : normal[0];
      if (perspective) {
        for (int y = 0; y < height; ++y) {
          for (int x = 0; x < width; ++x) {
            const auto& point = plane[static_cast<std::size_t>(y) * width + x];
            if (!point || !game::rpeNoiseContains(*shape.area, shape.sample,
                    {(*point)[0], (*point)[1]})) continue;
            ++diff[y * stride + x];
            --diff[y * stride + x + 1];
          }
        }
        continue;
      }
      std::array<game::RpeNoisePoint, 4> points;
      float low = std::numeric_limits<float>::max();
      float high = std::numeric_limits<float>::lowest();
      for (int i = 0; i < 4; ++i) {
        const auto& point = shape.points[i];
        const double x = stageWidth * 0.5 + point.x * displayScale;
        const double y = stageHeight * 0.5 - point.y * displayScale;
        if (x < stageX) result.guardSides |= 1;
        if (x > stageWidth - stageX) result.guardSides |= 2;
        if (y > stageHeight - stageY) result.guardSides |= 4;
        if (y < stageY) result.guardSides |= 8;
        points[i] = {stageX + x, stageY + y};
        points[i].x *= width / viewWidth;
        points[i].y *= height / viewHeight;
        low = std::min(low, static_cast<float>(points[i].y));
        high = std::max(high, static_cast<float>(points[i].y));
      }
      const int firstY = static_cast<int>(std::lower_bound(sampleY.begin(), sampleY.end(), low) - sampleY.begin());
      const int lastY = static_cast<int>(std::lower_bound(sampleY.begin(), sampleY.end(), high) - sampleY.begin());
      for (int y = firstY; y < lastY; ++y) {
        float start = std::numeric_limits<float>::max();
        float end = std::numeric_limits<float>::lowest();
        const float py = sampleY[y];
        for (int i = 0; i < 4; ++i) {
          const auto& a = points[i];
          const auto& b = points[(i + 1) % 4];
          if (!((a.y <= py && b.y > py) || (b.y <= py && a.y > py))) continue;
          const float x = a.x + (b.x - a.x) * (py - a.y) / (b.y - a.y);
          start = std::min(start, x);
          end = std::max(end, x);
        }
        if (start > end) continue;
        const int first = static_cast<int>(std::lower_bound(sampleX.begin(), sampleX.end(), start) - sampleX.begin());
        const int last = static_cast<int>(std::lower_bound(sampleX.begin(), sampleX.end(), end) - sampleX.begin());
        if (first >= last) continue;
        ++diff[y * stride + first];
        --diff[y * stride + last];
      }
    }
    for (int y = 0; y < height; ++y) {
      int n = 0, inv = 0;
      for (int x = 0; x < width; ++x) {
        n += normal[0][y * stride + x];
        inv += inverted[0][y * stride + x];
        const bool hasInversion = singleInversion ? inv == 1 : (inv & 1) != 0;
        const bool has = (n > 0) != hasInversion;
        const std::size_t pixel = static_cast<std::size_t>(y) * width + x;
        if (n > 0) result.skin[pixel * 4U] |= 1U << (group * 2);
        if (hasInversion) result.skin[pixel * 4U] |= 2U << (group * 2);
        if (!has) continue;
        if (group == 0) {
          for (auto& plane : covered) plane[pixel] = 0;
          covered[0][pixel] = 255;
        } else if (group == 2) {
          covered[2][pixel] = 255;
          covered[1][pixel] = 255;
        } else {
          covered[1][pixel] = 255;
        }
      }
    }
  }
  for (std::size_t pixel = 0; pixel < count; ++pixel) {
    const auto i = pixel * 4U;
    result.active[pixel] = covered[0][pixel];
    result.base[i + 3] = covered[1][pixel];
    result.aux[i] = covered[2][pixel];
    result.aux[i + 2] = covered[1][pixel];
    result.skin[i + 3] = 255;
    result.empty = result.empty && covered[2][pixel] == 0 && covered[1][pixel] == 0 &&
        covered[0][pixel] == 0;
  }
  return result;
}

} // namespace rechigros::render::fx
