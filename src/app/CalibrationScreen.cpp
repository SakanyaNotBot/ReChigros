#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include "rechigros/audio/AudioEngine.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/render/fx/HitEffectMotion.hpp"
#include "rechigros/render/gl/Gl.hpp"
#include "rechigros/render/skin/SkinConfig.hpp"

#include "rechigros/app/Ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

// Latency calibration screen. A full-screen stage on the left shows a looping note that
// crosses the judgement line once per bar, and a control panel on the right holds the offset
// slider, the fine adjustment buttons and the navigation buttons. The stage and the panel
// reproduce the calibration activity layout and drawing.
namespace rechigros::app {

struct CalibrationArtwork {
  std::string selection;
  std::filesystem::path tap, sheet;
  render::skin::ResolvedMaterials materials;
};

namespace {

constexpr double kLoopSeconds = 2.0;
constexpr double kNoteHitSeconds = 1.0;
constexpr double kNoteSpawnSeconds = 1.5;
constexpr double kNoteFallSeconds = 1.5;
constexpr std::uint32_t kApIndicatorColor = 0xFFFEFFA9U; // 254, 255, 169

// Stage geometry of the calibration view.
constexpr float kJudgeLineHeightFactor = 0.28F;
constexpr float kJudgeLineYFactor = 0.75F;
constexpr float kNoteWidthFactor = 0.1234375F;
constexpr const char* kCalibrationHint = "听到节拍时点击左侧区域，调整到音符与判定线同时到达";

struct Metrics {
  ui::Canvas canvas;
  float scale{1.0F};
  float density{1.75F};
  float width{};
  float height{};

