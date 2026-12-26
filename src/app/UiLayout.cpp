#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace rechigros::app::ui {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr float kDegreesToRadians = kPi / 180.0F;

ui::Point framebufferScale() {
  const auto scale = ui::metrics().framebufferScale;
  return {std::isfinite(scale.x) && scale.x > 0 ? scale.x : 1,
      std::isfinite(scale.y) && scale.y > 0 ? scale.y : 1};
}

struct PanelShape {
  ui::Point points[4]{};
  float width{};
  float height{};
  float skew{};
};

PanelShape panelShape(const Canvas& c, const Box& designBox, const PanelStyle& style) {
  PanelShape shape;
  const PxRect rect = toPixels(c, designBox);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  shape.width = width;
  shape.height = height;
  if (width <= 0.0F || height <= 0.0F) return shape;
  const float stroke = c.dp(style.strokeWidthDp);
  const float inset = stroke * 0.5F;
  const float skew = std::min(std::tan(style.skewDegrees * kDegreesToRadians) * height,
      width * 0.42F);
  shape.skew = skew;
  const float topLeft = (style.topWider || style.straightLeft) ? inset : skew + inset;
  const float bottomLeft = (style.topWider && !style.straightLeft) ? skew + inset : inset;
  const float topRight = width - inset;
  const float bottomRight = style.straightRight ? width - inset : width - skew - inset;
  shape.points[0] = ui::Point(rect.min.x + topLeft, rect.min.y + inset);
  shape.points[1] = ui::Point(rect.min.x + topRight, rect.min.y + inset);
  shape.points[2] = ui::Point(rect.min.x + bottomRight, rect.min.y + height - inset);
  shape.points[3] = ui::Point(rect.min.x + bottomLeft, rect.min.y + height - inset);
  return shape;
}

void drawAccent(ui::Paint* drawList, const Canvas& c, const PanelShape& shape,
    const PanelStyle& style) {
  if (style.accentEdge == 0 || (style.accent & ui::kAlphaMask) == 0) return;
  const float width = std::max(1.0F, c.dp(style.accentWidthDp));
  const float w = shape.width;
  const float h = shape.height;
  if (w <= 0.0F || h <= 0.0F) return;
  const ui::Point base = shape.points[3];
  const float originX = base.x - (style.straightLeft ? 0.0F : 0.0F);
  (void)originX;
  // The shape points are already in screen space; the origin is the panel's top-left
  // corner, which is the leftmost point of the bottom edge for the default variant.
  const float left = shape.points[3].x;
  const float top = shape.points[0].y;
  const float skew = shape.skew;
  ui::Point accent[4];
  if (style.accentEdge == 1) {
    if (style.topWider && !style.straightLeft) {
      accent[0] = ui::Point(left, top);
      accent[1] = ui::Point(left + width, top);
      accent[2] = ui::Point(left + skew + width, top + h);
      accent[3] = ui::Point(left + skew, top + h);
    } else {
      const float topX = style.straightLeft ? 0.0F : skew;
      accent[0] = ui::Point(left + topX, top);
      accent[1] = ui::Point(left + topX + width, top);
      accent[2] = ui::Point(left + width, top + h);
      accent[3] = ui::Point(left, top + h);
    }
  } else if (style.accentEdge == 2) {
    const float bottomX = style.straightRight ? w : w - skew;
    accent[0] = ui::Point(left + w - width, top);
    accent[1] = ui::Point(left + w, top);
    accent[2] = ui::Point(left + bottomX, top + h);
    accent[3] = ui::Point(left + bottomX - width, top + h);
  } else {
    return;
  }
  drawList->fillPolygon(accent, 4, style.accent);
}

float measureRun(std::string_view text, float pixelSize, bool bold) {
  const ui::Point scale = framebufferScale();
  return fontCache().measure(text, pixelSize * scale.x, bold) / scale.x;
}

void drawRun(ui::Paint* drawList, std::string_view text, float x, float baseline, float pixelSize,
    bool bold, ui::Color color, float fadeLeft = 0.0F, float fadeRight = 0.0F,
    float fadeWidth = 0.0F) {
  UiFontCache& fonts = fontCache();
  const std::uint64_t texture = fonts.textureId();
  if (texture == 0) return;
  const ui::Point scale = framebufferScale();
  pixelSize *= scale.x;
  float pen = x;
  std::uint32_t previous = 0;
  std::size_t index = 0;
  while (index < text.size()) {
    std::size_t length = 0;
    const std::uint32_t codepoint = UiFontCache::decode(text, index, length);
    index += length;
    if (length == 0) break;
    if (codepoint == '\n') break;
    if (codepoint == 0xFE0FU) continue;
    if (previous != 0) pen += fonts.kerning(previous, codepoint, pixelSize, bold) / scale.x;
    if (codepoint != ' ') {
      const UiFontCache::Glyph* glyph = fonts.glyph(codepoint, pixelSize, bold);
      if (glyph != nullptr && glyph->width > 0.0F) {
        // Snapping in device pixels avoids both a half-texel offset at 1:1 and magnification
        // of an atlas rasterised at logical size on a high-density framebuffer.
        const ui::Point min(std::round((pen + glyph->offsetX / scale.x) * scale.x) / scale.x,
            std::round((baseline + glyph->offsetY / scale.y) * scale.y) / scale.y);
        const ui::Point max(std::round((pen + (glyph->offsetX + glyph->width) / scale.x)
                * scale.x) / scale.x,
            std::round((baseline + (glyph->offsetY + glyph->height) / scale.y)
                * scale.y) / scale.y);
        drawList->imageFade(texture, min, max, {glyph->u0, glyph->v0}, {glyph->u1, glyph->v1},
            color, fadeLeft, fadeRight, fadeWidth);
      }
    }
    pen += fonts.advance(codepoint, pixelSize, bold) / scale.x;
    previous = codepoint;
  }
}

