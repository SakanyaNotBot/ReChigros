#include "rechigros/render/fx/ClickEffectField.hpp"

#include "rechigros/game/Chart.hpp"
#include "rechigros/game/ClickEffectItem.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/game/JudgeLine.hpp"
#include "rechigros/game/Note.hpp"
#include "rechigros/render/batch/SpriteBatch.hpp"
#include "rechigros/render/fx/HitEffect.hpp"
#include "rechigros/render/fx/HitEffectMotion.hpp"
#include "rechigros/render/gl/Texture.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>

namespace rechigros::render::fx {
namespace {
constexpr float kPi = 3.14159265358979323846F;
} // namespace

float ClickEffectField::dragIntegral(float u) noexcept {
  return fx::particleDragIntegral(u);
}

float ClickEffectField::particleTravel(float speed, float p) noexcept {
  return fx::particleTravel(speed, p);
}

float ClickEffectField::particleSize(float p) noexcept {
  return fx::particleSize(p);
}

void ClickEffectField::reset(game::Chart& chart, double chartTimeSec) noexcept {
  cursor_ = static_cast<int>(std::lower_bound(chart.clickEffectsSorted.begin(), chart.clickEffectsSorted.end(),
      chartTimeSec, [](const auto& item, double time) { return item.timeSec < time; }) - chart.clickEffectsSorted.begin());
  for (auto& item : chart.clickEffectsSorted) {
    item.animStartCached = false;
    item.animStartSec = 0.0F;
    item.positionCached = false;
  }
}

void ClickEffectField::advance(game::Chart& chart, double chartTimeSec, double visualTimeSec,
    double duration, bool activate) noexcept {
  auto& effects = chart.clickEffectsSorted;
  while (cursor_ < static_cast<int>(effects.size())) {
    const auto& item = effects[static_cast<std::size_t>(cursor_)];
    if (item.timeSec > chartTimeSec) break;
    if (item.note != nullptr && item.note->isHold) { ++cursor_; continue; }
    if (!item.animStartCached || visualTimeSec - item.animStartSec <= duration) break;
    ++cursor_;
  }
  if (!activate) return;
  for (int i = cursor_; i < static_cast<int>(effects.size()); ++i) {
    auto& item = effects[static_cast<std::size_t>(i)];
    if (item.timeSec > chartTimeSec) break;
    if ((item.note != nullptr && item.note->isHold) || item.animStartCached) continue;
    item.animStartCached = true;
    item.animStartSec = static_cast<float>(visualTimeSec);
  }
}

void ClickEffectField::draw(game::Chart& chart, batch::SpriteBatch& out,
    const math::Mat4& projection, gl::Texture& sheet, const gl::Texture& whiteTexture,
    double chartTimeSec, double visualTimeSec, float stageX, float stageY, float stageWidth,
    float stageHeight, float noteWidth, const HitEffectAtlas& atlas, const HitEffectStyle& style,
    const HitEffectSkin& skin, bool mirrorU, bool activate) {
  auto& effects = chart.clickEffectsSorted;
  if (effects.empty() || !sheet.valid()) return;

  const int frames = std::max(1, atlas.frames());
  const int columns = std::max(1, atlas.columns);
  const int rows = std::max(1, atlas.rows);
  const double duration = std::max(1.0e-3F, style.duration);
  const float stageAspect = stageHeight > 1.0e-6F ? stageWidth / stageHeight : 16.0F / 9.0F;

  // A hold is shown by its head and body events instead: the pre-rolled click burst would put a
  // second, differently positioned effect on the same hit. Reference-autoplay skips it outright.
  const auto skipHold = [](const game::ClickEffectItem& item) {
    return item.note != nullptr && item.note->isHold;
  };

  advance(chart, chartTimeSec, visualTimeSec, duration, activate);

  // Instances retain the authored order inside one submission.
  out.begin();
  for (int index = cursor_; index < static_cast<int>(effects.size()); ++index) {
    game::ClickEffectItem& item = effects[static_cast<std::size_t>(index)];
    if (item.timeSec > chartTimeSec) break;
    if (skipHold(item) || !item.animStartCached) continue;
    const double elapsed = visualTimeSec - item.animStartSec;
    if (elapsed < 0.0 || elapsed > duration) continue;
    if (item.note == nullptr || item.note->master == nullptr) continue;

    const float progress = hitEffectProgress(static_cast<float>(elapsed / duration));
    int frame = static_cast<int>(std::floor(progress * static_cast<float>(frames)));
    frame = std::clamp(frame, 0, frames - 1);
    const int column = frame % columns;
    const int row = frame / columns;
    const float effectSize = noteWidth * style.spriteScale * style.sizeScale
        * hitEffectFrameScale(static_cast<int>(std::floor(progress * 30.0F)));
    const float halfU = 0.5F / static_cast<float>(sheet.width());
    const float halfV = 0.5F / static_cast<float>(sheet.height());
    const float u0 = static_cast<float>(column) / static_cast<float>(columns) + halfU;
    const float u1 = static_cast<float>(column + 1) / static_cast<float>(columns) - halfU;
    const float v0 = static_cast<float>(row) / static_cast<float>(rows) + halfV;
    const float v1 = static_cast<float>(row + 1) / static_cast<float>(rows) - halfV;

    if (!item.positionCached) {
      const game::Note& note = *item.note;
      const auto state = note.master->fillState(item.timeSec, stageAspect);
      const float lineX = stageX + state.xNorm * stageWidth;
      const float lineY = stageY + state.yNorm * stageHeight;
      const double radians = static_cast<double>(state.rotateDeg) * kPi / 180.0;
      const float cosLine = static_cast<float>(std::cos(radians));
      const float sinLine = static_cast<float>(std::sin(radians));
      item.cachedLineRotDeg = state.rotateDeg + (note.isAbove ? 0.0F : 180.0F);
      const float offsetX = static_cast<float>(note.positionX * game::PGR_WIDTH * stageWidth);
      const float transYPx = static_cast<float>(note.yOffset * stageHeight);
      const float dirX = note.isAbove ? sinLine : -sinLine;
      const float dirY = note.isAbove ? -cosLine : cosLine;
      item.cachedScreenX = lineX + offsetX * cosLine + transYPx * dirX;
      item.cachedScreenY = lineY + offsetX * sinLine + transYPx * dirY;
      item.positionCached = true;
    }

    // A hold keeps the perfect palette once its head was hit perfectly.
    const bool perfectPalette = !item.note->isHold || item.note->holdPerfect;
    const float baseR = perfectPalette ? skin.perfectRed : skin.goodRed;
    const float baseG = perfectPalette ? skin.perfectGreen : skin.goodGreen;
    const float baseB = perfectPalette ? skin.perfectBlue : skin.goodBlue;
    const float alpha = perfectPalette ? skin.perfectAlpha : skin.goodAlpha;
    // A per-note tint replaces the palette entirely.
    const bool forceTint = item.note->hasHitEffectTint;
    const float tintR = (style.tinted || forceTint)
        ? (forceTint ? item.note->hitEffectR : baseR) : 1.0F;
    const float tintG = (style.tinted || forceTint)
        ? (forceTint ? item.note->hitEffectG : baseG) : 1.0F;
    const float tintB = (style.tinted || forceTint)
        ? (forceTint ? item.note->hitEffectB : baseB) : 1.0F;
    const float rotation = style.rotateSheet ? item.cachedLineRotDeg : 0.0F;

    // The sheet is uploaded top-down, so the mirror is undone in the horizontal axis only.
    out.addQuad(item.cachedScreenX, item.cachedScreenY, effectSize, effectSize, rotation, tintR,
        tintG, tintB, alpha, mirrorU ? u1 : u0, v0, mirrorU ? u0 : u1, v1);
  }
  if (!out.empty()) out.flushSheet(projection, sheet);

  if (!style.showParticles) return;
  const float worldPx = noteWidth * kHitEffectPrefabToNoteWidth;
  const float baseSize = noteWidth * kHitEffectParticleSize * style.sizeScale;
  out.begin();
  std::optional<ParticleTravelFrame> travelFrame;
  std::uint32_t travelProgressBits{};
  float cachedParticleSize{};
  float cachedParticleAlpha{};
  for (int index = cursor_; index < static_cast<int>(effects.size()); ++index) {
    const game::ClickEffectItem& item = effects[static_cast<std::size_t>(index)];
    if (item.timeSec > chartTimeSec) break;
    if (skipHold(item)) continue;
    if (!item.animStartCached || !item.positionCached) continue;
    const double elapsed = visualTimeSec - item.animStartSec;
    if (elapsed < 0.0 || elapsed > duration) continue;
    if (item.note == nullptr) continue;

    const float progress = hitEffectProgress(static_cast<float>(elapsed / duration));
    const auto progressBits = std::bit_cast<std::uint32_t>(progress);
    if (!travelFrame || travelProgressBits != progressBits) {
      travelFrame.emplace(progress);
      travelProgressBits = progressBits;
      cachedParticleAlpha = 1.0F - progress;
      cachedParticleSize = baseSize * particleSize(progress);
    }
    const float alpha = cachedParticleAlpha;
    const float size = cachedParticleSize;
    const bool perfectPalette = !item.note->isHold || item.note->holdPerfect;
    const bool forceTint = item.note->hasHitEffectTint;
    const bool customPalette = perfectPalette ? skin.perfectFromSkin : skin.goodFromSkin;
    const float* palette = forceTint
        ? &item.note->hitEffectR
        : (customPalette ? (perfectPalette ? &skin.perfectRed : &skin.goodRed)
                         : (perfectPalette ? game::PERFECT_COLOR : game::GOOD_COLOR));
    const float red = palette[0];
    const float green = palette[1];
    const float blue = palette[2];

    const auto travelDistances = travelFrame->travelFour(item.effectSpeed);
    for (int part = 0; part < item.numOfParts; ++part) {
      const auto slot = static_cast<std::size_t>(part);
      const float travel = travelDistances[slot];
      const float radius = (item.effectR0[slot] + travel) * worldPx * style.sizeScale;
      out.addQuad(item.cachedScreenX + radius * item.effectDirX[slot],
          item.cachedScreenY + radius * item.effectDirY[slot], size, size, 0.0F, red, green, blue,
          alpha, 0.0F, 0.0F, 1.0F, 1.0F);
    }
  }
  if (!out.empty()) out.flushWhite(projection, whiteTexture);
}

} // namespace rechigros::render::fx