  [[nodiscard]] float dp(float value) const { return std::round(value * density); }
  [[nodiscard]] ui::Box pixelBox(float x0, float y0, float x1, float y1) const {
    return ui::Box{(x0 - canvas.origin.x) / scale, (y0 - canvas.origin.y) / scale,
        (x1 - canvas.origin.x) / scale, (y1 - canvas.origin.y) / scale};
  }
};

Metrics metrics() {
  Metrics result;
  result.canvas = ui::canvas();
  result.scale = std::max(0.01F, result.canvas.scale);
  result.density = result.canvas.dp(1.0F);
  result.width = result.canvas.viewport.x;
  result.height = result.canvas.viewport.y;
  return result;
}

void drawTextPx(ui::Paint* drawList, const Metrics& m, float left, float centerY, float width,
    float sizeDp, bool bold, ui::Color color, const std::string& text,
    ui::HAlign align = ui::HAlign::Left) {
  if (drawList == nullptr || text.empty() || width <= 0.0F) return;
  // Platform text views measure a little taller than the bare font metrics; use the same
  // factor for every panel line so the stack keeps the designed proportions.
  const float boxHeight = std::round(sizeDp * m.density * 1.2F);
  ui::TextStyle style;
  style.sizeDp = sizeDp;
  style.bold = bold;
  style.color = color;
  style.align = align;
  style.valign = ui::VAlign::Middle;
  style.fitWidth = true;
  const ui::Box box =
      m.pixelBox(left, centerY - boxHeight * 0.5F, left + width, centerY + boxHeight * 0.5F);
  ui::drawLabel(drawList, m.canvas, box, text, style, 0.0);
}

// Length in bytes of the UTF-8 sequence that starts at `index`.
std::size_t utf8LengthAt(const std::string& text, std::size_t index) {
  if (index >= text.size()) return 0;
  const auto lead = static_cast<unsigned char>(text[index]);
  std::size_t length = 1;
  if ((lead & 0x80U) == 0) {
    length = 1;
  } else if ((lead & 0xE0U) == 0xC0U) {
    length = 2;
  } else if ((lead & 0xF0U) == 0xE0U) {
    length = 3;
  } else if ((lead & 0xF8U) == 0xF0U) {
    length = 4;
  }
  return std::min(length, text.size() - index);
}

// Breaks a single line of text at codepoint boundaries so it fits `maxWidthPx`.
std::vector<std::string> wrapText(const Metrics& m, const std::string& text, float sizeDp,
    float maxWidthPx) {
  std::vector<std::string> lines;
  std::string current;
  std::size_t index = 0;
  while (index < text.size()) {
    const std::size_t length = utf8LengthAt(text, index);
    const std::string candidate = current + text.substr(index, length);
    const float width = ui::labelWidth(m.canvas, candidate, sizeDp, false) * m.scale;
    if (width > maxWidthPx && !current.empty()) {
      lines.push_back(current);
      current.clear();
      continue;
    }
    current = candidate;
    index += length;
  }
  if (!current.empty()) lines.push_back(current);
  return lines;
}

const std::vector<std::string>& wrappedHint(const Metrics& m, float width) {
  struct CachedHint {
    float scale{};
    float density{};
    float width{};
    std::vector<std::string> lines;
  };
  static std::vector<CachedHint> cache;
  for (const auto& entry : cache) {
    if (entry.scale == m.scale && entry.density == m.density && entry.width == width) {
      return entry.lines;
    }
  }
  if (cache.size() >= 4) cache.clear();
  cache.push_back({m.scale, m.density, width, wrapText(m, kCalibrationHint, 13.0F, width)});
  return cache.back().lines;
}

double wrapLoop(double value) {
  double result = std::fmod(value, kLoopSeconds);
  if (result < 0.0) result += kLoopSeconds;
  return result;
}

// Normalised fall progress in [0,1], or NaN while the note is between the spawn and hit times.
double noteDrawProgress(double loopTime) {
  if (loopTime >= kNoteSpawnSeconds) {
    return (loopTime - kNoteSpawnSeconds) / kNoteFallSeconds;
  }
  if (loopTime <= kNoteHitSeconds) {
    return (loopTime + kLoopSeconds - kNoteSpawnSeconds) / kNoteFallSeconds;
  }
  return std::numeric_limits<double>::quiet_NaN();
}

double noteMarkerProgress(double loopTime) {
  if (loopTime >= kNoteSpawnSeconds) {
    return (loopTime - kNoteSpawnSeconds) / kNoteFallSeconds;
  }
  return (loopTime + kLoopSeconds - kNoteSpawnSeconds) / kNoteFallSeconds;
}

struct HitEffect {
  float x{};
  float y{};
  double startSec{};
  float rotateDeg[4]{};
  float radiusBase[4]{};
  float sheetRotateDeg{};
};

struct TouchMarker {
  double startSec{};
  float y{};
};

struct StageState {
  bool wasBeforeHit{};
  bool wasBeforeSound{};
  double previousLoopTime{-1.0};
  float lastNoteY{};
  // Height of the tap marker for this frame. It follows the marker progress alone, so it stays
  // valid while the note itself is between draws, and input reads it instead of the note's
  // visibility.
  float markerY{};
  bool markerVisible{};
  std::vector<HitEffect> hitEffects;
  std::vector<TouchMarker> touchMarkers;
  std::mt19937 random{0xC411B47EU};
  render::skin::ResolvedMaterials materials;
  std::uint64_t hitFxTexture{};
  int hitFxWidth{};
  int hitFxHeight{};
  std::uint64_t noteTexture{};
  int noteWidth{};
  int noteHeight{};
};

StageState& stageState() {
  static StageState state;
  return state;
}

void resetStage() {
  StageState& state = stageState();
  state.wasBeforeHit = false;
  state.wasBeforeSound = false;
  state.previousLoopTime = -1.0;
  state.lastNoteY = 0.0F;
  state.markerY = 0.0F;
  state.markerVisible = false;
  state.hitEffects.clear();
  state.touchMarkers.clear();
  state.random.seed(0xC411B47EU);
}

struct PanelLayout {
  float x{};
  float width{};
  float paddingX{};
  float paddingY{};
  float innerWidth{};
  float titleHeight{};
  float hintTop{};
  float hintHeight{};
  float valueTop{};
  float valueHeight{};
  float sliderTop{};
  float sliderHeight{};
  float stepTop{};
  float stepHeight{};
  float resetTop{};
  float buttonHeight{};
  float resetHeight{};
  float doneTop{};
};

PanelLayout panelLayout(const Metrics& m) {
  PanelLayout layout;
  const float requested = m.dp(320.0F);
  layout.width = std::min(requested, m.width * 0.45F);
  layout.x = m.width - layout.width;
  layout.paddingX = m.dp(20.0F);
  layout.paddingY = m.dp(18.0F);
  layout.innerWidth = std::max(1.0F, layout.width - layout.paddingX * 2.0F);

  const float titlePx = 20.0F * m.density;
  const float hintPx = 13.0F * m.density;
  const float valuePx = 28.0F * m.density;
  layout.titleHeight = std::round(titlePx * 1.2F);
  layout.hintTop = m.dp(30.0F) + m.dp(14.0F); // title start plus its top margin
  {
    const auto& lines = wrappedHint(m, m.dp(320.0F) - m.dp(40.0F));
    const float lineHeight = std::round(hintPx * 1.2F);
    layout.hintHeight = lineHeight * static_cast<float>(std::max<std::size_t>(1, lines.size()));
  }
  layout.valueTop = layout.hintTop + layout.hintHeight + m.dp(24.0F);
  layout.valueHeight = std::round(valuePx * 1.2F);
  layout.sliderTop = layout.valueTop + layout.valueHeight + m.dp(12.0F);
  layout.sliderHeight = m.dp(48.0F);
  layout.stepTop = layout.sliderTop + layout.sliderHeight + m.dp(16.0F);
  layout.stepHeight = m.dp(48.0F);
  layout.buttonHeight = m.dp(48.0F);
  layout.resetHeight = layout.stepTop + layout.stepHeight;
  layout.resetHeight += m.dp(16.0F); // flexible spacer minimum
  layout.doneTop = 0.0F;
  return layout;
}

// Small helper mirroring the immediate-mode pointer handling used elsewhere on the screens.
struct PointerSnapshot {
  ui::Point position{};
  bool down{};
  bool clicked{};
  bool released{};
};

PointerSnapshot pointerSnapshot() {
  PointerSnapshot snapshot;
  snapshot.position = ui::input().pointer;
  snapshot.down = ui::input().down;
  snapshot.clicked = ui::input().pressed;
  snapshot.released = ui::input().released;
  return snapshot;
}

struct PanelPointer {
  std::string activeKey;
};

PanelPointer& panelPointer() {
  static PanelPointer pointer;
  return pointer;
}

bool contains(ui::Point point, float x0, float y0, float x1, float y1) {
  return point.x >= x0 && point.x <= x1 && point.y >= y0 && point.y <= y1;
}

bool buttonPressed(const char* key, float x0, float y0, float x1, float y1) {
  PanelPointer& pointer = panelPointer();
  const PointerSnapshot snapshot = pointerSnapshot();
  const auto control = ui::control(key, {{x0, y0}, {x1, y1}});
  const bool inside = contains(snapshot.position, x0, y0, x1, y1);
  if (control.pressed && snapshot.clicked && snapshot.released && inside
      && pointer.activeKey.empty()) return true;
  if (snapshot.clicked && inside && pointer.activeKey.empty()) {
    pointer.activeKey = key;
    return false;
  }
  if (pointer.activeKey == key && snapshot.released) {
    pointer.activeKey.clear();
    return inside;
  }
  return false;
}

void drawRoundedButton(ui::Paint* drawList, const Metrics& m, float x, float y, float width,
    float height, const std::string& label) {
  const float radius = m.dp(8.0F);
  drawList->fillRect(ui::Point(x, y), ui::Point(x + width, y + height), ui::argb(0xFF263343U),
      radius);
  ui::drawRect(drawList, ui::Point(x, y), ui::Point(x + width, y + height),
      ui::argb(0xFF4A5A6EU), radius, std::max(1.0F, m.dp(1.0F)));
  const float centerY = y + height * 0.5F;
  drawTextPx(drawList, m, x, centerY, width, 14.0F, true, ui::argb(0xFFF3F7FBU), label,
      ui::HAlign::Center);
}

// Material slider: rounded track with the active part in the accent colour and a circular
// thumb with a translucent halo.
void drawSlider(ui::Paint* drawList, const Metrics& m, float x, float y, float width,
    float height, float value, float from, float to) {
  const float trackHeight = std::max(2.0F, m.dp(4.0F));
  const float trackLeft = x + m.dp(10.0F);
  const float trackRight = x + width - m.dp(10.0F);
  const float centerY = y + height * 0.5F;
  const float fraction = to > from ? std::clamp((value - from) / (to - from), 0.0F, 1.0F) : 0.0F;
  const float thumbRadius = m.dp(10.0F);
  const float thumbX = trackLeft + (trackRight - trackLeft) * fraction;
  const float radius = trackHeight * 0.5F;
  drawList->fillRect(ui::Point(trackLeft, centerY - radius),
      ui::Point(trackRight, centerY + radius), ui::argb(0x3DFFFFFFU), radius);
  drawList->fillRect(ui::Point(trackLeft, centerY - radius), ui::Point(thumbX, centerY + radius),
      ui::argb(0xFF56D6C9U), radius);
  drawList->circle(ui::Point(thumbX, centerY), thumbRadius * 2.0F,
      ui::argb(0x1F56D6C9U), 32);
  drawList->circle(ui::Point(thumbX, centerY), thumbRadius, ui::argb(0xFF56D6C9U), 32);
}

// One frame of the hit effect atlas plus its square particles.
void drawHitEffects(const Metrics& m, ui::Paint* drawList, float stageWidth, float noteWidth,
    double nowSec) {
  StageState& state = stageState();
  const auto& skin = state.materials;
  const int columns = std::clamp(skin.hitFx[0], 1, std::max(1, state.hitFxWidth));
  const int rows = std::clamp(skin.hitFx[1], 1, std::max(1, state.hitFxHeight));
  const float effectSize = render::fx::hitEffectCanvasWidth(noteWidth, 1.0F, skin.hitFxScale);
  const float particleScale = stageWidth / 4040.0F * 3.0F * skin.hitFxScale;
  const float baseParticleSize = particleScale * 30.0F;
  const float duration = std::max(0.001F, skin.hitFxDuration);
  const auto sheetColour = [&](bool tinted, float alpha) {
    const auto& c = skin.perfect;
    return ui::color(tinted ? std::lround(c.red * 255) : 255, tinted ? std::lround(c.green * 255) : 255,
        tinted ? std::lround(c.blue * 255) : 255, std::lround(alpha * 255));
  };
  const auto particleColour = [&](float alpha) {
    const float* c = skin.perfectFromSkin ? &skin.perfect.red : game::PERFECT_COLOR;
    return ui::color(std::lround(c[0] * 255), std::lround(c[1] * 255), std::lround(c[2] * 255),
        std::lround(alpha * 255));
  };

  for (auto iterator = state.hitEffects.begin(); iterator != state.hitEffects.end();) {
    const float p = static_cast<float>((nowSec - iterator->startSec) / duration);
    if (p >= 1.0F) {
      iterator = state.hitEffects.erase(iterator);
      continue;
    }
    if (p < 0.0F) {
      ++iterator;
      continue;
    }

    if (state.hitFxTexture != 0 && state.hitFxWidth > 0 && state.hitFxHeight > 0) {
      const int frameWidth = state.hitFxWidth / columns;
      const int frameHeight = state.hitFxHeight / rows;
      if (frameWidth > 2 && frameHeight > 2) {
        int index = static_cast<int>(std::floor(p * columns * rows));
        index = std::clamp(index, 0, columns * rows - 1);
        const int column = index % columns;
        const int row = index / columns;
        const float u0 = (column + 0.5F / frameWidth) / columns;
        const float v0 = (row + 0.5F / frameHeight) / rows;
        const float u1 = (column + 1.0F - 0.5F / frameWidth) / columns;
        const float v1 = (row + 1.0F - 0.5F / frameHeight) / rows;
        const auto tint = sheetColour(skin.hitFxTinted, skin.perfect.alpha);
        const float half = effectSize * 0.5F;
        const float radians = iterator->sheetRotateDeg * 3.14159265358979F / 180.0F;
        const float cosine = std::cos(radians);
        const float sine = std::sin(radians);
        const auto rotated = [&](float dx, float dy) {
          return ui::Point(iterator->x + dx * cosine - dy * sine,
              iterator->y + dx * sine + dy * cosine);
        };
        drawList->imageQuad(static_cast<std::uint64_t>(state.hitFxTexture),
            rotated(-half, -half), rotated(half, -half), rotated(half, half), rotated(-half, half),
            ui::Point(u0, v0), ui::Point(u1, v0), ui::Point(u1, v1), ui::Point(u0, v1), tint);
      }
    }

    const float k = 9.0F * p / (8.0F * p + 1.0F);
    const float alpha = 1.0F - p;
    const float size = baseParticleSize
        * ((((0.2078F * p - 1.6524F) * p) + 1.6399F) * p + 0.4988F);
    const ui::Color particleColor = particleColour(alpha);
    for (int index = 0; !skin.hideParticles && index < 4; ++index) {
      const float particleRadius = particleScale * iterator->radiusBase[index] * k;
      const double radians = static_cast<double>(iterator->rotateDeg[index]) * 3.14159265358979
          / 180.0;
      const float px = iterator->x + static_cast<float>(particleRadius * std::cos(radians));
      const float py = iterator->y + static_cast<float>(particleRadius * std::sin(radians));
      drawList->fillRect(ui::Point(px - size * 0.5F, py - size * 0.5F),
          ui::Point(px + size * 0.5F, py + size * 0.5F), particleColor);
    }
    ++iterator;
  }
}

void drawTouchMarkers(const Metrics& m, ui::Paint* drawList, float centerX, float lineWidth,
    double nowSec) {
  StageState& state = stageState();
  const float halfThickness = 1.0F * m.density;
  for (auto iterator = state.touchMarkers.begin(); iterator != state.touchMarkers.end();) {
    const float progress = static_cast<float>(nowSec - iterator->startSec);
    if (progress >= 1.0F) {
      iterator = state.touchMarkers.erase(iterator);
      continue;
    }
    const float clamped = std::max(0.0F, progress);
    const float alpha = 1.0F - clamped;
    const ui::Color color = ui::color(255, 255, 255,
        static_cast<int>(std::lround(255.0F * std::clamp(alpha, 0.0F, 1.0F))));
    const float half = lineWidth * 0.5F * clamped;
    drawList->fillRect(ui::Point(centerX - half, iterator->y - halfThickness),
        ui::Point(centerX + half, iterator->y + halfThickness), color);
    ++iterator;
  }
}

void drawStage(AppContext& context, const Metrics& m, const PanelLayout& panel, double nowSec) {
  ui::Paint* drawList = ui::paint();
  StageState& state = stageState();

  // Vertical gradient backdrop of the stage.
  drawList->fillGradient(ui::Point(0.0F, 0.0F), ui::Point(m.width, m.height * 0.5F),
      ui::argb(0xFF10131AU), ui::argb(0xFF10131AU), ui::argb(0xFF151A23U),
      ui::argb(0xFF151A23U));
  drawList->fillGradient(ui::Point(0.0F, m.height * 0.5F), ui::Point(m.width, m.height),
      ui::argb(0xFF151A23U), ui::argb(0xFF151A23U), ui::argb(0xFF0D1016U),
      ui::argb(0xFF0D1016U));

  const float playRight = std::max(m.width * 0.55F, m.width - panel.width);
  const float centerX = playRight * 0.5F;
  const float lineHalf = playRight * kJudgeLineHeightFactor;
  const float lineY = m.height * kJudgeLineYFactor;
  const float noteWidth = playRight * kNoteWidthFactor;
  const float noteAspect = state.noteWidth > 0 && state.noteHeight > 0
      ? static_cast<float>(state.noteHeight) / static_cast<float>(state.noteWidth)
      : 0.36F;
  const float noteHeight = noteWidth * noteAspect;

  const auto position = context.calibration.audioLoaded && context.audio != nullptr
      ? context.audio->playbackPosition() : audio::AudioEngine::PlaybackPosition{};
  const double offset = static_cast<double>(context.calibration.offsetMs) / 1000.0;
  const double loopTime = wrapLoop(position.audibleSec - offset);
  const double progress = noteDrawProgress(loopTime);
  const bool beforeSound = std::isfinite(noteDrawProgress(wrapLoop(position.generatedSec - offset)));
  if (state.wasBeforeSound && !beforeSound && context.audio != nullptr) {
    context.audio->triggerSoundEffect(1);
  }
  state.wasBeforeSound = beforeSound;

  // The tap marker sits at the position the note would occupy at the marker progress. That
  // position is recorded every frame, before and independently of the drawing branch, so input
  // still knows where the note is while it is not being drawn. The note's own visibility does not
  // enter the decision; only the marker height against the stage does.
  {
    const double markerProgress = noteMarkerProgress(loopTime);
    const float markerY = lineY * static_cast<float>(markerProgress);
    state.markerY = markerY;
    state.markerVisible = markerY >= 0.0F && markerY <= m.height;
  }

  // Judgement line; a skin-declared perfect colour takes precedence just like gameplay. The
  // built-in AP indicator remains the fallback when no skin colour was declared.
  const auto& perfect = state.materials.perfect;
  const ui::Color lineColor = state.materials.perfectFromSkin
      ? ui::color(std::lround(perfect.red * 255), std::lround(perfect.green * 255),
          std::lround(perfect.blue * 255), std::lround(perfect.alpha * 255))
      : (context.settings.apfcIndicator ? ui::argb(kApIndicatorColor)
                                        : ui::color(255, 255, 255, 255));
  drawList->fillRect(ui::Point(centerX - lineHalf, lineY - m.dp(2.0F)),
      ui::Point(centerX + lineHalf, lineY + m.dp(2.0F)), lineColor);

  if (std::isfinite(progress)) {
    const float y = lineY * static_cast<float>(progress);
    state.lastNoteY = y;
    if (state.noteTexture != 0) {
      drawList->image(static_cast<std::uint64_t>(state.noteTexture),
          ui::Point(centerX - noteWidth * 0.5F, y - noteHeight * 0.5F),
          ui::Point(centerX + noteWidth * 0.5F, y + noteHeight * 0.5F));
    }
    state.wasBeforeHit = true;
  } else {
    if (state.wasBeforeHit) {
      HitEffect effect;
      effect.x = centerX;
      effect.y = lineY;
      effect.startSec = nowSec;
      effect.sheetRotateDeg = 0.0F;
      for (int index = 0; index < 4; ++index) {
        std::uniform_real_distribution<float> rotation(0.0F, 360.0F);
        std::uniform_real_distribution<float> radius(185.0F, 265.0F);
        effect.rotateDeg[index] = rotation(state.random);
        effect.radiusBase[index] = radius(state.random);
      }
      state.hitEffects.push_back(effect);
    }
    state.wasBeforeHit = false;
  }

  // Touch input on the stage records an expanding marker at the theoretical note height. The
  // recorded position is used as-is, so a tap still leaves a marker after the note has passed the
  // judgement line and stopped being drawn.
  const PointerSnapshot snapshot = pointerSnapshot();
  if (snapshot.clicked && snapshot.position.x < m.width - panel.width) {
    if (state.markerVisible) {
      state.touchMarkers.push_back(TouchMarker{nowSec, state.markerY});
    }
  }

  drawHitEffects(m, drawList, playRight, noteWidth, nowSec);
  const float lineWidth = std::max(centerX, m.width - centerX) * 2.0F;
  drawTouchMarkers(m, drawList, centerX, lineWidth, nowSec);
}

void drawPanel(AppContext& context, const Metrics& m, const PanelLayout& panel, double nowSec) {
  ui::Paint* drawList = ui::paint();
  PanelPointer& pointer = panelPointer();

  // Panel surface.
  drawList->fillRect(ui::Point(panel.x, 0.0F), ui::Point(m.width, m.height),
      ui::argb(0xCC1B222DU));

  const float contentX = panel.x + panel.paddingX;
  const float contentTop = panel.paddingY;
  float y = contentTop;

  // Title.
  y += panel.titleHeight * 0.5F;
  drawTextPx(drawList, m, contentX, y, panel.innerWidth, 20.0F, true, ui::argb(0xFFF3F7FBU),
      "延迟校准", ui::HAlign::Center);
  y += panel.titleHeight * 0.5F + m.dp(14.0F);

  // Hint, wrapped to the panel width.
  {
    const auto& lines = wrappedHint(m, panel.innerWidth);
    const float lineHeight = std::round(13.0F * m.density * 1.2F);
    for (const auto& line : lines) {
      y += lineHeight * 0.5F;
      drawTextPx(drawList, m, contentX, y, panel.innerWidth, 13.0F, false, ui::argb(0xFFA9B4C2U),
          line, ui::HAlign::Center);
      y += lineHeight * 0.5F;
    }
  }
  y += m.dp(24.0F);

  // Offset value.
  {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%d ms",
        static_cast<int>(std::lround(context.calibration.offsetMs)));
    const float boxHeight = std::round(28.0F * m.density * 1.2F);
    y += boxHeight * 0.5F;
    drawTextPx(drawList, m, contentX, y, panel.innerWidth, 28.0F, true, ui::argb(0xFFF3F7FBU),
        buffer, ui::HAlign::Center);
    y += boxHeight * 0.5F + m.dp(12.0F);
  }