// Truncates `text` so that it plus an ellipsis fits `available` pixels.
std::string_view truncateWithEllipsis(std::string_view text, float pixelSize, bool bold,
    float available) {
  const float ellipsis = measureRun("...", pixelSize, bold);
  if (ellipsis >= available) return {};
  std::size_t lastFit = 0;
  std::size_t index = 0;
  float width = 0.0F;
  while (index < text.size()) {
    std::size_t length = 0;
    const std::uint32_t codepoint = UiFontCache::decode(text, index, length);
    if (length == 0) break;
    if (codepoint == 0xFE0FU) {
      index += length;
      lastFit = index;
      continue;
    }
    const float advance = fontCache().advance(
        codepoint, pixelSize * framebufferScale().x, bold) / framebufferScale().x;
    if (width + advance + ellipsis > available) break;
    width += advance;
    index += length;
    lastFit = index;
  }
  return text.substr(0, lastFit);
}

// The recording renderer and live renderer share the same MVC text nodes.
void drawFallback(ui::Paint* output, ui::Point topLeft, float size, ui::Color tint,
    std::string_view text, ui::Point* extent) {
  if (extent) *extent = ui::measureText(text, size);
  output->text(topLeft, size, tint, text);
}

} // namespace

namespace {
// Read once per frame by every dp() conversion; a plain float is enough because the value
// only changes when the user moves the slider, never mid-frame.
float gInterfaceScale = 1.0F;
} // namespace

void setInterfaceScale(float scale) {
  if (!std::isfinite(scale) || scale <= 0.0F) return;
  gInterfaceScale = std::clamp(scale, 0.85F, 2.0F);
}

float interfaceScale() { return gInterfaceScale; }

namespace {
// Page announced by the frame being drawn, and what became of the press seen on it. The press
// keeps its verdict across the release frame so the control that ends the gesture can ask
// whether the gesture started here.
enum class PageGesture { Idle, Owned, Foreign };
int gPageId = -1;
PageGesture gPageGesture = PageGesture::Idle;
} // namespace

void beginPage(int pageId) {
  const bool switched = pageId != gPageId;
  gPageId = pageId;
  ui::selectPage(pageId);
  if (ui::input().pressed) {
    // A click that arrives on the very frame the page appears was aimed at whatever was on
    // screen when the finger went down, which is not this page.
    gPageGesture = switched ? PageGesture::Foreign : PageGesture::Owned;
    return;
  }
  if (switched
      && (ui::input().down
          || ui::input().released)) {
    gPageGesture = PageGesture::Foreign;
    return;
  }
  if (!ui::input().down
      && !ui::input().released) {
    gPageGesture = PageGesture::Idle;
  }
}

bool pagePressOwned() { return gPageGesture == PageGesture::Owned; }

void cancelPagePress() {
  gPageGesture = PageGesture::Foreign;
  // The next frame always counts as a page change, so the foreign verdict survives until the
  // pointer is released even if the page keeps its identity.
  gPageId = -1;
  ui::cancelPointer();
}

Canvas canvas() {
  Canvas result;
  result.viewport = ui::metrics().size;
  if (result.viewport.x <= 1.0F || result.viewport.y <= 1.0F) {
    result.viewport = ui::Point(1280.0F, 720.0F);
  }
  result.scale = std::min(result.viewport.x / kDesignWidth, result.viewport.y / kDesignHeight);
  result.scale = std::max(0.01F, result.scale);
  result.origin = ui::Point(result.viewport.x * 0.5F - kDesignWidth * result.scale * 0.5F,
      result.viewport.y * 0.5F - kDesignHeight * result.scale * 0.5F);
  return result;
}

PanelStyle glassPanel(ui::Color fill, ui::Color stroke) {
  PanelStyle style;
  style.fill = fill;
  style.stroke = stroke;
  style.strokeWidthDp = 1.0F;
  style.skewDegrees = 15.0F;
  return style;
}

