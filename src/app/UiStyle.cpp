#include "rechigros/app/UiStyle.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace rechigros::app::ui {
namespace {

constexpr int kGridLayers = 3;

bool g_backdropSuppressed = false;

ui::Point panelPoint(ui::Point topLeft, ui::Point bottomRight, float skew, int index) {
  const float x0 = topLeft.x;
  const float y0 = topLeft.y;
  const float x1 = bottomRight.x;
  const float y1 = bottomRight.y;
  switch (index) {
    case 0: return ui::Point(x0 + skew, y0);
    case 1: return ui::Point(x1, y0);
    case 2: return ui::Point(x1 - skew, y1);
    default: return ui::Point(x0, y1);
  }
}

ui::Color brighten(ui::Color color, int amount) {
  const int alpha = static_cast<int>((color >> ui::kAlphaShift) & 0xFFU);
  int red = static_cast<int>((color >> ui::kRedShift) & 0xFFU) + amount;
  int green = static_cast<int>((color >> ui::kGreenShift) & 0xFFU) + amount;
  int blue = static_cast<int>((color >> ui::kBlueShift) & 0xFFU) + amount;
  red = red > 255 ? 255 : red;
  green = green > 255 ? 255 : green;
  blue = blue > 255 ? 255 : blue;
  return ui::color(red, green, blue, alpha);
}

} // namespace

void drawBackdrop(ui::Paint* drawList, ui::Point size, double timeSec) {
  if (g_backdropSuppressed) return;
  if (drawList == nullptr || size.x <= 1.0F || size.y <= 1.0F) return;
  // Vertical gradient built from two multi-colour quads.
  const ui::Color top = ui::color(16, 19, 26, 255);
  const ui::Color middle = ui::color(21, 26, 35, 255);
  const ui::Color bottom = ui::color(13, 16, 22, 255);
  drawList->fillGradient(ui::Point(0.0F, 0.0F), ui::Point(size.x, size.y * 0.5F), top, top,
      middle, middle);
  drawList->fillGradient(ui::Point(0.0F, size.y * 0.5F), ui::Point(size.x, size.y), middle,
      middle, bottom, bottom);

  const ui::Point center(size.x * 0.5F, size.y * 0.5F);
  const float diagonal = std::sqrt(size.x * size.x + size.y * size.y);
  const float time = static_cast<float>(timeSec);
  for (int layer = 0; layer < kGridLayers; ++layer) {
    const float rotation = time * (0.012F + 0.004F * static_cast<float>(layer))
        + static_cast<float>(layer) * 0.62F;
    const float spacing = 96.0F + static_cast<float>(layer) * 34.0F;
    const int alpha = 26 - layer * 6;
    const ui::Color color = ui::color(150, 190, 220, alpha);
    for (int direction = 0; direction < 3; ++direction) {
      const float angle = rotation + static_cast<float>(direction) * 1.0471976F;
      const float dirX = std::cos(angle);
      const float dirY = std::sin(angle);
      const float normalX = -dirY;
      const float normalY = dirX;
      const int lineCount = static_cast<int>(diagonal / spacing) + 2;
      for (int line = -lineCount; line <= lineCount; ++line) {
        const float offset = static_cast<float>(line) * spacing;
        const float baseX = center.x + normalX * offset;
        const float baseY = center.y + normalY * offset;
        drawLine(drawList, ui::Point(baseX - dirX * diagonal, baseY - dirY * diagonal),
            ui::Point(baseX + dirX * diagonal, baseY + dirY * diagonal), color, 1.0F);
      }
    }
  }
}

void drawPanel(ui::Paint* drawList, ui::Point topLeft, ui::Point bottomRight, float skew, ui::Color fill,
    ui::Color border, float borderWidth, bool straightLeft, bool straightRight) {
  if (drawList == nullptr || bottomRight.x <= topLeft.x || bottomRight.y <= topLeft.y) return;
  ui::Point points[4];
  if (straightLeft) {
    points[0] = ui::Point(topLeft.x, topLeft.y);
    points[1] = ui::Point(bottomRight.x, topLeft.y);
    points[2] = ui::Point(bottomRight.x - skew, bottomRight.y);
    points[3] = ui::Point(topLeft.x, bottomRight.y);
  } else if (straightRight) {
    points[0] = ui::Point(topLeft.x + skew, topLeft.y);
    points[1] = ui::Point(bottomRight.x, topLeft.y);
    points[2] = ui::Point(bottomRight.x, bottomRight.y);
    points[3] = ui::Point(topLeft.x, bottomRight.y);
  } else {
    points[0] = ui::Point(topLeft.x + skew, topLeft.y);
    points[1] = ui::Point(bottomRight.x + skew, topLeft.y);
    points[2] = ui::Point(bottomRight.x, bottomRight.y);
    points[3] = ui::Point(topLeft.x, bottomRight.y);
  }
  drawList->fillPolygon(points, 4, fill);
  if (borderWidth > 0.0F) {
    drawList->polyline(points, 4, border, borderWidth, true);
  }
}