  // Offset slider. A press jumps to the pressed position, then drags continuously.
  const float sliderTop = y;
  const float sliderHeight = panel.sliderHeight;
  {
    const PointerSnapshot snapshot = pointerSnapshot();
    const bool inside = contains(snapshot.position, contentX, sliderTop, contentX + panel.innerWidth,
        sliderTop + sliderHeight);
    if (snapshot.clicked && inside && pointer.activeKey.empty()) pointer.activeKey = "slider";
    if (pointer.activeKey == "slider") {
      if (snapshot.down || snapshot.released) {
        const float trackLeft = contentX + m.dp(10.0F);
        const float trackRight = contentX + panel.innerWidth - m.dp(10.0F);
        const float fraction = std::clamp((snapshot.position.x - trackLeft)
                / std::max(1.0F, trackRight - trackLeft), 0.0F, 1.0F);
        context.calibration.offsetMs = -500.0F + fraction * 1000.0F;
      }
      if (snapshot.released) pointer.activeKey.clear();
    }
  }
  drawSlider(drawList, m, contentX, sliderTop, panel.innerWidth, sliderHeight,
      context.calibration.offsetMs, -500.0F, 500.0F);
  y += sliderHeight + m.dp(16.0F);

  // Fine adjustment buttons.
  {
    const float gap = m.dp(3.0F);
    const float buttonWidth = (panel.innerWidth - gap * 8.0F) / 4.0F;
    const char* const labels[4] = {"-50", "-5", "+5", "+50"};
    const int deltas[4] = {-50, -5, 5, 50};
    for (int index = 0; index < 4; ++index) {
      const float buttonX = contentX + gap * (1.0F + static_cast<float>(index) * 2.0F)
          + buttonWidth * static_cast<float>(index);
      char key[16];
      std::snprintf(key, sizeof(key), "step%d", index);
      if (buttonPressed(key, buttonX, y, buttonX + buttonWidth, y + panel.stepHeight)) {
        context.calibration.offsetMs = std::clamp(
            context.calibration.offsetMs + static_cast<float>(deltas[index]), -500.0F, 500.0F);
      }
      drawRoundedButton(drawList, m, buttonX, y, buttonWidth, panel.stepHeight, labels[index]);
    }
  }
  y += panel.stepHeight;