PanelStyle edgePlate(bool left) {
  PanelStyle style = glassPanel(argb(0x8610171DU), argb(0x00FFFFFFU));
  style.strokeWidthDp = 0.0F;
  style.straightLeft = left;
  style.straightRight = !left;
  style.accentEdge = left ? 2 : 1;
  style.accent = argb(0xFFFFFFFFU);
  style.accentWidthDp = 3.2F;
  return style;
}

PanelStyle rectPanel(ui::Color fill, ui::Color stroke) {
  PanelStyle style = glassPanel(fill, stroke);
  style.skewDegrees = 0.0F;
  return style;
}

void drawPanelShape(ui::Paint* drawList, const Canvas& c, const Box& designBox,
    const PanelStyle& style) {
  if (drawList == nullptr) return;
  const PanelShape shape = panelShape(c, designBox, style);
  if (shape.width <= 0.0F || shape.height <= 0.0F) return;
  drawList->fillPolygon(shape.points, 4, style.fill);
  const float stroke = c.dp(style.strokeWidthDp);
  if (stroke > 0.0F && (style.stroke & ui::kAlphaMask) != 0) {
    drawList->polyline(shape.points, 4, style.stroke, stroke, true);
  }
  drawAccent(drawList, c, shape, style);
}

bool panelContains(const Canvas& c, const Box& designBox, const PanelStyle& style,
    ui::Point screenPoint) {
  const PxRect rect = toPixels(c, designBox);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  if (width <= 0.0F || height <= 0.0F) return false;
  const float localX = screenPoint.x - rect.min.x;
  const float localY = screenPoint.y - rect.min.y;
  if (localY < 0.0F || localY > height) return false;
  const float skew = std::min(std::tan(style.skewDegrees * kDegreesToRadians) * height,
      width * 0.42F);
  const float t = localY / height;
  const float left = style.straightLeft ? 0.0F : (style.topWider ? skew * t : skew * (1.0F - t));
  const float right = style.straightRight ? width : width - skew * t;
  return localX >= left && localX <= right;
}

Interaction panelInteraction(const char* id, const Canvas& c, const Box& designBox,
    const PanelStyle& style) {
  const PxRect rect = toPixels(c, designBox);
  const auto shape = panelShape(c, designBox, style);
  const auto state = ui::control(id, {rect.min, rect.max}, shape.points);
  return {state.pressed && pagePressOwned(), state.hovered};
}

float labelWidth(const Canvas& c, std::string_view text, float sizeDp, bool bold) {
  const float pixelSize = c.dp(sizeDp);
  if (!fontCache().ready()) return ui::measureText(text, pixelSize).x / c.scale;
  return measureRun(text, pixelSize, bold) / c.scale;
}

float labelLineHeight(const Canvas& c, float sizeDp) {
  const float pixelSize = c.dp(sizeDp);
  if (!fontCache().ready()) return pixelSize / c.scale;
  const ui::Point scale = framebufferScale();
  return (fontCache().ascent(pixelSize * scale.x) + fontCache().descent(pixelSize * scale.x))
      / (scale.y * c.scale);
}

void drawLabelLine(ui::Paint* drawList, const Canvas& c, ui::Point designTopLeft,
    std::string_view text, float sizeDp, bool bold, ui::Color color, ui::Point* measured) {
  const float pixelSize = c.dp(sizeDp);
  const ui::Point origin = c.point(designTopLeft.x, designTopLeft.y);
  const ui::Point scale = framebufferScale();
  if (!fontCache().ready()) {
    ui::Point extent;
    drawFallback(drawList, origin, pixelSize, color, text, &extent);
    if (measured != nullptr) {
      measured->x = extent.x / c.scale;
      measured->y = extent.y / c.scale;
    }
    return;
  }
  UiFontCache& fonts = fontCache();
  const float ascent = fonts.ascent(pixelSize * scale.x) / scale.y;
  const float descent = fonts.descent(pixelSize * scale.x) / scale.y;
  drawRun(drawList, text, origin.x, origin.y + ascent, pixelSize, bold, color);
  if (measured != nullptr) {
    measured->x = measureRun(text, pixelSize, bold) / c.scale;
    measured->y = (ascent + descent) / c.scale;
  }
}

