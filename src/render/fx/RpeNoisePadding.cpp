#include "rechigros/render/fx/RpeNoisePass.hpp"

#include <algorithm>
#include <cmath>

namespace rechigros::render::fx {

RpeNoisePadding parseRpeNoisePadding(const nlohmann::json* channel, const nlohmann::json* config) {
  RpeNoisePadding result;
  const nlohmann::json* spec = nullptr;
  if (channel != nullptr) {
    if (const auto it = channel->find("padding"); it != channel->end()) spec = &*it;
  }
  if (spec == nullptr && config != nullptr) {
    if (const auto it = config->find("padding"); it != config->end()) spec = &*it;
  }
  if (spec == nullptr) { result.pixels = 32.0F; return result; }
  if (spec->is_number()) {
    const double value = spec->get<double>();
    if (!std::isfinite(value) || value < 0.0 || value > 2048.0) result.valid = false;
    else result.pixels = static_cast<float>(value);
    return result;
  }
  if (!spec->is_object()) { result.valid = false; return result; }
  for (const auto& [key, amount] : spec->items()) {
    if (key == "screen" || key == "geometryOnly") {
      if (!amount.is_boolean()) { result.valid = false; return result; }
      if (key == "screen") result.screen = amount.get<bool>();
      else result.geometryOnly = amount.get<bool>();
    } else if (key == "pixels" || key == "screenWidth" || key == "screenHeight") {
      if (!amount.is_number()) { result.valid = false; return result; }
      const double value = amount.get<double>();
      const double limit = key == "pixels" ? 2048.0 : 1.0;
      if (!std::isfinite(value) || value < 0.0 || value > limit) { result.valid = false; return result; }
      if (key == "pixels") result.pixels = static_cast<float>(value);
      else if (key == "screenWidth") result.screenWidth = static_cast<float>(value);
      else result.screenHeight = static_cast<float>(value);
    } else { result.valid = false; return result; }
  }
  return result;
}

std::array<int, 2> rpeNoisePaddingPixels(const RpeNoisePadding& padding, int width, int height) {
  const auto axis = [](float pixels, float fraction, int size) {
    return static_cast<int>(std::ceil(static_cast<double>(pixels) + static_cast<double>(size) * fraction));
  };
  return {axis(padding.pixels, padding.screenWidth, width), axis(padding.pixels, padding.screenHeight, height)};
}

RpeNoiseTargetFrame rpeNoiseTargetFrame(int screenWidth, int screenHeight, int logicalWidth,
    int logicalHeight, int padX, int padY) {
  RpeNoiseTargetFrame frame;
  frame.logicalWidth = std::max(1, logicalWidth);
  frame.logicalHeight = std::max(1, logicalHeight);
  frame.padX = static_cast<int>(std::ceil(static_cast<double>(padX) * frame.logicalWidth / std::max(1, screenWidth)));
  frame.padY = static_cast<int>(std::ceil(static_cast<double>(padY) * frame.logicalHeight / std::max(1, screenHeight)));
  frame.width = frame.logicalWidth + 2 * frame.padX;
  frame.height = frame.logicalHeight + 2 * frame.padY;
  if (frame.padX || frame.padY) {
    frame.sampleRect[0] = static_cast<float>(frame.padX) / frame.width;
    frame.sampleRect[1] = static_cast<float>(frame.padY) / frame.height;
    frame.sampleRect[2] = static_cast<float>(frame.logicalWidth) / frame.width;
    frame.sampleRect[3] = static_cast<float>(frame.logicalHeight) / frame.height;
    frame.outputRect[0] = -static_cast<float>(frame.padX) / frame.logicalWidth;
    frame.outputRect[1] = -static_cast<float>(frame.padY) / frame.logicalHeight;
    frame.outputRect[2] = static_cast<float>(frame.width) / frame.logicalWidth;
    frame.outputRect[3] = static_cast<float>(frame.height) / frame.logicalHeight;
  }
  return frame;
}

} // namespace rechigros::render::fx