  // Flexible spacer keeps the action buttons on the bottom edge of the panel.
  const float resetHeight = panel.buttonHeight;
  const float doneHeight = panel.buttonHeight;
  const float bottomMargin = m.dp(10.0F);
  const float buttonsTop = m.height - panel.paddingY - doneHeight - bottomMargin - resetHeight;
  y = std::max(y + m.dp(16.0F), buttonsTop);

  if (buttonPressed("reset", contentX, y, contentX + panel.innerWidth, y + resetHeight)) {
    context.calibration.offsetMs = 0.0F;
  }
  drawRoundedButton(drawList, m, contentX, y, panel.innerWidth, resetHeight, "重置");
  y += resetHeight + bottomMargin;

  if (buttonPressed("done", contentX, y, contentX + panel.innerWidth, y + doneHeight)) {
    exitCalibration(context, true);
    return;
  }
  drawRoundedButton(drawList, m, contentX, y, panel.innerWidth, doneHeight, "完成");

  (void)nowSec;
}

} // namespace

void prefetchCalibrationAudio(AppContext& context) {
  if (context.audio == nullptr) return;
  context.audio->beginSoundEffectPrefetch(platform::assetRoot(), installedSkinDirectory(context));
  const auto rate = context.audio->outputSampleRate();
  if (rate == 0) return;
  if (context.calibrationAudioLoad.valid()) {
    if (context.calibrationAudioLoad.wait_for(std::chrono::seconds(0))
        != std::future_status::ready) return;
    context.calibrationAudio = context.calibrationAudioLoad.get();
  }
  if (context.calibrationAudioRate == rate && (context.calibrationAudio.buffer.empty()
      || context.calibrationAudio.buffer.sampleRate() == rate)) return;
  context.calibrationAudio = {};
  context.calibrationAudioRate = rate;
  const auto root = platform::assetRoot();
  context.calibrationAudioLoad = std::async(std::launch::async, [root, rate] {
    const auto path = platform::AssetManager::materialize(root, "audio/calibration.wav");
    return AppContext::CalibrationAudio{path, audio::Decoder::decodeFile(path, rate)};
  });
}

