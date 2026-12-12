#include "rechigros/render/batch/SpriteBatch.hpp"

#include <cmath>

// CPU-only sprite batch for headless geometry tests. It records the same instance
// layout as the real batch but never touches GL, so the note passes can be exercised
// without a render context. Link this into the geometry test target instead of the
// real SpriteBatch translation unit.

namespace rechigros::render::batch {

SpriteBatch::SpriteBatch() = default;

SpriteBatch::~SpriteBatch() { delete[] buffer_; }

void SpriteBatch::release() noexcept {
  delete[] buffer_;
  buffer_ = nullptr;
  count_ = 0;
}

void SpriteBatch::begin() noexcept {
  count_ = 0;
  extraTextureCount_ = 0;
  allocFailure_ = false;
}

void SpriteBatch::discard() noexcept { count_ = 0; }

bool SpriteBatch::ensureBuffers() noexcept {
  if (buffer_ == nullptr) buffer_ = new SpriteInstance[MAX_BATCH_SPRITES];
  return buffer_ != nullptr;
}

bool SpriteBatch::addQuad(float centerX, float centerY, float width, float height,
    float rotationDeg, float red, float green, float blue, float alpha,
    float u0, float v0, float u1, float v1) {
  if (allocFailure_ || !ensureBuffers() || count_ >= MAX_BATCH_SPRITES) return false;
  SpriteInstance& instance = buffer_[count_++];
  instance.centerX = centerX;
  instance.centerY = centerY;
  instance.width = width;
  instance.height = height;
  const float radians = rotationDeg * 3.14159265358979323846F / 180.0F;
  instance.rotationCos = std::cos(radians);
  instance.rotationSin = std::sin(radians);
  instance.u0 = u0;
  instance.v0 = v0;
  instance.u1 = u1;
  instance.v1 = v1;
  instance.red = red;
  instance.green = green;
  instance.blue = blue;
  instance.alpha = alpha;
  instance.textureSelect = 0.0F;
  instance.shear = 0.0F;
  return true;
}

bool SpriteBatch::addQuadSheared(float centerX, float centerY, float width, float height,
    float rotationDeg, float shear, float red, float green, float blue, float alpha,
    float u0, float v0, float u1, float v1) {
  const int previous = count_;
  if (!addQuad(centerX, centerY, width, height, rotationDeg, red, green, blue, alpha,
      u0, v0, u1, v1)) {
    return false;
  }
  if (count_ > previous && std::isfinite(shear)) buffer_[count_ - 1].shear = shear;
  return true;
}

bool SpriteBatch::addQuadSelect(float centerX, float centerY, float width, float height,
    float rotationDeg, float red, float green, float blue, float alpha,
    float u0, float v0, float u1, float v1, float textureSelect) {
  const int previous = count_;
  if (!addQuad(centerX, centerY, width, height, rotationDeg, red, green, blue, alpha,
      u0, v0, u1, v1)) {
    return false;
  }
  if (count_ > previous) buffer_[count_ - 1].textureSelect = textureSelect;
  return true;
}

} // namespace rechigros::render::batch