float drawLabel(ui::Paint* drawList, const Canvas& c, const Box& designBox, std::string_view text,
    const TextStyle& style, double nowSec) {
  if (drawList == nullptr || text.empty()) return 0.0F;
  const PxRect rect = toPixels(c, designBox);
  const float boxWidth = rect.max.x - rect.min.x;
  const float boxHeight = rect.max.y - rect.min.y;
  if (boxWidth <= 0.0F || boxHeight <= 0.0F) return 0.0F;
  const float paddingLeft = c.dp(style.paddingLeftDp);
  const float paddingRight = c.dp(style.paddingRightDp);
  const float available = std::max(1.0F, boxWidth - paddingLeft - paddingRight);
  float pixelSize = c.dp(style.sizeDp);
  if (!(pixelSize > 0.0F)) return 0.0F;

  if (!fontCache().ready()) {
    const ui::Point origin(rect.min.x + paddingLeft, rect.min.y);
    ui::Point extent;
    drawFallback(drawList, origin, pixelSize, style.color, text, &extent);
    return extent.x / c.scale;
  }

  UiFontCache& fonts = fontCache();
  float textWidth = measureRun(text, pixelSize, style.bold);
  const ui::Point scale = framebufferScale();
  const float ascent = fonts.ascent(pixelSize * scale.x) / scale.y;
  const float descent = fonts.descent(pixelSize * scale.x) / scale.y;

  // Fit-to-width shrinks the text so a fixed box never clips it, matching the shrink-to-fit
  // label behaviour. Ellipsis truncates instead, which long chart names use.
  const bool marquee = style.marquee && textWidth > available;
  if (!marquee) {
    if (style.ellipsize && textWidth > available) {
      text = truncateWithEllipsis(text, pixelSize, style.bold, available);
      textWidth = measureRun(text, pixelSize, style.bold);
    } else if (style.fitWidth && textWidth > available) {
      // Bisect for the largest size that still fits, exactly as the fitter does: twelve
      // halvings stop at 0.05 px, which is below the rasteriser's own precision. A fixed
      // number of proportional steps was not enough to converge — a label whose width
      // shrinks non-linearly with size settled below the size that would have fit, which is
      // why fitted text came out visibly smaller than the label should be.
      float low = 0.01F;
      float high = pixelSize;
      for (int iteration = 0; iteration < 12 && high - low > 0.05F; ++iteration) {
        const float middle = (low + high) * 0.5F;
        if (measureRun(text, middle, style.bold) <= available) {
          low = middle;
        } else {
          high = middle;
        }
      }
      pixelSize = low;
      textWidth = measureRun(text, pixelSize, style.bold);
    }
  }

  float x = rect.min.x + paddingLeft;
  if (style.align == HAlign::Center) {
    x = rect.min.x + boxWidth * 0.5F - textWidth * 0.5F;
  } else if (style.align == HAlign::Right) {
    // Keep the final glyph inside the clip rectangle. The text width above is the sum of
    // advances, while a glyph's rasterised quad can end a fraction of a pixel beyond its
    // advance (and the device clip rectangle is converted to whole device pixels). A one-density-
    // unit guard prevents a right-aligned value such as "1.0" from losing the last sliver of
    // its final zero when the label box ends at the viewport or a panel edge.
    x = rect.max.x - paddingRight - textWidth - c.dp(1.0F);
  }
  float baseline = rect.min.y + (ascent + descent) * 0.5F;
  if (style.valign == VAlign::Top) {
    baseline = rect.min.y + ascent;
  } else if (style.valign == VAlign::Middle) {
    baseline = rect.min.y + boxHeight * 0.5F - (ascent + descent) * 0.5F + ascent;
  } else if (style.valign == VAlign::Bottom) {
    baseline = rect.max.y - descent;
  }

  drawList->pushClip(rect.min, rect.max, true);
  if (marquee) {
    const float travel = textWidth + c.dp(40.0F);
    const float speed = c.dp(30.0F);
    const float elapsed = static_cast<float>(nowSec) - 1.0F;
    float offset = 0.0F;
    if (elapsed > 0.0F) {
      offset = std::fmod(elapsed * speed, travel);
      if (offset < 0.0F) offset = 0.0F;
    }
    const float startX = rect.min.x + paddingLeft - offset;
    const float fadeWidth = c.dp(style.fadingEdgeDp);
    drawRun(drawList, text, startX, baseline, pixelSize, style.bold, style.color,
        rect.min.x, rect.max.x, fadeWidth);
    drawRun(drawList, text, startX + travel, baseline, pixelSize, style.bold, style.color,
        rect.min.x, rect.max.x, fadeWidth);
  } else {
    drawRun(drawList, text, x, baseline, pixelSize, style.bold, style.color);
  }
  drawList->popClip();
  return textWidth / c.scale;
}

namespace {
constexpr float kDialogPadding = 26.0F;
constexpr float kDialogTitleTop = 22.0F;
constexpr float kDialogTitleHeight = 28.0F;
constexpr float kDialogRuleTop = kDialogTitleTop + kDialogTitleHeight + 6.0F;
constexpr float kDialogBodyTop = kDialogRuleTop + 2.0F + 12.0F;
constexpr float kDialogBottomPadding = 16.0F;
constexpr float kDialogActionHeight = 52.0F;
}