static bool prepareArtwork(AppContext& context) {
  if (!render::gl::contextAvailable()) return true;
  auto& artwork = context.calibrationArtwork;
  if (!artwork || artwork->selection != context.settings.selectedSkin) {
    artwork = std::make_shared<CalibrationArtwork>();
    artwork->selection = context.settings.selectedSkin;
    const auto directory = installedSkinDirectory(context);
    const auto pack = render::skin::loadBuiltInPack(platform::assetRoot());
    const auto skin = directory.empty() ? std::nullopt : render::skin::loadSkinConfig(directory);
    artwork->materials = render::skin::resolveMaterials(pack, skin ? &*skin : nullptr);
    artwork->tap = render::skin::resolveSkinFile(directory, "click.png");
    artwork->sheet = render::skin::resolveSkinFile(directory, "hit_fx.png");
  }
  auto& state = stageState();
  const auto fetch = [&](std::filesystem::path& path, const char* fallback) {
    if (path.empty()) path = platform::assetRoot() / fallback;
    auto id = context.textures.textureFor(path);
    if (!id && context.textures.textureReady(path) && path != platform::assetRoot() / fallback) {
      path = platform::assetRoot() / fallback;
      id = context.textures.textureFor(path);
    }
    return id;
  };
  state.materials = artwork->materials;
  state.noteTexture = fetch(artwork->tap, "res/click.png");
  state.noteWidth = context.textures.width(state.noteTexture);
  state.noteHeight = context.textures.height(state.noteTexture);
  state.hitFxTexture = fetch(artwork->sheet, "res/hit_fx.png");
  state.hitFxWidth = context.textures.width(state.hitFxTexture);
  state.hitFxHeight = context.textures.height(state.hitFxTexture);
  // Do not start the calibration clock until both the note and the selected hit-effect sheet are
  // ready. A large skin atlas is uploaded incrementally by TextureCache; drawing the page while it
  // is still pending used to make the first hits silently fall back to the built-in material.
  const bool noteReady = state.noteTexture != 0 || context.textures.textureReady(artwork->tap);
  const bool hitFxReady = state.hitFxTexture != 0 || context.textures.textureReady(artwork->sheet);
  return noteReady && hitFxReady;
}

