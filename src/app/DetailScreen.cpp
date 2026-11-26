#include "rechigros/app/AppContext.hpp"
#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/chart/RpePackage.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <optional>
#include <string>

namespace rechigros::app {
namespace {

constexpr float kSkewSlope = 0.2679492F; // tan(15 degrees)
constexpr float kCanvasHeight = 415.0F;

// The page is authored on the reference's 731 x 415 design canvas. One design unit equals one
// density value of the reference layout, so the panel numbers below are used as written in the
// reference source. The scaled canvas is anchored to the top-left corner of the window (the
// reference keeps a strip of unused viewport on the right rather than letterboxing both sides),
// and the few unscaled corner controls hug the real window edges on top of it.
constexpr float kTitleTop = 82.0F;
constexpr float kTitleWidth = 342.0F;
constexpr float kTitleHeight = 56.0F;
constexpr float kInfoTop = 138.0F;
constexpr float kInfoWidth = 318.0F;
constexpr float kInfoHeight = 120.0F;
constexpr float kChipBackLeft = 312.0F;
constexpr float kChipBackTop = 82.0F;
constexpr float kChipBackWidth = 116.0F;
constexpr float kChipBackHeight = 56.0F;
constexpr float kChipLeft = 316.0F;
constexpr float kChipTop = 68.0F;
constexpr float kChipWidth = 108.0F;
constexpr float kChipHeight = 82.0F;
constexpr float kScoreWidth = 376.0F;
constexpr float kScoreHeight = 62.0F;
constexpr float kScoreBottom = 56.0F;
constexpr float kGradeSize = 44.0F;
constexpr float kCoverAlpha = 0.34F;

// Glyph sizes. These labels sit inside the scaled canvas of the reference page, so their pixel
// size is the layout value multiplied by the canvas scale. ui::TextStyle sizes are density units
// and the canvas already carries the display scale, hence the conversion through kDensityRatio.
constexpr float kCanvasTextScale = 1.0F / ui::kDensityRatio;

// Reference design sizes of the labels.
constexpr float kNameSize = 19.4F;
constexpr float kInfoKeySize = 7.6F;
constexpr float kInfoValueSize = 9.0F;
constexpr float kChipTextSize = 20.0F;
constexpr float kScoreTextSize = 36.0F;
constexpr float kAccuracyTextSize = 20.0F;

ui::Canvas detailCanvas() {
  ui::Canvas canvas = ui::canvas();
  canvas.origin = ImVec2(0.0F, 0.0F);
  return canvas;
}

// Corner controls are laid out in real pixels in the reference (they live on the unscaled host
// view), so their density values are converted into canvas design units instead of being scaled
// with the canvas.
constexpr float kHostUnit = ui::kDensityRatio;

ui::Box hostBox(float leftDp, float topDp, float widthDp, float heightDp) {
  return ui::Box{leftDp * kHostUnit, topDp * kHostUnit, (leftDp + widthDp) * kHostUnit,
      (topDp + heightDp) * kHostUnit};
}

ui::Box shifted(const ui::Box& box, float dx, float dy = 0.0F) {
  return ui::Box{box.x0 + dx, box.y0 + dy, box.x1 + dx, box.y1 + dy};
}

ui::TextStyle canvasTextStyle(float designSize, bool bold, ImU32 color) {
  ui::TextStyle style;
  style.sizeDp = designSize * kCanvasTextScale;
  style.bold = bold;
  style.color = color;
  style.fitWidth = false;
  return style;
}

ui::TextStyle canvasFitTextStyle(float designSize, bool bold, ImU32 color) {
  ui::TextStyle style = canvasTextStyle(designSize, bold, color);
  style.fitWidth = true;
  return style;
}

std::string orUnknown(const std::string& value) {
  return value.empty() ? "Unkown" : value;
}

// The library normalises the difficulty label with an en space between the prefix and "Lv.";
// the reference page renders that separator as a plain space.
std::string plainSpaces(const std::string& value) {
  static const char* const kSpaces[] = {"\xE2\x80\x82", "\xE2\x80\x89", "\xE2\x80\x8A",
      "\xC2\xA0", "\xE3\x80\x80"};
  std::string result = value;
  for (const char* space : kSpaces) {
    const std::string from = space;
    std::size_t position = 0;
    while ((position = result.find(from, position)) != std::string::npos) {
      result.replace(position, from.size(), " ");
      ++position;
    }
  }
  return result;
}

std::string fileNameOrUnknown(const std::filesystem::path& file) {
  return file.empty() ? std::string("Unkown") : platform::pathToUtf8(file.filename());
}

std::uint64_t assetTextureSized(
    AppContext& context, const std::string& path, int maxSize, int& width, int& height) {
  const std::uint64_t texture = assetTexture(context, path, maxSize);
  width = static_cast<int>(context.textures.width(texture));
  height = static_cast<int>(context.textures.height(texture));
  return texture;
}

// Draws the icon plate. The top-wider variant has its accent drawn separately because the shared
// helper offsets that variant's strip by the skew; every other variant keeps its own accent.
void drawIconOnPlate(AppContext& context, ImDrawList* drawList, const ui::Canvas& canvas,
    const ui::Box& box, const ui::PanelStyle& style, const std::string& asset,
    bool keepAccent = false) {
  int textureWidth = 0;
  int textureHeight = 0;
  const std::uint64_t texture =
      assetTextureSized(context, asset, 128, textureWidth, textureHeight);
  ui::PanelStyle plate = style;
  if (!keepAccent) plate.accentEdge = 0;
  ui::drawIconPlate(drawList, canvas, box, plate, texture, textureWidth, textureHeight, 16.0F,
      10.0F, 3.0F);
}

// Accent strip along the slanted leading edge of a top-wider plate. The shared panel helper draws
// the strip of that variant shifted by the skew, so the plate's own variant is drawn here.
void drawTopWiderAccent(ImDrawList* drawList, const ui::Canvas& canvas, const ui::Box& box,
    const ui::PanelStyle& style) {
  if (drawList == nullptr || style.accentEdge == 0 || style.accentWidthDp <= 0.0F) return;
  const ui::PxRect rect = ui::toPixels(canvas, box);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  if (width <= 0.0F || height <= 0.0F) return;
  const float skew = std::min(std::tan(style.skewDegrees * 3.14159265F / 180.0F) * height,
      width * 0.42F);
  const float accentWidth = std::max(1.0F, canvas.dp(style.accentWidthDp));
  ImVec2 points[4] = {
      ImVec2(rect.min.x, rect.min.y),
      ImVec2(rect.min.x + accentWidth, rect.min.y),
      ImVec2(rect.min.x + skew + accentWidth, rect.max.y),
      ImVec2(rect.min.x + skew, rect.max.y),
  };
  drawList->AddConvexPolyFilled(points, 4, style.accent);
}

// The back plate centres the glyph's ink on the centroid of the visible parallelogram, which is
// what the reference does for the return icon.
void drawBackPlate(AppContext& context, ImDrawList* drawList, const ui::Canvas& canvas,
    const ui::Box& box, const ui::PanelStyle& style) {
  ui::drawPanelShape(drawList, canvas, box, style);
  int textureWidth = 0;
  int textureHeight = 0;
  const std::uint64_t texture =
      assetTextureSized(context, "res/return.png", 128, textureWidth, textureHeight);
  if (texture == 0 || textureWidth <= 0 || textureHeight <= 0) return;
  const ui::PxRect rect = ui::toPixels(canvas, box);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  const float skew = std::min(kSkewSlope * height, width * 0.42F);
  const float imageSize =
      std::max(1.0F, std::min(width - canvas.dp(32.0F), height - canvas.dp(20.0F)));
  const float assetOffset = imageSize * (0.5F - 87.337F / 200.0F);
  const float translateX = -skew * 0.25F + assetOffset;
  const float translateY = imageSize * (0.5F - 99.223F / 200.0F);
  const ui::PxRect content{ImVec2(rect.min.x + canvas.dp(16.0F) + translateX,
                               rect.min.y + canvas.dp(10.0F) + translateY),
      ImVec2(rect.max.x - canvas.dp(16.0F) + translateX,
          rect.max.y - canvas.dp(10.0F) + translateY)};
  ui::drawImage(drawList, content, texture, textureWidth, textureHeight, ui::ImageFit::FitCenter);
}

ui::PanelStyle backPlateStyle() {
  ui::PanelStyle style = ui::glassPanel(ui::argb(0x8610171DU), ui::argb(0x00FFFFFFU));
  style.strokeWidthDp = 0.0F;
  style.straightLeft = true;
  style.accentEdge = 2;
  style.accent = ui::argb(0xFFFFFFFFU);
  style.accentWidthDp = 3.2F;
  return style;
}

ui::PanelStyle topPlateStyle() {
  ui::PanelStyle style = ui::glassPanel(ui::argb(0x8610171DU), ui::argb(0x00FFFFFFU));
  style.strokeWidthDp = 0.0F;
  style.skewDegrees = 12.0F;
  style.straightRight = true;
  style.topWider = true;
  style.accentEdge = 1;
  style.accent = ui::argb(0xFFFFFFFFU);
  style.accentWidthDp = 4.2F;
  return style;
}

ui::PanelStyle sidePlateStyle() {
  ui::PanelStyle style = ui::glassPanel(ui::argb(0x8610171DU), ui::argb(0x00FFFFFFU));
  style.strokeWidthDp = 0.0F;
  style.straightRight = true;
  style.accentEdge = 1;
  style.accent = ui::argb(0xFFFFFFFFU);
  style.accentWidthDp = 3.2F;
  return style;
}

double dialogEase(double startSec, double nowSec) {
  if (startSec <= 0.0) return 1.0;
  const float t = std::clamp(static_cast<float>((nowSec - startSec) / 0.2), 0.0F, 1.0F);
  const float k = 1.0F - t;
  return static_cast<double>(1.0F - k * k * k);
}

// The information dialog: one 75 degree parallelogram carrying the title and the record
// details, with a black action strip along the bottom. The panel is as tall as the reference's
// maximum dialog height (86% of the window) and the message block expands to fill the content
// area; the reference eases the panel in from 65% size over 200 ms, back out over 140 ms, and
// dims the page behind it to half black.
// Returns false once the close animation has finished.
bool drawInfoDialog(AppContext& context, ImDrawList* drawList, const ui::Canvas& canvas,
    const ChartRecord& record, double startSec, double& closeStartSec, ImVec2 viewport) {
  const bool closing = closeStartSec > 0.0;
  float linear = 1.0F;
  if (closing) {
    const float elapsed = static_cast<float>(context.nowSec - closeStartSec);
    if (elapsed >= 0.14F) return false;
    linear = 1.0F - elapsed / 0.14F;
  } else if (startSec > 0.0) {
    linear = std::clamp(static_cast<float>((context.nowSec - startSec) / 0.2), 0.0F, 1.0F);
  }
  const float k = 1.0F - linear;
  const float eased = 1.0F - k * k * k;
  const float panelScale = 0.65F + 0.35F * eased;
  drawList->AddRectFilled(ImVec2(0.0F, 0.0F), viewport,
      IM_COL32(0, 0, 0, static_cast<int>(std::lround(127.5F * eased))));

  // The dialog lives on the unscaled window: density values become design units here, while the
  // text keeps its plain density size.
  const float design = kHostUnit;
  const float viewWidth = viewport.x / canvas.scale;
  const float viewHeight = viewport.y / canvas.scale;
  const float padH = 26.0F * design;
  const float padTop = 22.0F * design;
  const float padBottom = 16.0F * design;
  const float stripHeight = 52.0F * design;
  const float accentWidth = 3.0F * design;

  const char* const keys[] = {"曲名: ", "难度: ", "谱师: ", "曲师: ", "画师: ", "音乐: ", "谱面: "};
  const std::string values[] = {record.songName, record.difficulty,
      orUnknown(record.info.charter), orUnknown(record.info.composer),
      orUnknown(record.info.illustrator), fileNameOrUnknown(record.musicFile),
      fileNameOrUnknown(record.chartFile)};
  constexpr int kLineCount = 7;

  const float titleLine = ui::labelLineHeight(canvas, 22.0F);
  const float messageLine = ui::labelLineHeight(canvas, 17.0F);
  const float titleBlock = titleLine + 2.0F * design;
  const float ruleBlock = 6.0F * design + 2.0F * design + 12.0F * design;
  const float messageSpacing = 4.0F * design;
  const float messagePad = 4.0F * design;
  // The reference measures the panel against the maximum dialog height: the message scroll
  // expands to fill whatever the title and rule leave over.
  const float totalHeight = std::max(stripHeight * 3.0F, viewHeight * 0.86F);
  const float contentHeight = totalHeight - stripHeight;

  const float panelWidth =
      std::max(std::min(340.0F * design, viewWidth * 0.92F),
          std::min(viewWidth * 0.58F, 620.0F * design));
  const float panelLeft = (viewWidth - panelWidth) * 0.5F;
  const float panelTop = (viewHeight - totalHeight) * 0.5F;
  const float centerX = panelLeft + panelWidth * 0.5F;
  const float centerY = panelTop + totalHeight * 0.5F;
  const auto fit = [&](float x, float y) {
    return ImVec2(centerX + (x - centerX) * panelScale, centerY + (y - centerY) * panelScale);
  };
  const auto toScreen = [&](float x, float y) {
    const ImVec2 fitted = fit(x, y);
    return canvas.point(fitted.x, fitted.y);
  };

  const float slant = totalHeight * kSkewSlope;
  const float stripSlant = stripHeight * kSkewSlope;
  const float stripTop = panelTop + contentHeight;
  const float panelBottom = panelTop + totalHeight;

  ImVec2 contentPoints[4] = {
      toScreen(panelLeft + slant, panelTop),
      toScreen(panelLeft + panelWidth, panelTop),
      toScreen(panelLeft + panelWidth - contentHeight * kSkewSlope, stripTop),
      toScreen(panelLeft + stripSlant, stripTop),
  };
  ImVec2 stripPoints[4] = {
      toScreen(panelLeft + stripSlant, stripTop),
      toScreen(panelLeft + panelWidth - contentHeight * kSkewSlope, stripTop),
      toScreen(panelLeft + panelWidth - slant, panelBottom),
      toScreen(panelLeft, panelBottom),
  };
  ImVec2 accentPoints[4] = {
      toScreen(panelLeft + slant, panelTop),
      toScreen(panelLeft + slant + accentWidth, panelTop),
      toScreen(panelLeft + stripSlant + accentWidth, stripTop),
      toScreen(panelLeft + stripSlant, stripTop),
  };
  const auto alpha = [&](float value) {
    return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F * eased));
  };
  drawList->AddConvexPolyFilled(contentPoints, 4, IM_COL32(32, 36, 41, alpha(240.0F / 255.0F)));
  drawList->AddConvexPolyFilled(stripPoints, 4, IM_COL32(0, 0, 0, alpha(217.0F / 255.0F)));
  drawList->AddConvexPolyFilled(accentPoints, 4, IM_COL32(255, 255, 255, alpha(1.0F)));