Dialog::Dialog(std::string_view title, float bodyHeightDp, float opacity)
    : canvas_(canvas()), opacity_(std::clamp(opacity, 0.0F, 1.0F)) {
  const auto viewport = canvas_.viewport;
  heightDp_ = kDialogBodyTop + bodyHeightDp + kDialogBottomPadding + kDialogActionHeight;
  canvas_.scale *= std::min(1.0F, viewport.y * 0.86F / canvas_.dp(heightDp_));
  const float available = viewport.x / canvas_.dp(1.0F);
  const float width = std::min(available * 0.92F, std::clamp(available * 0.58F, 340.0F, 620.0F));
  widthDp_ = width - heightDp_ * kSkewRatio;
  animationScale_ = 0.65F + 0.35F * opacity_;
  canvas_.scale *= animationScale_;
  canvas_.origin = {(viewport.x - canvas_.dp(width)) * 0.5F,
      (viewport.y - canvas_.dp(heightDp_)) * 0.5F};

  const auto shield = control("##dialog-shield", {{}, viewport});
  const auto outside = [&](Point point) {
    const float vertical = (point.y - canvas_.origin.y) / canvas_.dp(1.0F);
    const float left = project(0.0F, vertical).x;
    return vertical < 0.0F || vertical > heightDp_ || point.x < left
        || point.x > left + canvas_.dp(widthDp_);
  };
  backdropPressed_ = shield.pressed && pagePressOwned() && outside(ui::input().pressOrigin)
      && outside(ui::input().pointer);
  paint()->fillRect({}, viewport, fade(argb(0x80000000U), opacity_));
  const float stripTop = heightDp_ - kDialogActionHeight;
  fill({0.0F, 0.0F, widthDp_, stripTop}, argb(0xF0202429U));
  fill({0.0F, stripTop, widthDp_, heightDp_}, argb(0xD9000000U));
  fill({0.0F, 0.0F, 3.0F, stripTop}, 0xFFFFFFFFU);
  drawText({kDialogPadding, kDialogTitleTop, widthDp_ - kDialogPadding,
      kDialogTitleTop + kDialogTitleHeight}, title, 22.0F, 0xFFFFFFFFU);
  fill({kDialogPadding, kDialogRuleTop, kDialogPadding + 44.0F, kDialogRuleTop + 2.0F},
      argb(0x99FFFFFFU));
}

Point Dialog::project(float horizontalDp, float verticalDp) const {
  return {canvas_.origin.x + canvas_.dp(horizontalDp + (heightDp_ - verticalDp) * kSkewRatio),
      canvas_.origin.y + canvas_.dp(verticalDp)};
}

std::array<Point, 4> Dialog::corners(const Box& box) const {
  return {project(box.x0, box.y0), project(box.x1, box.y0), project(box.x1, box.y1),
      project(box.x0, box.y1)};
}

Box Dialog::textBox(const Box& box, float paddingDp) const {
  const float unit = canvas_.dp(1.0F) / canvas_.scale;
  const float shift = (heightDp_ - box.centerY()) * kSkewRatio;
  return {(box.x0 + shift + paddingDp) * unit, box.y0 * unit,
      (box.x1 + shift - paddingDp) * unit, box.y1 * unit};
}

Box Dialog::bodyRow(float topDp, float heightDp) const {
  const float top = kDialogBodyTop + topDp;
  return {kDialogPadding, top, widthDp_ - kDialogPadding, top + heightDp};
}

void Dialog::fill(const Box& box, Color tint) const {
  const auto points = corners(box);
  paint()->fillPolygon(points.data(), 4, fade(tint, opacity_));
}

void Dialog::drawText(const Box& box, std::string_view text, float sizeDp, Color tint,
    HAlign align, bool fitWidth) const {
  TextStyle style;
  style.sizeDp = sizeDp / animationScale_;
  style.color = fade(tint, opacity_);
  style.align = align;
  style.fitWidth = fitWidth;
  style.ellipsize = false;
  drawLabel(paint(), canvas_, textBox(box), text, style, time());
}

void Dialog::label(float topDp, float heightDp, std::string_view text, float sizeDp, Color tint,
    HAlign align) const {
  drawText(bodyRow(topDp, heightDp), text, sizeDp, tint, align);
}