bool prepareCalibrationScreen(AppContext& context) {
  prefetchCalibrationAudio(context);
  const bool ready = prepareArtwork(context);
  const Metrics m = metrics();
  struct PreparedGlyphs {
    float density{};
    float framebufferScale{};
    std::uint64_t texture{};
    int run{};
    std::size_t cursor{};
  };
  static PreparedGlyphs prepared;
  const auto texture = ui::fontCache().textureId();
  const float framebuffer = ui::metrics().framebufferScale.x;
  if (texture == 0) return ready;
  if (prepared.density != m.density || prepared.framebufferScale != framebuffer
      || prepared.texture != texture) {
    prepared = {m.density, framebuffer, texture};
  }
  struct GlyphRun {
    const char* text;
    float sizeDp;
    bool bold;
  };
  static const GlyphRun runs[] = {
      {kCalibrationHint, 13.0F, false}, {"延迟校准", 20.0F, true},
      {"-0123456789 ms", 28.0F, true}, {"-50-5+5+50重置完成", 14.0F, true}};
  const auto started = std::chrono::steady_clock::now();
  int count = 0;
  while (prepared.run < static_cast<int>(std::size(runs)) && count < 2) {
    const auto& run = runs[prepared.run];
    const std::string_view text(run.text);
    if (prepared.cursor >= text.size()) {
      ++prepared.run;
      prepared.cursor = 0;
      continue;
    }
    std::size_t length = 0;
    const auto codepoint = ui::UiFontCache::decode(text, prepared.cursor, length);
    if (length == 0) break;
    prepared.cursor += length;
    (void)ui::fontCache().glyph(codepoint, m.canvas.dp(run.sizeDp) * framebuffer, run.bold);
    ++count;
    if (std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count() >= 0.5) break;
  }
  return ready;
}