  const float contentLeft = panelLeft + stripSlant + padH;
  const float contentWidth = panelWidth - totalHeight * kSkewSlope - padH * 2.0F;
  const auto rowShift = [&](float rowTop, float rowHeight) {
    return (stripTop - (rowTop + rowHeight * 0.5F)) * kSkewSlope;
  };
  const auto drawRow = [&](float rowTop, float rowHeight, float shift, const std::string& label,
                           float sizeDp, ImU32 color) {
    const ImVec2 origin = fit(contentLeft + shift, rowTop);
    ui::TextStyle style;
    style.sizeDp = sizeDp;
    style.bold = false;
    style.color = color;
    style.ellipsize = true;
    style.valign = ui::VAlign::Top;
    ui::drawLabel(drawList, canvas,
        ui::Box{origin.x, origin.y, origin.x + contentWidth, origin.y + rowHeight}, label, style,
        context.nowSec);
  };

  const float titleTop = panelTop + padTop;
  drawRow(titleTop, titleBlock, rowShift(titleTop, titleBlock), "详细信息", 22.0F,
      IM_COL32(255, 255, 255, alpha(1.0F)));
  const float ruleTop = titleTop + titleBlock + 6.0F * design;
  {
    const ImVec2 ruleTopLeft = toScreen(contentLeft + rowShift(ruleTop, 2.0F * design), ruleTop);
    drawList->AddRectFilled(ruleTopLeft,
        ImVec2(ruleTopLeft.x + canvas.units(44.0F * design),
            ruleTopLeft.y + canvas.units(2.0F * design)),
        IM_COL32(255, 255, 255, alpha(153.0F / 255.0F)));
  }
  // The message block scrolls as one unit: the reference shifts it by the strip inset only,
  // while the title and rule follow the slanted edge at their own height.
  const float messageLeft = contentLeft + padBottom * kSkewSlope;
  float cursor = titleTop + titleBlock + ruleBlock + messagePad;
  for (int index = 0; index < kLineCount; ++index) {
    const std::string line = std::string(keys[index]) + values[index];
    const ImVec2 origin = fit(messageLeft, cursor);
    ui::TextStyle style;
    style.sizeDp = 17.0F;
    style.bold = false;
    style.color = IM_COL32(230, 255, 255, alpha(1.0F));
    style.ellipsize = true;
    style.valign = ui::VAlign::Top;
    ui::drawLabel(drawList, canvas,
        ui::Box{origin.x, origin.y, origin.x + contentWidth - padBottom * kSkewSlope,
            origin.y + messageLine},
        line, style, context.nowSec);
    cursor += messageLine + messageSpacing;
  }