void Dialog::scrollingLabels(float topDp, float rowHeightDp, int visibleRows,
    std::span<const std::string> lines, Scroll& scroll, float sizeDp, Color tint) const {
  if (lines.empty() || visibleRows <= 0) return;
  const Box region = bodyRow(topDp, rowHeightDp * static_cast<float>(visibleRows));
  const auto points = corners(region);
  const float totalHeight = rowHeightDp * static_cast<float>(lines.size());
  const float maxScroll = std::max(0.0F, totalHeight - region.height());
  Box row = bodyRow(topDp, rowHeightDp);
  if (maxScroll > 0.0F) {
    row.x1 -= 8.0F;
    const auto inside = [&](Point pointer) {
      if (pointer.y < points[0].y || pointer.y > points[2].y) return false;
      const float localY = (pointer.y - canvas_.origin.y) / canvas_.dp(1.0F);
      const float left = project(region.x0, localY).x;
      return pointer.x >= left && pointer.x <= left + canvas_.dp(region.width());
    };
    const auto& input = ui::input();
    if (input.pressed) {
      scroll.dragging = pagePressOwned() && inside(input.pressOrigin);
      scroll.offsetAtPressDp = scroll.offsetDp;
    }
    if (input.cancelled || !input.down) scroll.dragging = false;
    if (scroll.dragging) {
      scroll.offsetDp = scroll.offsetAtPressDp
          - (input.pointer.y - input.pressOrigin.y) / canvas_.dp(1.0F);
    } else if (inside(input.pointer)) {
      scroll.offsetDp -= input.wheel.y * rowHeightDp * 2.0F;
    }
    scroll.offsetDp = std::clamp(scroll.offsetDp, 0.0F, maxScroll);
    const float thumbHeight = region.height() * (region.height() / totalHeight);
    const float thumbTop = region.y0
        + (region.height() - thumbHeight) * (scroll.offsetDp / maxScroll);
    fill({region.x1 - 2.0F, thumbTop, region.x1, thumbTop + thumbHeight}, argb(0x66FFFFFFU));
  } else {
    scroll = {};
  }
  paint()->pushClip({points[3].x, points[0].y}, {points[1].x, points[2].y}, true);
  const auto first = static_cast<std::size_t>(scroll.offsetDp / rowHeightDp);
  row.y0 += static_cast<float>(first) * rowHeightDp - scroll.offsetDp;
  for (std::size_t index = first; index < lines.size() && row.y0 < region.y1; ++index) {
    row.y1 = row.y0 + rowHeightDp;
    drawText(row, lines[index], sizeDp, tint, HAlign::Left, true);
    row.y0 = row.y1;
  }
  paint()->popClip();
}

TextResult Dialog::input(std::string_view id, float topDp, float heightDp, char* buffer,
    std::size_t capacity, bool decimal, bool focus, std::string_view placeholder) const {
  Box row = bodyRow(topDp, heightDp);
  fill(row, argb(0x24FFFFFFU));
  fill({row.x0, row.y1 - 2.0F, row.x1, row.y1}, argb(0xCCFFFFFFU));
  row.x0 += 14.0F;
  row.x1 -= 14.0F;
  const auto bounds = toPixels(canvas_, textBox(row, 14.0F / animationScale_));
  const auto result = textField(id, {bounds.min, bounds.max}, buffer, capacity,
      canvas_.dp(18.0F) / animationScale_,
      decimal, focus, fade(0xFFFFFFFFU, opacity_));
  if (*buffer == '\0' && !placeholder.empty()) {
    drawText(row, placeholder, 18.0F, argb(0x80FFFFFFU));
  }
  return result;
}

void Dialog::progressBar(float topDp, float heightDp, float fraction) const {
  Box track = bodyRow(topDp, heightDp);
  fill(track, argb(0x33FFFFFFU));
  if (fraction > 0.0F) {
    track.x1 = track.x0 + track.width() * std::min(fraction, 1.0F);
    fill(track, 0xFFFFFFFFU);
  }
}

bool Dialog::press(std::string_view id, const Box& box) const {
  const auto points = corners(box);
  const auto state = control(id, {{points[3].x, points[0].y}, {points[1].x, points[2].y}}, points);
  if (!pagePressOwned() || opacity_ <= 0.0F) return false;
  if (state.active && state.hovered) fill(box, argb(0x33FFFFFFU));
  return state.pressed;
}

bool Dialog::button(std::string_view id, std::string_view text, float topDp, float heightDp,
    int index, int count) const {
  constexpr float gap = 6.0F;
  Box cell = bodyRow(topDp, heightDp);
  const float stride = (cell.width() + gap) / static_cast<float>(count);
  cell.x0 += stride * static_cast<float>(index);
  cell.x1 = cell.x0 + stride - gap;
  fill(cell, argb(0x24FFFFFFU));
  const bool pressed = press(id, cell);
  drawText(cell, text, 16.0F, 0xFFFFFFFFU, HAlign::Center);
  return pressed;
}

bool Dialog::action(std::string_view id, std::string_view text, int index, int count, bool primary,
    bool enabled) const {
  const auto boundary = [&](int edge) {
    return widthDp_ * (static_cast<float>(edge) / static_cast<float>(count));
  };
  Box cell{boundary(index), heightDp_ - kDialogActionHeight, boundary(index + 1), heightDp_};
  const bool pressed = enabled && press(id, cell);
  HAlign align = HAlign::Center;
  if (count > 1 && index == 0) {
    cell.x0 += kDialogPadding;
    align = HAlign::Left;
  } else if (count > 1 && index == count - 1) {
    cell.x1 -= kDialogPadding;
    align = HAlign::Right;
  }
  const Color tint = primary ? 0xFFFFFFFFU : argb(0xD9FFFFFFU);
  drawText(cell, text, 18.0F, enabled ? tint : fade(tint, 0.45F), align);
  return pressed;
}

bool Dialog::dismissed() const {
  return backdropPressed_ || keyPressed(SDLK_ESCAPE) || keyPressed(SDLK_AC_BACK);
}