void drawCalibrationScreen(AppContext& context) {
  const Metrics m = metrics();
  const auto panel = panelLayout(m);
  if (ui::keyPressed(SDLK_ESCAPE)) {
    exitCalibration(context, true);
    return;
  }
  const bool tapReady = prepareArtwork(context);
  auto& page = context.calibration;
  if (!page.audioLoaded) {
    auto* audio = context.audio;
    if (audio && !page.outputTicket) {
      resetStage();
      // Calibration uses the same interactive output profile as a manual play run. On Android this
      // keeps the silent PowerSaving anchor and the real hit stream on the same route as gameplay.
      page.outputTicket = audio->requestPlaybackOutputPreparation(true);
    }
    using State = audio::OutputPreparation::State;
    const auto output = audio ? audio->playbackOutputState(page.outputTicket) : State::Failed;
    prefetchCalibrationAudio(context);
    if (output == State::Pending || (output == State::Ready &&
        (context.calibrationAudioLoad.valid() || !tapReady
            || !audio->soundEffectsPrefetchDone()))) {
      drawStage(context, m, panel, context.nowSec);
      drawPanel(context, m, panel, context.nowSec);
      return;
    }
    auto& music = context.calibrationAudio;
    if (output == State::Ready && !music.buffer.empty()) {
      if (!audio->loadSoundEffects(platform::assetRoot(), installedSkinDirectory(context))) {
        drawStage(context, m, panel, context.nowSec);
        ui::paint()->fillRect(ui::Point(panel.x, 0.0F), ui::Point(m.width, m.height),
            ui::argb(0xCC1B222DU));
        notify(context, "打击音效加载失败");
        exitCalibration(context, false);
        return;
      }
      audio->stop();
      audio->setMusicVolume(context.settings.musicVolume);
      audio->setSoundEffectVolume(context.settings.soundEffectVolume);
      audio->setPlaybackSpeed(1.0F);
      if (audio->installDecodedMusic(music.buffer, music.path)) {
        audio->setMusicLooping(true);
        audio->play();
        page.audioLoaded = true;
      }
    }
    if (!page.audioLoaded) {
      drawStage(context, m, panel, context.nowSec);
      ui::paint()->fillRect(ui::Point(panel.x, 0.0F), ui::Point(m.width, m.height),
          ui::argb(0xCC1B222DU));
      notify(context, "校准音频加载失败");
      exitCalibration(context, false);
      return;
    }
  }

  drawStage(context, m, panel, context.nowSec);
  drawPanel(context, m, panel, context.nowSec);

  if (!ui::input().down) panelPointer().activeKey.clear();

}