namespace {
std::string withoutVariationSelectors(const char* text) {
  if (text == nullptr) return {};
  std::string result(text);
  for (std::size_t at = 0; (at = result.find("\xEF\xB8\x8F", at)) != std::string::npos;) {
    result.erase(at, 3);
  }
  return result;
}
} // namespace

void drawText(ui::Paint* output, ui::Point position, float size, ui::Color tint, const char* text) {
  if (output && text) output->text(position, size, tint, withoutVariationSelectors(text));
}
void drawTextCentered(ui::Paint* output, ui::Point center, float size, ui::Color tint, const char* text) {
  if (!output || !text) return;
  const auto value = withoutVariationSelectors(text);
  const auto extent = ui::measureText(std::string_view(value), size);
  output->text({center.x - extent.x * 0.5F, center.y - extent.y * 0.5F}, size, tint, value);
}
ui::Point measureText(const char* text, float size) {
  return ui::measureText(std::string_view(withoutVariationSelectors(text)), size);
}

bool skewButton(const char* id, const char* label, ui::Point topLeft, ui::Point size, float textSize,
    float skew, ui::Color fill, ui::Color border, bool straightLeft, bool straightRight,
    bool accentEdge) {
  if (skew < 0.0F) skew = size.y * kSkewRatio;
  const ui::Point bottomRight(topLeft.x + size.x, topLeft.y + size.y);
  const auto state = ui::control(id, {topLeft, bottomRight});
  const bool pressed = state.pressed;
  const bool hovered = state.hovered;
  ui::Paint* drawList = ui::paint();
  const ui::Color actualFill = hovered ? brighten(fill, 16) : fill;
  drawPanel(drawList, topLeft, bottomRight, skew, actualFill, border, 1.0F, straightLeft,
      straightRight);
  if (accentEdge) {
    const ui::Color accent = rgba(kAccent);
    if (straightLeft) {
      drawLine(drawList, ui::Point(topLeft.x, topLeft.y), ui::Point(topLeft.x, bottomRight.y), accent,
          3.0F);
    } else {
      drawLine(drawList, ui::Point(bottomRight.x, topLeft.y),
          ui::Point(bottomRight.x - skew, bottomRight.y), accent, 3.0F);
    }
  }
  drawTextCentered(drawList, ui::Point((topLeft.x + bottomRight.x) * 0.5F + skew * 0.5F,
                        (topLeft.y + bottomRight.y) * 0.5F),
      textSize, rgba(kTextPrimary), label != nullptr ? label : "");
  return pressed;
}

bool iconButton(const char* id, std::uint64_t texture, ui::Point topLeft, ui::Point size,
    const char* tooltip, bool straightLeft, bool straightRight, bool accentEdge) {
  const float skew = size.y * kSkewRatio;
  const ui::Point bottomRight(topLeft.x + size.x, topLeft.y + size.y);
  const auto state = ui::control(id, {topLeft, bottomRight});
  const bool pressed = state.pressed;
  const bool hovered = state.hovered;
  ui::Paint* drawList = ui::paint();
  const ui::Color fill = hovered ? ui::color(42, 52, 66, 190) : ui::color(16, 23, 29, 134);
  drawPanel(drawList, topLeft, bottomRight, skew, fill, ui::color(255, 255, 255, 150), 1.0F,
      straightLeft, straightRight);
  if (accentEdge) {
    const ui::Color accent = rgba(kAccent);
    if (straightLeft) {
      drawLine(drawList, ui::Point(topLeft.x, topLeft.y), ui::Point(topLeft.x, bottomRight.y), accent,
          3.0F);
    } else {
      drawLine(drawList, ui::Point(bottomRight.x, topLeft.y),
          ui::Point(bottomRight.x - skew, bottomRight.y), accent, 3.0F);
    }
  }
  if (texture != 0) {
    const float margin = size.y * 0.24F;
    const float available = std::min(size.x - skew, size.y) - margin * 2.0F;
    const ui::Point imageSize(available, available);
    const ui::Point imageMin((topLeft.x + bottomRight.x) * 0.5F - imageSize.x * 0.5F,
        (topLeft.y + bottomRight.y) * 0.5F - imageSize.y * 0.5F);
    drawList->image(texture, imageMin, {imageMin.x + imageSize.x, imageMin.y + imageSize.y});
  }
  if (tooltip != nullptr && hovered) ui::tooltip(tooltip);
  return pressed;
}

void setBackdropSuppressed(bool suppressed) {
  g_backdropSuppressed = suppressed;
}

} // namespace rechigros::app::ui