  // The strip carries the single confirm action, centred in its parallelogram cell.
  {
    const float cellWidth = panelWidth - slant + stripSlant;
    const ImVec2 cellFitted = fit(panelLeft + cellWidth * 0.5F, stripTop + stripHeight * 0.5F);
    ui::TextStyle style;
    style.sizeDp = 18.0F;
    style.bold = false;
    style.color = IM_COL32(255, 255, 255, alpha(1.0F));
    style.fitWidth = true;
    style.align = ui::HAlign::Center;
    style.valign = ui::VAlign::Middle;
    ui::drawLabel(drawList, canvas,
        ui::Box{cellFitted.x - cellWidth * 0.5F, cellFitted.y - stripHeight * 0.5F,
            cellFitted.x + cellWidth * 0.5F, cellFitted.y + stripHeight * 0.5F},
        "确定", style, context.nowSec);
  }

  // One modal hit layer: taps outside the panel cancel the dialog, taps on the panel itself are
  // swallowed, and a tap in the confirm cell closes it.
  bool requestedClose = false;
  if (!closing) {
    ImGui::SetCursorScreenPos(ImVec2(0.0F, 0.0F));
    ImGui::InvisibleButton("##detail_dialog_backdrop", viewport);
    const bool released =
        ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (released) {
      const ImVec2 mouse = ImGui::GetIO().MousePos;
      const ui::PxRect panelRect = ui::toPixels(canvas,
          ui::Box{panelLeft, panelTop, panelLeft + panelWidth, panelBottom});
      const float cellWidth = panelWidth - slant + stripSlant;
      const ui::PxRect cellRect = ui::toPixels(canvas,
          ui::Box{panelLeft, stripTop, panelLeft + cellWidth, stripTop + stripHeight});
      const bool insidePanel = mouse.x >= panelRect.min.x && mouse.x <= panelRect.max.x
          && mouse.y >= panelRect.min.y && mouse.y <= panelRect.max.y;
      const bool insideCell = mouse.x >= cellRect.min.x && mouse.x <= cellRect.max.x
          && mouse.y >= cellRect.min.y && mouse.y <= cellRect.max.y;
      if (insideCell || !insidePanel) requestedClose = true;
    }
  }
  if (requestedClose) closeStartSec = context.nowSec;
  return true;
}