void exitCalibration(AppContext& context, bool apply) {
  if (context.audio != nullptr) {
    context.audio->stop();
    context.audio->releasePlaybackOutput(context.calibration.outputTicket);
    context.calibration.outputTicket = 0;
    context.audio->setMusicLooping(false);
    context.audio->setLowPassEnabled(false);
    context.audio->setMusicVolume(context.settings.musicVolume);
    context.audio->setSoundEffectVolume(context.settings.soundEffectVolume);
    context.audio->setPlaybackSpeed(1.0F);
  }
  context.calibration.audioLoaded = false;
  context.calibration.markers.clear();
  resetStage();
  if (apply) {
    context.settings.audioOffsetMs =
        std::clamp(static_cast<int>(std::lround(context.calibration.offsetMs)), -500, 500);
    context.settingsDirty = true;
  }
  commitSettings(context);
  navigateTo(context, context.calibration.returnTo);
}

// Read-only view of the stage state the input path consumes. Verification runs use it to inspect
// the tap marker after a synthetic press; querying it changes nothing.
void calibrationTapMarkerDiagnostics(float& markerY, bool& markerVisible,
    std::size_t& touchMarkerCount) {
  const StageState& state = stageState();
  markerY = state.markerY;
  markerVisible = state.markerVisible;
  touchMarkerCount = state.touchMarkers.size();
}

} // namespace rechigros::app