void drawImage(ui::Paint* drawList, const PxRect& box, std::uint64_t texture, int textureWidth,
    int textureHeight, ImageFit fit, ui::Color tint) {
  if (drawList == nullptr || texture == 0 || textureWidth <= 0 || textureHeight <= 0) return;
  const float boxWidth = box.max.x - box.min.x;
  const float boxHeight = box.max.y - box.min.y;
  if (boxWidth <= 0.0F || boxHeight <= 0.0F) return;
  const float textureAspect = static_cast<float>(textureWidth) / static_cast<float>(textureHeight);
  const float boxAspect = boxWidth / boxHeight;
  ui::Point min = box.min;
  ui::Point max = box.max;
  bool clip = false;
  switch (fit) {
    case ImageFit::Fill:
      break;
    case ImageFit::FitCenter: {
      float width = boxWidth;
      float height = boxWidth / textureAspect;
      if (height > boxHeight) {
        height = boxHeight;
        width = boxHeight * textureAspect;
      }
      min = ui::Point(box.min.x + (boxWidth - width) * 0.5F,
          box.min.y + (boxHeight - height) * 0.5F);
      max = ui::Point(min.x + width, min.y + height);
      break;
    }
    case ImageFit::CenterCrop: {
      float width = boxWidth;
      float height = boxWidth / textureAspect;
      if (height < boxHeight) {
        height = boxHeight;
        width = boxHeight * textureAspect;
      }
      min = ui::Point(box.min.x + (boxWidth - width) * 0.5F,
          box.min.y + (boxHeight - height) * 0.5F);
      max = ui::Point(min.x + width, min.y + height);
      clip = true;
      break;
    }
    case ImageFit::Center: {
      (void)boxAspect;
      min = ui::Point(box.min.x + (boxWidth - static_cast<float>(textureWidth)) * 0.5F,
          box.min.y + (boxHeight - static_cast<float>(textureHeight)) * 0.5F);
      max = ui::Point(min.x + static_cast<float>(textureWidth),
          min.y + static_cast<float>(textureHeight));
      break;
    }
  }
  if (clip) drawList->pushClip(box.min, box.max, true);
  drawList->image(static_cast<std::uint64_t>(texture), min, max, ui::Point(0.0F, 0.0F),
      ui::Point(1.0F, 1.0F), tint);
  if (clip) drawList->popClip();
}

void drawIconPlate(ui::Paint* drawList, const Canvas& c, const Box& designBox,
    const PanelStyle& style, std::uint64_t texture, int textureWidth, int textureHeight,
    float paddingXDp, float paddingYDp, float translateXDp, ui::Color tint) {
  drawPanelShape(drawList, c, designBox, style);
  if (texture == 0) return;
  const PxRect rect = toPixels(c, designBox);
  const float paddingX = c.dp(paddingXDp);
  const float paddingY = c.dp(paddingYDp);
  PxRect content;
  content.min = ui::Point(rect.min.x + paddingX, rect.min.y + paddingY);
  content.max = ui::Point(rect.max.x - paddingX, rect.max.y - paddingY);
  content.min.x += c.dp(translateXDp);
  content.max.x += c.dp(translateXDp);
  if (content.max.x <= content.min.x || content.max.y <= content.min.y) return;
  drawImage(drawList, content, texture, textureWidth, textureHeight, ImageFit::FitCenter, tint);
}

float interpolate(Interp interp, float t) {
  t = std::clamp(t, 0.0F, 1.0F);
  switch (interp) {
    case Interp::Linear:
      return t;
    case Interp::AccelerateQuad:
      return t * t;
    case Interp::DecelerateQuad: {
      const float inverse = 1.0F - t;
      return 1.0F - inverse * inverse;
    }
    case Interp::AccelerateDecelerate:
      return (std::cos((t + 1.0F) * kPi) * 0.5F) + 0.5F;
    case Interp::Overshoot: {
      const float shifted = t - 1.0F;
      return shifted * shifted * (3.0F * shifted + 2.0F) + 1.0F;
    }
    case Interp::EaseOutCubic:
    case Interp::DecelerateCubic: {
      const float inverse = 1.0F - t;
      return 1.0F - inverse * inverse * inverse;
    }
  }
  return t;
}

float progress(double startSec, float durationSec, Interp interp, double nowSec) {
  if (startSec <= 0.0 || durationSec <= 0.0F) return 1.0F;
  const float t = static_cast<float>((nowSec - startSec) / static_cast<double>(durationSec));
  if (t >= 1.0F) return 1.0F;
  return interpolate(interp, std::max(0.0F, t));
}