// ---------------------------------------------------------------------------
// Per-chart settings dialog
// ---------------------------------------------------------------------------

const char* dialectLabel(const std::string& dialect) {
  if (dialect == "legacy") return "RPE 1.7";
  if (dialect == "next") return "Next";
  return "自动";
}

std::string nextDialect(const std::string& dialect) {
  if (dialect.empty()) return "legacy";
  if (dialect == "legacy") return "next";
  return {};
}

// One chart identity: the probe result is only shown for the chart it was actually read from.
struct ChartTarget {
  std::filesystem::path path;
  std::filesystem::path packRoot;
  std::uint64_t size{};
  std::int64_t mtime{};
  std::string companionKey;
  bool matches(const ChartTarget& other) const {
    return path == other.path && packRoot == other.packRoot && size == other.size
        && mtime == other.mtime && companionKey == other.companionKey;
  }
};

// Draft state of the per-chart dialog plus a one-entry classification cache. The format probe
// reads the whole chart once on a worker. `requested` is the chart the dialog currently shows;
// `pending` is the chart an in-flight probe was started for; `inspected` is the chart the published
// result belongs to. A result is published only when it matches the requested chart, so switching
// charts mid-probe never shows one chart's format on another.
struct LocalSettingsState {
  bool open{};
  bool justOpened{};
  ImGuiID popupId{};
  bool restoreDefaults{};
  std::string chartId;

  int offsetMs{};
  bool offsetValid{true};
  std::string dialect;
  bool attachUiFix{true};
  bool attachEdited{};
  char offsetText[32]{};

  ChartTarget requested;
  ChartTarget pending;
  ChartTarget inspected;
  bool inspectedFailed{};
  game::RpeFormatInfo formatInfo;
  enum class Classify { Idle, Loading, Done, Failed };
  Classify classify{Classify::Idle};
  std::future<game::RpeFormatInfo> classifyFuture;
};

LocalSettingsState& localSettings() {
  static LocalSettingsState state;
  return state;
}

void syncOffsetText(LocalSettingsState& state) {
  std::snprintf(state.offsetText, sizeof(state.offsetText), "%d", state.offsetMs);
  state.offsetValid = true;
}

// Starts a probe for `target`. Only called when no future is in flight, so assigning the future
// never blocks on a previous result.
void beginProbe(LocalSettingsState& state, const ChartTarget& target) {
  state.pending = target;
  state.classify = LocalSettingsState::Classify::Loading;
  state.classifyFuture = std::async(std::launch::async,
      [target] { return chart::RpeChartParser::inspectFile(target.path, target.packRoot); });
}

// Ensures a probe is running (or a result cached) for the requested chart. An in-flight probe for
// another chart is left to finish and be discarded by the poll, which then schedules this one.
void ensureProbe(LocalSettingsState& state) {
  if (state.classifyFuture.valid()) return;
  // A published result for the requested chart is reused as-is; only a missing one is probed.
  if (state.inspected.matches(state.requested)) {
    return;
  }
  beginProbe(state, state.requested);
}

// Collects a finished background probe without blocking; called every frame so the future is
// always consumed and never blocks on destruction. A result is published only for the requested
// chart; a stale result (the dialog moved on) is discarded and the requested chart scheduled.
void pollClassification(LocalSettingsState& state) {
  if (!state.classifyFuture.valid()) return;
  if (state.classifyFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
  game::RpeFormatInfo result;
  bool failed = false;
  try {
    result = state.classifyFuture.get();
  } catch (...) {
    failed = true;
  }
  const ChartTarget probed = state.pending;
  if (probed.matches(state.requested)) {
    state.formatInfo = failed ? game::RpeFormatInfo{} : result;
    state.inspected = probed;
    state.inspectedFailed = failed;
    state.classify = failed ? LocalSettingsState::Classify::Failed
                            : LocalSettingsState::Classify::Done;
  } else {
    // Stale probe for a chart the dialog no longer shows; drop it and schedule the current one.
    ensureProbe(state);
  }
}

void openLocalSettings(LocalSettingsState& state, const ChartRecord& record) {
  pollClassification(state);
  state.chartId = record.id;
  state.offsetMs = record.info.chartOffsetMs;
  state.offsetValid = true;
  state.dialect = record.info.rpeDialect;
  // An unset flag keeps the chart's effective default (on); only a declared value overrides it.
  state.attachUiFix = record.info.hasUseAttachUiFix ? record.info.useAttachUiFix : true;
  state.attachEdited = false;
  state.restoreDefaults = false;
  if (state.inspectedFailed && !state.classifyFuture.valid()) state.inspected = {};
  syncOffsetText(state);

  std::error_code error;
  const auto size = std::filesystem::file_size(record.chartFile, error);
  const auto modified = std::filesystem::last_write_time(record.chartFile, error);
  state.requested.path = record.chartFile;
  state.requested.packRoot = record.rootDir;
  state.requested.companionKey = chart::rpeCompanionKey(record.chartFile, record.rootDir);
  state.requested.size = error ? 0 : static_cast<std::uint64_t>(size);
  state.requested.mtime = error ? 0
      : static_cast<std::int64_t>(modified.time_since_epoch().count());
  // A published result for this exact chart shows immediately; otherwise the format controls stay
  // hidden until a probe for it lands.
  if (state.inspected.matches(state.requested)) {
    state.classify = state.inspectedFailed ? LocalSettingsState::Classify::Failed
                                           : LocalSettingsState::Classify::Done;
  } else {
    state.classify = LocalSettingsState::Classify::Loading;
  }
  ensureProbe(state);
  state.open = true;
  state.justOpened = true;
}

// Draws the per-chart settings popup. Returns while it stays open; the caller keeps its own open
// flag in sync with the actions taken here.
void drawLocalSettingsDialog(AppContext& context, const ChartRecord& record) {
  LocalSettingsState& state = localSettings();
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 center(viewport->WorkPos.x + viewport->WorkSize.x * 0.5F,
      viewport->WorkPos.y + viewport->WorkSize.y * 0.5F);
  const float scale = std::clamp(ui::canvas().scale * 0.62F, 0.7F, 1.6F);
  // The panel never exceeds the viewport, so the rows below can size themselves to fit.
  const float popupWidth = std::min(440.0F * scale, viewport->WorkSize.x * 0.92F);
  ImGui::SetNextWindowSizeConstraints(ImVec2(0.0F, 0.0F),
      ImVec2(viewport->WorkSize.x * 0.92F, viewport->WorkSize.y * 0.92F));

  ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
  ImGui::SetNextWindowSize(ImVec2(popupWidth, 0.0F), ImGuiCond_Appearing);
  if (!ImGui::BeginPopupModal("##detail_local_settings", nullptr,
          ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
    return;
  }
  ImGui::SetWindowFontScale(scale);
  ImGui::TextUnformatted("谱面设置");
  ImGui::TextDisabled("%s", record.songName.c_str());
  ImGui::Separator();

  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float avail = ImGui::GetContentRegionAvail().x;

  // Delay. Positive values push the chart later relative to the music. The input takes its own
  // line and the steps sit in two rows of three, so every control keeps a touch-friendly width on
  // a narrow screen instead of overflowing one long row.
  ImGui::TextUnformatted("延迟 (ms)");
  ImGui::TextDisabled("正值 = 谱面延后");
  ImGui::SetNextItemWidth(std::min(avail, 220.0F));
  if (ImGui::InputText("##local_offset", state.offsetText, sizeof(state.offsetText),
          ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue)) {
    int parsed = 0;
    if (parseChartOffsetMs(state.offsetText, parsed)) {
      state.offsetMs = parsed;
      state.offsetValid = true;
    } else {
      state.offsetValid = false;
    }
  }
  if (ImGui::IsItemDeactivatedAfterEdit()) {
    int parsed = 0;
    if (parseChartOffsetMs(state.offsetText, parsed)) {
      state.offsetMs = parsed;
      syncOffsetText(state);
    } else {
      state.offsetValid = false;
    }
  }
  if (!state.offsetValid) {
    ImGui::TextColored(ImVec4(1.0F, 0.45F, 0.45F, 1.0F), "请输入整数毫秒（可带正负号）");
  }
  const float stepWidth = std::max(40.0F, (avail - spacing * 2.0F) / 3.0F);
  const auto step = [&](int delta, const char* label) {
    if (ImGui::Button(label, ImVec2(stepWidth, 0.0F))) {
      const long long next = static_cast<long long>(state.offsetMs) + delta;
      state.offsetMs = static_cast<int>(
          std::clamp<long long>(next, -kChartOffsetLimitMs, kChartOffsetLimitMs));
      syncOffsetText(state);
    }
  };
  step(-50, "-50"); ImGui::SameLine();
  step(-5, "-5"); ImGui::SameLine();
  step(-1, "-1");
  step(1, "+1"); ImGui::SameLine();
  step(5, "+5"); ImGui::SameLine();
  step(50, "+50");

  const bool done = state.classify == LocalSettingsState::Classify::Done;
  const bool showDialect = done && state.formatInfo.isRpe && state.formatInfo.ambiguous;
  const bool showAttachUi = done && state.formatInfo.isRpe && state.formatInfo.hasAttachUi;

  if (state.classify == LocalSettingsState::Classify::Loading) {
    ImGui::TextDisabled("正在检测谱面格式…");
  } else if (state.classify == LocalSettingsState::Classify::Failed) {
    ImGui::TextDisabled("无法检测谱面格式");
  }

  if (showDialect) {
    ImGui::Separator();
    ImGui::TextUnformatted("RPE 特性");
    ImGui::TextDisabled("来源不明的 RPE 谱面，选择按哪种特性解析");
    if (ImGui::Button(dialectLabel(state.dialect), ImVec2(std::min(avail, 180.0F), 0.0F))) {
      state.dialect = nextDialect(state.dialect);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("点击切换");
  }

  if (showAttachUi) {
    ImGui::Separator();
    if (ImGui::Checkbox("UI 绑定修正", &state.attachUiFix)) {
      state.attachEdited = true;
    }
    ImGui::TextDisabled("修正绑定到暂停/连击/分数等 UI 的判定线");
  }

  ImGui::Separator();
  bool close = false;
  const float actionWidth = std::max(60.0F, (avail - spacing * 2.0F) / 3.0F);
  // Defaults (delay 0, dialect auto, attach on) stay in the draft until saved.
  if (ImGui::Button("恢复默认", ImVec2(actionWidth, 0.0F))) {
    state.offsetMs = 0;
    state.dialect.clear();
    state.attachUiFix = true;
    state.attachEdited = true;
    state.restoreDefaults = true;
    syncOffsetText(state);
  }
  ImGui::SameLine();
  if (ImGui::Button("取消", ImVec2(actionWidth, 0.0F))) {
    close = true;
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!state.offsetValid);
  if (ImGui::Button("保存", ImVec2(actionWidth, 0.0F))) {
    // Only write the attach flag when the user actually changed the checkbox; a delay-only save
    // leaves a stored (or unset) flag untouched.
    std::optional<bool> attach;
    if ((showAttachUi && state.attachEdited) || state.restoreDefaults) attach = state.attachUiFix;
    if (context.library.updateLocalSettings(record.id, state.offsetMs, state.dialect, attach)) {
      notify(context, "已保存谱面设置");
      close = true;
    } else {
      notify(context, "保存失败");
    }
  }
  ImGui::EndDisabled();

  // Global settings stay reachable through their own clearly labelled entry.
  ImGui::Separator();
  if (ImGui::Button("打开全局设置", ImVec2(-1.0F, 0.0F))) {
    close = true;
    context.settingsTab = 0;
    context.settingsReturn = Screen::Detail;
    navigateTo(context, Screen::Settings);
  }

  if (close) {
    state.open = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

} // namespace

bool closeDetailSettings() {
  auto& state = localSettings();
  const bool open = state.open;
  state.open = false;
  state.justOpened = false;
  if (auto* imgui = ImGui::GetCurrentContext()) {
    for (int i = 0; i < imgui->OpenPopupStack.Size; ++i) {
      if (imgui->OpenPopupStack[i].PopupId != state.popupId) continue;
      ImGui::ClosePopupToLevel(i, false);
      break;
    }
  }
  return open;
}

void drawDetailScreen(AppContext& context) {
  const ui::Canvas canvas = detailCanvas();
  const ImVec2 viewport = canvas.viewport;
  ui::beginFullscreenWindow("##detail");
  ImDrawList* drawList = ImGui::GetWindowDrawList();

  const auto record = context.library.find(context.activeChartId);
  LocalSettingsState& local = localSettings();
  if (local.open && (!record || local.chartId != record->id)) {
    closeDetailSettings();
  }
  if (!record) {
    ui::drawBackdrop(drawList, viewport, context.nowSec);
    drawList->AddRectFilled(ImVec2(0.0F, 0.0F), viewport, ui::argb(0x46000000U));
    ui::TextStyle message;
    message.sizeDp = 22.0F;
    message.bold = true;
    message.align = ui::HAlign::Center;
    message.valign = ui::VAlign::Middle;
    message.color = ui::argb(ui::kTextSecondary);
    ui::drawLabel(drawList, canvas, ui::Box{0.0F, 0.0F, viewport.x / canvas.scale,
                                      viewport.y / canvas.scale},
        "谱面不存在或已删除", message, context.nowSec);
    const ui::PanelStyle backStyle = backPlateStyle();
    const ui::Box backBox = hostBox(0.0F, 8.0F, 78.0F, 48.0F);
    const ui::Interaction back = ui::panelInteraction("##detail_back", canvas, backBox, backStyle);
    drawBackPlate(context, drawList, canvas, backBox, backStyle);
    ui::endFullscreenWindow();
    if (back.pressed) navigateTo(context, Screen::Library);
    return;
  }

  static bool dialogOpen = false;
  static double dialogStartSec = -1.0;
  static double dialogCloseSec = -1.0;
  const bool dialogWasOpen = dialogOpen;

  pollClassification(local);
  const bool localWasOpen = local.open;

  // The page never owns a background: the GPU backdrop already draws the chart illustration
  // behind the grid (Application.cpp feeds it the active record). The reference adds the same
  // root shade as every other screen, then one more dimmed copy of the artwork plus a flat
  // scrim on top of it.
  const float contentWidth = viewport.x / canvas.scale;
  const float contentHeight = viewport.y / canvas.scale;
  drawList->AddRectFilled(ImVec2(0.0F, 0.0F), viewport, ui::argb(0x46000000U));
  // The large copy decodes on the worker; until it lands, the card-sized copy the list
  // already uploaded keeps the page from opening on an empty frame.
  std::uint64_t cover = coverTexture(context, *record, 2048);
  if (cover == 0) cover = coverTexture(context, *record, 1024);
  if (cover != 0) {
    const int coverWidth = static_cast<int>(context.textures.width(cover));
    const int coverHeight = static_cast<int>(context.textures.height(cover));
    ui::drawImage(drawList, ui::PxRect{ImVec2(0.0F, 0.0F), viewport}, cover, coverWidth,
        coverHeight, ui::ImageFit::CenterCrop,
        IM_COL32(255, 255, 255, static_cast<int>(std::lround(255.0F * kCoverAlpha))));
  }
  drawList->AddRectFilled(ImVec2(0.0F, 0.0F), viewport, ui::argb(ui::kDetailCoverShade));

  // Corner controls are real-pixel plates on the unscaled host of the reference.
  const ui::PanelStyle backStyle = backPlateStyle();
  const ui::PanelStyle topStyle = topPlateStyle();
  const ui::PanelStyle sideStyle = sidePlateStyle();
  const ui::Box backBox = hostBox(0.0F, 8.0F, 78.0F, 48.0F);
  const ui::Box infoBox = ui::Box{contentWidth - 78.0F * kHostUnit, 18.0F * kHostUnit,
      contentWidth, 66.0F * kHostUnit};
  const ui::Box settingsBox = ui::Box{contentWidth - 78.0F * kHostUnit, 88.0F * kHostUnit,
      contentWidth, 136.0F * kHostUnit};
  const ui::Box startBox = ui::Box{contentWidth - 78.0F * kHostUnit,
      contentHeight - 66.0F * kHostUnit - 48.0F * kHostUnit, contentWidth,
      contentHeight - 66.0F * kHostUnit};
  // The recording button sits directly above the start plate at the same width, so the two read as
  // a pair of actions on the chart rather than as unrelated controls.
  const ui::Box renderBox = ui::Box{contentWidth - 78.0F * kHostUnit,
      startBox.y0 - 8.0F * kHostUnit - 40.0F * kHostUnit, contentWidth,
      startBox.y0 - 8.0F * kHostUnit};

  bool backPressed = false;
  bool infoPressed = false;
  bool settingsPressed = false;
  bool startPressed = false;
  bool renderPressed = false;
  if (!dialogWasOpen && !localWasOpen) {
    backPressed = ui::panelInteraction("##detail_back", canvas, backBox, backStyle).pressed;
    infoPressed = ui::panelInteraction("##detail_info", canvas, infoBox, topStyle).pressed;
    settingsPressed =
        ui::panelInteraction("##detail_settings", canvas, settingsBox, topStyle).pressed;
    renderPressed = ui::panelInteraction("##detail_render", canvas, renderBox, sideStyle).pressed;
    // The start plate begins a normal run on a tap and a practice run on a long press.
    ImGui::SetCursorScreenPos(canvas.point(startBox.x0, startBox.y0));
    ImGui::InvisibleButton("##detail_start", ImVec2(canvas.units(startBox.x1 - startBox.x0),
                                            canvas.units(startBox.y1 - startBox.y0)));
    static double pressStartSec = -1.0;
    static bool practiceTriggered = false;
    if (ImGui::IsItemActivated()) {
      pressStartSec = context.nowSec;
      practiceTriggered = false;
    }
    if (ImGui::IsItemActive() && !practiceTriggered && pressStartSec >= 0.0
        && context.nowSec - pressStartSec > 0.45) {
      practiceTriggered = true;
      startChartWithLoading(context, true);
    }
    if (ImGui::IsItemDeactivated()) {
      const bool wasTap = pressStartSec >= 0.0 && !practiceTriggered;
      pressStartSec = -1.0;
      practiceTriggered = false;
      if (wasTap) startPressed = true;
    }
  }

  // ---- content of the scaled canvas ----
  // Title plate, flush to the left edge.
  {
    ui::PanelStyle style = ui::glassPanel(ui::argb(ui::kDetailTitlePanel), ui::argb(0x00FFFFFFU));
    style.straightLeft = true;
    style.strokeWidthDp = 0.0F;
    const ui::Box box{0.0F, kTitleTop, kTitleWidth, kTitleTop + kTitleHeight};
    ui::drawPanelShape(drawList, canvas, box, style);
    ui::TextStyle text = canvasTextStyle(kNameSize, true, ui::argb(ui::kTextPrimary));
    text.ellipsize = true;
    text.paddingLeftDp = 2.0F * kCanvasTextScale;
    text.paddingRightDp = 28.0F * kCanvasTextScale;
    ui::drawLabel(drawList, canvas, box, record->songName, text, context.nowSec);
  }

  // Charter and composer block, flush to the left edge.
  {
    ui::PanelStyle style = ui::glassPanel(ui::argb(ui::kDetailInfoPanel), ui::argb(0x00FFFFFFU));
    style.straightLeft = true;
    style.strokeWidthDp = 0.0F;
    const ui::Box box{0.0F, kInfoTop, kInfoWidth, kInfoTop + kInfoHeight};
    ui::drawPanelShape(drawList, canvas, box, style);
    const float left = 2.0F;
    const float right = kInfoWidth - 28.0F;
    const char* const keys[] = {"charter", "composer"};
    const std::string values[] = {record->info.charter, record->info.composer};
    for (int index = 0; index < 2; ++index) {
      const float rowTop = kInfoTop + 9.0F + static_cast<float>(index) * 49.0F;
      ui::TextStyle key = canvasFitTextStyle(kInfoKeySize, false, ui::argb(0xB8FFFFFFU));
      ui::drawLabel(drawList, canvas, ui::Box{left, rowTop, right, rowTop + 22.0F}, keys[index],
          key, context.nowSec);
      ui::TextStyle value = canvasTextStyle(kInfoValueSize, false, ui::argb(ui::kTextPrimary));
      value.ellipsize = true;
      ui::drawLabel(drawList, canvas, ui::Box{left, rowTop + 22.0F, right, rowTop + 48.0F},
          orUnknown(values[index]), value, context.nowSec);
    }
  }

  // Difficulty chip: a dark backing plate behind a bright plate carrying the label.
  {
    ui::PanelStyle back = ui::glassPanel(ui::argb(ui::kDetailTitlePanel), ui::argb(0x00FFFFFFU));
    back.strokeWidthDp = 0.0F;
    ui::drawPanelShape(drawList, canvas,
        ui::Box{kChipBackLeft, kChipBackTop, kChipBackLeft + kChipBackWidth,
            kChipBackTop + kChipBackHeight},
        back);
    ui::PanelStyle plate = ui::glassPanel(0xFFFFFFFFU, ui::argb(0x00FFFFFFU));
    plate.strokeWidthDp = 0.0F;
    const ui::Box box{kChipLeft, kChipTop, kChipLeft + kChipWidth, kChipTop + kChipHeight};
    ui::drawPanelShape(drawList, canvas, box, plate);
    ui::TextStyle text = canvasFitTextStyle(kChipTextSize, true, IM_COL32(5, 7, 10, 255));
    text.align = ui::HAlign::Center;
    text.paddingLeftDp = 16.0F * kCanvasTextScale;
    text.paddingRightDp = 16.0F * kCanvasTextScale;
    ui::drawLabel(drawList, canvas, box, plainSpaces(record->difficulty), text, context.nowSec);
  }

  // Best score plate along the bottom-left.
  {
    const float panelTop = kCanvasHeight - kScoreBottom - kScoreHeight;
    ui::PanelStyle style = ui::glassPanel(ui::argb(ui::kDetailInfoPanel), ui::argb(0x00FFFFFFU));
    style.straightLeft = true;
    style.strokeWidthDp = 0.0F;
    const ui::Box box{0.0F, panelTop, kScoreWidth, panelTop + kScoreHeight};
    ui::drawPanelShape(drawList, canvas, box, style);

    const ImVec2 gradeCenter =
        canvas.point(16.0F + kGradeSize * 0.5F, panelTop + kScoreHeight * 0.5F);
    drawGradeImage(context, drawList, gradeCenter, canvas.units(kGradeSize),
        record->bestGradeIndex(), record->bestScore > 0 ? 1.0F : 0.68F);

    const std::string scoreText =
        record->bestScore > 0 ? formatScore(record->bestScore) : "0000000";
    ui::TextStyle score = canvasFitTextStyle(kScoreTextSize, true, ui::argb(ui::kTextPrimary));
    ui::drawLabel(drawList, canvas,
        ui::Box{70.0F, panelTop, 70.0F + 176.0F, panelTop + kScoreHeight}, scoreText, score,
        context.nowSec);

    const std::string accuracy = record->bestAcc >= 0
        ? formatAccuracy(static_cast<double>(record->bestAcc) / 10000.0)
        : "--.--%";
    ui::TextStyle acc = canvasFitTextStyle(kAccuracyTextSize, false, ui::argb(0xEFFFFFFFU));
    acc.valign = ui::VAlign::Bottom;
    ui::drawLabel(drawList, canvas,
        ui::Box{254.0F, panelTop + kScoreHeight - 12.0F - 30.0F, 254.0F + 96.0F,
            panelTop + kScoreHeight - 12.0F},
        accuracy, acc, context.nowSec);
  }

  // ---- plates drawn after the content so they read against it ----
  drawBackPlate(context, drawList, canvas, backBox, backStyle);
  drawIconOnPlate(context, drawList, canvas, infoBox, topStyle, "res/detail.png");
  drawIconOnPlate(context, drawList, canvas, settingsBox, topStyle, "res/settings.png");
  drawTopWiderAccent(drawList, canvas, infoBox, topStyle);
  drawTopWiderAccent(drawList, canvas, settingsBox, topStyle);
  drawIconOnPlate(context, drawList, canvas, renderBox, sideStyle, "res/render.png", true);
  drawIconOnPlate(context, drawList, canvas, startBox, sideStyle, "res/start.png", true);

  // ---- information dialog ----
  if (dialogOpen) {
    dialogOpen =
        drawInfoDialog(context, drawList, canvas, *record, dialogStartSec, dialogCloseSec, viewport);
    if (!dialogOpen) {
      dialogStartSec = -1.0;
      dialogCloseSec = -1.0;
    }
  }

  // ---- per-chart settings dialog ----
  if (local.open) {
    if (local.justOpened) {
      local.popupId = ImGui::GetID("##detail_local_settings");
      ImGui::OpenPopup(local.popupId);
      local.justOpened = false;
    }
    drawLocalSettingsDialog(context, *record);
  }

  ui::endFullscreenWindow();

  if (infoPressed) {
    dialogOpen = true;
    dialogStartSec = context.nowSec;
    dialogCloseSec = -1.0;
  }
  if (backPressed) navigateTo(context, Screen::Library);
  if (settingsPressed) {
    openLocalSettings(local, *record);
  }
  if (startPressed) startChartWithLoading(context, false);
  if (renderPressed) {
    // The recording page renders the chart this page describes, so it has to be the loaded one.
    context.renderReturn = Screen::Detail;
    openChartDetail(context, record->id);
    std::string error;
    if (!prepareRenderChart(context, error)) {
      notify(context, error.empty() ? "无法准备渲染" : error);
      return;
    }
    navigateTo(context, Screen::Render);
  }
}

} // namespace rechigros::app