void drawTabBar(ui::Paint* drawList, const Canvas& c, const Box& designBox,
    const TabBarStyle& style, double nowSec) {
  if (drawList == nullptr || style.labels == nullptr || style.count <= 0) return;
  const PxRect rect = toPixels(c, designBox);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  if (width <= 0.0F || height <= 0.0F) return;

  const float barTop = height * 0.14F;
  const float barBottom = height * 0.86F;
  const float skew = std::tan(15.0F * kDegreesToRadians) * (barBottom - barTop);

  const auto skewRect = [&drawList, &rect](float leftTop, float top, float rightTop, float bottom,
      float skewPixels, ui::Color color) {
    ui::Point points[4];
    points[0] = ui::Point(rect.min.x + leftTop, rect.min.y + top);
    points[1] = ui::Point(rect.min.x + rightTop, rect.min.y + top);
    points[2] = ui::Point(rect.min.x + rightTop - skewPixels, rect.min.y + bottom);
    points[3] = ui::Point(rect.min.x + leftTop - skewPixels, rect.min.y + bottom);
    drawList->fillPolygon(points, 4, color);
  };

  skewRect(width * 0.055F + skew, barTop, width * 0.945F, barBottom, skew, ui::color(5, 7, 11, 178));

  std::vector<float> centers(static_cast<std::size_t>(style.count));
  std::vector<float> widths(static_cast<std::size_t>(style.count));
  for (int index = 0; index < style.count; ++index) {
    centers[static_cast<std::size_t>(index)] =
        0.08F + (static_cast<float>(index) + 0.5F) * 0.84F / static_cast<float>(style.count);
    widths[static_cast<std::size_t>(index)] =
        0.84F / static_cast<float>(style.count);
  }
  if (style.count == 3) {
    centers[0] = 0.22F;
    centers[1] = 0.50F;
    centers[2] = 0.78F;
    widths[0] = 0.23F;
    widths[1] = 0.23F;
    widths[2] = 0.29F;
  }

  const float p = progress(style.startSec, 0.34F, Interp::EaseOutCubic, nowSec);
  const bool moving = style.from != style.to && style.startSec > 0.0;
  const int fromIndex = std::clamp(style.from, 0, style.count - 1);
  const int toIndex = std::clamp(style.to, 0, style.count - 1);
  const float selectedCenter = centers[static_cast<std::size_t>(fromIndex)]
      + (centers[static_cast<std::size_t>(toIndex)]
            - centers[static_cast<std::size_t>(fromIndex)])
          * p;
  const float selectedWidth = widths[static_cast<std::size_t>(fromIndex)]
      + (widths[static_cast<std::size_t>(toIndex)] - widths[static_cast<std::size_t>(fromIndex)])
          * p;
  skewRect((selectedCenter - selectedWidth * 0.5F) * width + skew, 0.0F,
      (selectedCenter + selectedWidth * 0.5F) * width, height, skew, ui::color(232, 234, 238, 255));

  const float labelSizePx = c.dp(18.0F);
  for (int index = 0; index < style.count; ++index) {
    float selectedAmount = 0.0F;
    if (!moving) {
      selectedAmount = index == toIndex ? 1.0F : 0.0F;
    } else if (index == fromIndex) {
      selectedAmount = 1.0F - p;
    } else if (index == toIndex) {
      selectedAmount = p;
    }
    const int tone = static_cast<int>(std::lround(255.0F * (1.0F - selectedAmount)));
    const ui::Color color = ui::color(tone, tone, tone, 255);
    const float centerX = rect.min.x + centers[static_cast<std::size_t>(index)] * width;
    const float available = std::max(
        1.0F, std::round(widths[static_cast<std::size_t>(index)] * width - skew - c.dp(8.0F)));
    std::string_view label = style.labels[index] != nullptr ? style.labels[index] : "";
    float labelPx = labelSizePx;
    float labelAdvance = fontCache().ready()
        ? measureRun(label, labelPx, true)
        : ui::measureText(label, labelPx).x;
    if (fontCache().ready() && labelAdvance > available) {
      labelPx = std::max(1.0F, labelPx * available / labelAdvance);
      labelAdvance = measureRun(label, labelPx, true);
    }
    const float lineHeight = fontCache().ready()
        ? fontCache().ascent(labelPx) + fontCache().descent(labelPx)
        : labelPx;
    const float top = rect.min.y + (height - lineHeight) * 0.5F;
    if (fontCache().ready()) {
      drawRun(drawList, label, centerX - labelAdvance * 0.5F,
          top + fontCache().ascent(labelPx), labelPx, true, color);
    } else {
      ui::Point extent;
      drawFallback(drawList, ui::Point(centerX - labelAdvance * 0.5F, top), labelPx, color, label,
          &extent);
    }
  }
}

int hitTabBar(const Canvas& c, const Box& designBox, ui::Point screenPoint, int count) {
  if (count <= 0) return -1;
  const PxRect rect = toPixels(c, designBox);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  if (width <= 0.0F || height <= 0.0F) return -1;
  if (screenPoint.x < rect.min.x || screenPoint.x > rect.max.x || screenPoint.y < rect.min.y
      || screenPoint.y > rect.max.y) {
    return -1;
  }
  const float slice = std::max(1.0F, width / static_cast<float>(count));
  const int index = static_cast<int>((screenPoint.x - rect.min.x) / slice);
  return std::clamp(index, 0, count - 1);
}

} // namespace rechigros::app::ui
