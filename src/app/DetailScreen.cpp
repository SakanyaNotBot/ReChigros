#include "rechigros/app/AppContext.hpp"
#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/chart/RpePackage.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <vector>

namespace rechigros::app {
namespace {

constexpr float kSkewSlope = 0.2679492F; // tan(15 degrees)
constexpr float kCanvasHeight = 415.0F;

// The page is authored on a 731 x 415 design canvas. One design unit equals one
// density value of the layout, so the panel numbers below are used as written in the
// design. The scaled canvas is anchored to the top-left corner of the window (the
// layout keeps a strip of unused viewport on the right rather than letterboxing both sides),
// and the few unscaled corner controls hug the real window edges on top of it.
constexpr float kTitleTop = 82.0F;
constexpr float kTitleHeight = 56.0F;
constexpr float kChipBackLeft = 312.0F;
constexpr float kTitleWidth = kChipBackLeft + kTitleHeight * kSkewSlope;
constexpr float kContentInset = 18.0F;
constexpr float kInfoTop = 138.0F;
constexpr float kInfoWidth = 318.0F;
constexpr float kInfoHeight = 120.0F;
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
// Glyph sizes. These labels sit inside the scaled canvas of the page, so their pixel
// size is the layout value multiplied by the canvas scale. ui::TextStyle sizes are density units
// and the canvas already carries the display scale, hence the conversion through kDensityRatio.
constexpr float kCanvasTextScale = 1.0F / ui::kDensityRatio;

// Design sizes of the labels.
constexpr float kNameSize = 19.4F;
constexpr float kInfoKeySize = 7.6F;
constexpr float kInfoValueSize = 9.0F;
constexpr float kChipTextSize = 20.0F;
constexpr float kChipLineHeight = 31.0F;
constexpr float kScoreTextSize = 36.0F;
constexpr float kAccuracyTextSize = 20.0F;

ui::Canvas detailCanvas() {
  ui::Canvas canvas = ui::canvas();
  canvas.origin = ui::Point(0.0F, 0.0F);
  return canvas;
}

// Corner controls are laid out in real pixels (they live on the unscaled host
// view), so their density values are converted into canvas design units instead of being scaled
// with the canvas.
ui::Box hostBox(const ui::Canvas& canvas, float leftDp, float topDp, float widthDp, float heightDp) {
  const float unit = canvas.dp(1.0F) / canvas.scale;
  return ui::Box{leftDp * unit, topDp * unit, (leftDp + widthDp) * unit,
      (topDp + heightDp) * unit};
}

ui::Box shifted(const ui::Box& box, float dx, float dy = 0.0F) {
  return ui::Box{box.x0 + dx, box.y0 + dy, box.x1 + dx, box.y1 + dy};
}

ui::TextStyle canvasTextStyle(float designSize, bool bold, ui::Color color) {
  ui::TextStyle style;
  style.sizeDp = designSize * kCanvasTextScale;
  style.bold = bold;
  style.color = color;
  style.fitWidth = false;
  return style;
}

ui::TextStyle canvasFitTextStyle(float designSize, bool bold, ui::Color color) {
  ui::TextStyle style = canvasTextStyle(designSize, bold, color);
  style.fitWidth = true;
  return style;
}

std::string orUnknown(const std::string& value) {
  return value.empty() ? "Unkown" : value;
}

// The library normalises the difficulty label with an en space between the prefix and "Lv.";
// this page renders that separator as a plain space.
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

std::vector<std::string> wrapText(const std::string& text, std::size_t maxCharacters) {
  std::vector<std::string> lines;
  std::string line;
  std::size_t count = 0;
  for (std::size_t index = 0; index < text.size();) {
    if (text[index] == '\n') {
      lines.push_back(line);
      line.clear();
      count = 0;
      ++index;
      continue;
    }
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    const std::size_t length = (lead & 0x80U) == 0 ? 1 : ((lead & 0xE0U) == 0xC0U ? 2
        : ((lead & 0xF0U) == 0xE0U ? 3 : ((lead & 0xF8U) == 0xF0U ? 4 : 1)));
    const std::size_t actual = std::min(length, text.size() - index);
    if (count >= maxCharacters && !line.empty()) {
      lines.push_back(line);
      line.clear();
      count = 0;
    }
    line.append(text, index, actual);
    index += actual;
    ++count;
  }
  if (!line.empty() || lines.empty()) lines.push_back(line);
  return lines;
}

void drawChipDifficulty(ui::Paint* drawList, const ui::Canvas& canvas, const ui::Box& box,
    const std::string& difficulty, double nowSec) {
  const std::string label = plainSpaces(difficulty);
  if (label.empty()) return;
  auto style = canvasFitTextStyle(kChipTextSize, true, ui::color(5, 7, 10, 255));
  style.align = ui::HAlign::Center;
  const std::string_view labelView(label);
  std::array lines{labelView, std::string_view{}};
  int count = 1;
  // Each line stays inside both slanted edges of the chip over the full height of its row.
  constexpr float inset = 3.0F;
  const float width = box.width() - (box.height() + kChipLineHeight) * kSkewSlope - 2.0F * inset;
  const float originalWidth = ui::labelWidth(canvas, label, style.sizeDp, style.bold);
  // Keep ordinary single-line levels together when they only need a small adjustment.
  if (originalWidth > width * 1.15F) {
    auto split = label.find(" Lv.");
    std::size_t skip = 1;
    if (split == std::string::npos) {
      split = label.size() / 2;
      const auto space = label.find(' ', label.size() / 3);
      if (space != std::string::npos && space < label.size() - label.size() / 3) {
        split = space;
      } else {
        skip = 0;
        while (split > 0 && (static_cast<unsigned char>(label[split]) & 0xC0U) == 0x80U) --split;
      }
    }
    if (split > 0 && split + skip < label.size()) {
      lines = {labelView.substr(0, split), labelView.substr(split + skip)};
      count = 2;
    }
  }
  const auto widestLine = [&](float size) {
    const float first = ui::labelWidth(canvas, lines[0], size, style.bold);
    return count == 1 ? first : std::max(first, ui::labelWidth(canvas, lines[1], size, style.bold));
  };
  const auto fits = [&](float size) {
    return widestLine(size) <= width && ui::labelLineHeight(canvas, size) <= kChipLineHeight;
  };
  if (!fits(style.sizeDp)) {
    float low = 0.0F;
    float high = style.sizeDp;
    for (int step = 0; step < 10; ++step) {
      const float middle = (low + high) * 0.5F;
      if (fits(middle)) low = middle;
      else high = middle;
    }
    style.sizeDp = low;
  }
  const float top = box.centerY() - static_cast<float>(count) * kChipLineHeight * 0.5F;
  for (int index = 0; index < count; ++index) {
    const float y0 = top + static_cast<float>(index) * kChipLineHeight;
    const float y1 = y0 + kChipLineHeight;
    ui::drawLabel(drawList, canvas,
        {box.x0 + (box.y1 - y0) * kSkewSlope + inset, y0,
            box.x1 - (y1 - box.y0) * kSkewSlope - inset, y1},
        lines[index], style, nowSec);
  }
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
void drawIconOnPlate(AppContext& context, ui::Paint* drawList, const ui::Canvas& canvas,
    const ui::Box& box, const ui::PanelStyle& style, const std::string& asset,
    bool keepAccent = false, float paddingXDp = 16.0F, float paddingYDp = 10.0F) {
  int textureWidth = 0;
  int textureHeight = 0;
  const std::uint64_t texture =
      assetTextureSized(context, asset, 128, textureWidth, textureHeight);
  ui::PanelStyle plate = style;
  if (!keepAccent) plate.accentEdge = 0;
  ui::drawIconPlate(drawList, canvas, box, plate, texture, textureWidth, textureHeight,
      paddingXDp, paddingYDp, 3.0F);
}

// Accent strip along the slanted leading edge of a top-wider plate. The shared panel helper draws
// the strip of that variant shifted by the skew, so the plate's own variant is drawn here.
void drawTopWiderAccent(ui::Paint* drawList, const ui::Canvas& canvas, const ui::Box& box,
    const ui::PanelStyle& style) {
  if (drawList == nullptr || style.accentEdge == 0 || style.accentWidthDp <= 0.0F) return;
  const ui::PxRect rect = ui::toPixels(canvas, box);
  const float width = rect.max.x - rect.min.x;
  const float height = rect.max.y - rect.min.y;
  if (width <= 0.0F || height <= 0.0F) return;
  const float skew = std::min(std::tan(style.skewDegrees * 3.14159265F / 180.0F) * height,
      width * 0.42F);
  const float accentWidth = std::max(1.0F, canvas.dp(style.accentWidthDp));
  ui::Point points[4] = {
      ui::Point(rect.min.x, rect.min.y),
      ui::Point(rect.min.x + accentWidth, rect.min.y),
      ui::Point(rect.min.x + skew + accentWidth, rect.max.y),
      ui::Point(rect.min.x + skew, rect.max.y),
  };
  drawList->fillPolygon(points, 4, style.accent);
}

// The back plate centres the glyph's ink on the centroid of the visible parallelogram, which is
// the placement used for the return icon.
void drawBackPlate(AppContext& context, ui::Paint* drawList, const ui::Canvas& canvas,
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
  const ui::PxRect content{ui::Point(rect.min.x + canvas.dp(16.0F) + translateX,
                               rect.min.y + canvas.dp(10.0F) + translateY),
      ui::Point(rect.max.x - canvas.dp(16.0F) + translateX,
          rect.max.y - canvas.dp(10.0F) + translateY)};
  ui::drawImage(drawList, content, texture, textureWidth, textureHeight, ui::ImageFit::FitCenter);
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

constexpr std::string_view kInfoDialogModal = "##detail_info_dialog";

struct DetailInfoDialog {
  std::string chartId;
  std::vector<std::string> intro;
  ui::Dialog::Scroll scroll;
  std::future<std::string> task;
  std::uint64_t request{};
  std::uint64_t runningRequest{};
  double openedAt{-1.0};
  double closingAt{-1.0};
  bool loading{};

  [[nodiscard]] bool open() const { return openedAt >= 0.0; }

  void begin(const ChartRecord& record, double nowSec) {
    chartId = record.id;
    intro.clear();
    scroll = {};
    ++request;
    openedAt = nowSec;
    closingAt = -1.0;
    loading = true;
    ui::openModal(kInfoDialogModal);
  }

  void close() {
    openedAt = closingAt = -1.0;
    intro.clear();
    if (ui::modalOpen(kInfoDialogModal)) ui::closeModal();
  }

  void loadIntroduction(const ChartRecord& record) {
    if (task.valid() && task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      std::string text;
      try {
        text = task.get();
      } catch (...) {
        // The rest of the details are still available if the source cannot be read.
      }
      if (runningRequest == request) {
        if (!text.empty()) {
          intro = wrapText(text, 30);
          intro.front().insert(0, "简介: ");
        }
        loading = false;
      }
    }
    if (loading && closingAt < 0.0 && !task.valid()) {
      runningRequest = request;
      try {
        task = std::async(std::launch::async, [record] { return readChartIntroduction(record); });
      } catch (...) {
        loading = false;
      }
    }
  }
};

DetailInfoDialog& infoDialog() {
  static DetailInfoDialog dialog;
  return dialog;
}

void drawInfoDialog(DetailInfoDialog& state, const ChartRecord& record, double nowSec) {
  const bool closing = state.closingAt >= 0.0;
  const float linear = closing ? 1.0F - static_cast<float>((nowSec - state.closingAt) / 0.14)
                               : static_cast<float>((nowSec - state.openedAt) / 0.20);
  if (closing && linear <= 0.0F) {
    state.close();
    return;
  }
  if (!closing) state.loadIntroduction(record);
  const float eased = ui::interpolate(ui::Interp::EaseOutCubic, linear);
  const std::array lines = {"曲名: " + record.songName,
      "难度: " + record.difficulty, "谱师: " + orUnknown(record.info.charter),
      "曲师: " + orUnknown(record.info.composer), "画师: " + orUnknown(record.info.illustrator),
      "音乐: " + fileNameOrUnknown(record.musicFile), "谱面: " + fileNameOrUnknown(record.chartFile)};
  constexpr float rowHeight = 28.0F;
  constexpr float introRowHeight = 22.0F;
  constexpr auto textColor = 0xE6FFFFFFU;
  const int visibleIntro = state.loading ? 1 : static_cast<int>(std::min(state.intro.size(), std::size_t{4}));
  ui::Dialog dialog("详细信息", rowHeight * static_cast<float>(lines.size())
      + introRowHeight * static_cast<float>(visibleIntro), eased);
  float top = 0.0F;
  for (const auto& line : lines) {
    dialog.label(top, rowHeight, line, 16.0F, ui::argb(textColor));
    top += rowHeight;
  }
  if (state.loading) {
    dialog.label(top, introRowHeight, "正在读取简介…", 16.0F, ui::argb(textColor));
  } else {
    dialog.scrollingLabels(top, introRowHeight, visibleIntro, state.intro, state.scroll, 16.0F,
        ui::argb(textColor));
  }
  const bool confirm = dialog.action("##detail_info_ok", "确定", 0, 1);
  if (!closing && (confirm || dialog.dismissed())) state.closingAt = nowSec;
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
constexpr char kLocalSettingsModal[] = "##detail_local_settings";

struct LocalSettingsState {
  bool open{};
  bool justOpened{};
  double openSec{-1.0};
  bool offsetActive{};
  std::string chartId;

  int offsetMs{};
  bool offsetValid{true};
  std::string dialect;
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
  state.offsetActive = false;
  state.dialect = record.info.rpeDialect;
  // An unset flag keeps the chart's effective default (on); only a declared value overrides it.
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

void drawLocalSettingsDialog(AppContext& context, const ChartRecord& record) {
  LocalSettingsState& state = localSettings();
  const bool opening = state.justOpened || !ui::modalOpen(kLocalSettingsModal);
  if (opening) {
    state.openSec = context.nowSec;
    ui::openModal(kLocalSettingsModal);
    state.justOpened = false;
  }

  const bool done = state.classify == LocalSettingsState::Classify::Done;
  const bool showDialect = done && state.formatInfo.isRpe && state.formatInfo.ambiguous;
  const float globalTop = showDialect ? 274.0F : 228.0F;
  const float eased = ui::progress(state.openSec, 0.20F, ui::Interp::EaseOutCubic, context.nowSec);
  ui::Dialog dialog("谱面设置", globalTop + 38.0F, eased);
  const auto secondary = ui::argb(0xBFFFFFFFU);
  dialog.label(0.0F, 26.0F, record.songName, 16.0F, secondary);
  dialog.label(32.0F, 26.0F, "延迟 (ms)", 18.0F);
  const auto field = dialog.input("##detail_local_offset", 62.0F, 42.0F, state.offsetText,
      sizeof(state.offsetText), true, opening);
  if (field.changed || field.submitted || (state.offsetActive && !field.active)) {
    int parsed = 0;
    state.offsetValid = parseChartOffsetMs(state.offsetText, parsed);
    if (state.offsetValid) {
      state.offsetMs = parsed;
      if (field.submitted || !field.active) syncOffsetText(state);
    }
  }
  state.offsetActive = field.active;
  if (!state.offsetValid) {
    dialog.label(108.0F, 24.0F, "请输入整数毫秒（可带正负号）", 14.0F, ui::argb(ui::kDanger));
  } else {
    dialog.label(108.0F, 24.0F, "正值表示谱面延后", 14.0F, secondary);
  }

  static constexpr int steps[] = {-50, -5, -1, 1, 5, 50};
  static constexpr const char* stepLabels[] = {"-50", "-5", "-1", "+1", "+5", "+50"};
  static constexpr const char* stepIds[] = {"##detail_offset_minus50", "##detail_offset_minus5",
      "##detail_offset_minus1", "##detail_offset_plus1", "##detail_offset_plus5", "##detail_offset_plus50"};
  for (int index = 0; index < 6; ++index) {
    const float top = 138.0F + static_cast<float>(index / 3) * 42.0F;
    if (dialog.button(stepIds[index], stepLabels[index], top, 36.0F, index % 3, 3)) {
      const long long next = static_cast<long long>(state.offsetMs) + steps[index];
      state.offsetMs = static_cast<int>(
          std::clamp<long long>(next, -kChartOffsetLimitMs, kChartOffsetLimitMs));
      ui::cancelPointer();
      syncOffsetText(state);
    }
  }

  if (showDialect) {
    const std::string label = std::string("RPE 特性　") + dialectLabel(state.dialect);
    if (dialog.button("##detail_local_dialect", label, 228.0F, 38.0F)) {
      state.dialect = nextDialect(state.dialect);
    }
  } else if (!done) {
    const bool loading = state.classify == LocalSettingsState::Classify::Loading;
    dialog.label(108.0F, 24.0F, loading ? "正在检测谱面格式…" : "无法检测谱面格式",
        14.0F, secondary, ui::HAlign::Right);
  }
  const bool globalSettings = dialog.button("##detail_local_global", "打开全局设置", globalTop, 38.0F);
  if (dialog.action("##detail_local_defaults", "恢复默认", 0, 3, false)) {
    state.offsetMs = 0;
    state.dialect.clear();
    ui::cancelPointer();
    syncOffsetText(state);
  }
  bool close = dialog.action("##detail_local_cancel", "取消", 1, 3, false) || dialog.dismissed();
  if (dialog.action("##detail_local_save", "保存", 2, 3, true, state.offsetValid)) {
    if (context.library.updateLocalSettings(record.id, state.offsetMs, state.dialect)) {
      notify(context, "已保存谱面设置");
      close = true;
    } else {
      notify(context, "保存失败");
    }
  }
  if (close || globalSettings) closeDetailSettings();
  if (globalSettings) {
    context.settingsTab = 0;
    context.settingsReturn = Screen::Detail;
    navigateTo(context, Screen::Settings);
  }
}

} // namespace

bool closeDetailSettings() {
  auto& state = localSettings();
  const bool open = state.open;
  state.open = false;
  state.justOpened = false;
  state.offsetActive = false;
  if (ui::ready() && ui::modalOpen(kLocalSettingsModal)) ui::closeModal();
  return open;
}

void drawDetailScreen(AppContext& context) {
  const ui::Canvas canvas = detailCanvas();
  const ui::Point viewport = canvas.viewport;

  ui::Paint* drawList = ui::paint();

  const auto record = context.library.find(context.activeChartId);
  LocalSettingsState& local = localSettings();
  DetailInfoDialog& info = infoDialog();
  if (info.open() && (!record || info.chartId != record->id || !ui::modalOpen(kInfoDialogModal))) {
    info.close();
  }
  if (local.open && (!record || local.chartId != record->id)) {
    closeDetailSettings();
  }
  if (!record) {
    ui::drawBackdrop(drawList, viewport, context.nowSec);
    drawList->fillRect(ui::Point(0.0F, 0.0F), viewport, ui::argb(0x46000000U));
    ui::TextStyle message;
    message.sizeDp = 22.0F;
    message.bold = true;
    message.align = ui::HAlign::Center;
    message.valign = ui::VAlign::Middle;
    message.color = ui::argb(ui::kTextSecondary);
    ui::drawLabel(drawList, canvas, ui::Box{0.0F, 0.0F, viewport.x / canvas.scale,
                                      viewport.y / canvas.scale},
        "谱面不存在或已删除", message, context.nowSec);
    const ui::PanelStyle backStyle = ui::edgePlate(true);
    const ui::Box backBox = hostBox(canvas, 0.0F, ui::kCornerPlateGapDp,
        ui::kCornerPlateWidthDp, ui::kCornerPlateHeightDp);
    const ui::Interaction back = ui::panelInteraction("##detail_back", canvas, backBox, backStyle);
    drawBackPlate(context, drawList, canvas, backBox, backStyle);

    if (back.pressed) navigateTo(context, Screen::Library);
    return;
  }

  const bool dialogWasOpen = info.open();

  pollClassification(local);
  const bool localWasOpen = local.open;

  // The page never owns a background: the GPU backdrop already draws the chart illustration
  // behind the grid (Application.cpp feeds it the active record). The page adds the same
  // root shade as every other screen, then one more dimmed copy of the artwork plus a flat
  // scrim on top of it.
  const float contentWidth = viewport.x / canvas.scale;
  const float contentHeight = viewport.y / canvas.scale;
  drawList->fillRect(ui::Point(0.0F, 0.0F), viewport, ui::argb(0x46000000U));
  // The GPU backdrop above this page owns the artwork. Drawing another copy here used a
  // different image size and crop, which caused a small apparent shift when the sharp image
  // replaced the list thumbnail.
  drawList->fillRect(ui::Point(0.0F, 0.0F), viewport, ui::argb(ui::kDetailCoverShade));

  // Corner controls are real-pixel plates on the unscaled host.
  const ui::PanelStyle backStyle = ui::edgePlate(true);
  const ui::PanelStyle topStyle = topPlateStyle();
  const ui::PanelStyle sideStyle = ui::edgePlate(false);
  const float hostUnit = canvas.dp(1.0F) / canvas.scale;
  const float plateWidth = ui::kCornerPlateWidthDp * hostUnit;
  const float plateHeight = ui::kCornerPlateHeightDp * hostUnit;
  const float plateGap = ui::kCornerPlateGapDp * hostUnit;
  const ui::Box backBox = hostBox(canvas, 0.0F, ui::kCornerPlateGapDp,
      ui::kCornerPlateWidthDp, ui::kCornerPlateHeightDp);
  const ui::Box infoBox{contentWidth - plateWidth, plateGap,
      contentWidth, plateGap + plateHeight};
  const ui::Box settingsBox{contentWidth - plateWidth, infoBox.y1 + plateGap,
      contentWidth, infoBox.y1 + plateGap + plateHeight};
  const ui::Box startBox{contentWidth - plateWidth,
      contentHeight - plateGap - plateHeight, contentWidth, contentHeight - plateGap};
  // The recording button sits directly above the start plate at the same width, so the two read as
  // a pair of actions on the chart rather than as unrelated controls.
  const ui::Box renderBox{contentWidth - plateWidth,
      startBox.y0 - plateGap - plateHeight, contentWidth, startBox.y0 - plateGap};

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
    const auto start = ui::control("##detail_start",
        {canvas.point(startBox.x0, startBox.y0), canvas.point(startBox.x1, startBox.y1)});
    static double pressStartSec = -1.0;
    static bool practiceTriggered = false;
    if (start.activated) {
      pressStartSec = context.nowSec;
      practiceTriggered = false;
    }
    if (start.active && !practiceTriggered && pressStartSec >= 0.0
        && context.nowSec - pressStartSec > 0.45) {
      practiceTriggered = true;
      startChartWithLoading(context, true);
    }
    if (start.deactivated) {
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
    ui::TextStyle text = canvasFitTextStyle(kNameSize, true, ui::argb(ui::kTextPrimary));
    text.paddingLeftDp = kContentInset * kCanvasTextScale;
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
    const float left = kContentInset;
    const float right = kInfoWidth - kInfoHeight * kSkewSlope - kContentInset;
    const char* const keys[] = {"charter", "composer"};
    const std::string values[] = {record->info.charter, record->info.composer};
    for (int index = 0; index < 2; ++index) {
      const float rowTop = kInfoTop + 9.0F + static_cast<float>(index) * 49.0F;
      ui::TextStyle key = canvasFitTextStyle(kInfoKeySize, false, ui::argb(0xB8FFFFFFU));
      ui::drawLabel(drawList, canvas, ui::Box{left, rowTop, right, rowTop + 19.0F}, keys[index],
          key, context.nowSec);
      const auto wrapped = wrapText(orUnknown(values[index]), 29);
      const float valueTop = rowTop + 20.0F;
      const float lineHeight = wrapped.size() > 1 ? 14.0F : 26.0F;
      for (std::size_t line = 0; line < wrapped.size() && line < 2; ++line) {
        ui::TextStyle value = canvasFitTextStyle(kInfoValueSize, false, ui::argb(ui::kTextPrimary));
        ui::drawLabel(drawList, canvas,
            ui::Box{left, valueTop + static_cast<float>(line) * lineHeight, right,
                valueTop + static_cast<float>(line + 1) * lineHeight},
            wrapped[line], value, context.nowSec);
      }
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
    drawChipDifficulty(drawList, canvas, box, record->difficulty, context.nowSec);
  }

  // Best score plate along the bottom-left.
  {
    const float panelTop = kCanvasHeight - kScoreBottom - kScoreHeight;
    ui::PanelStyle style = ui::glassPanel(ui::argb(ui::kDetailInfoPanel), ui::argb(0x00FFFFFFU));
    style.straightLeft = true;
    style.strokeWidthDp = 0.0F;
    const ui::Box box{0.0F, panelTop, kScoreWidth, panelTop + kScoreHeight};
    ui::drawPanelShape(drawList, canvas, box, style);

    const ui::Point gradeCenter =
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
  drawIconOnPlate(context, drawList, canvas, renderBox, sideStyle, "res/render.png", true,
      25.0F, 15.0F);
  drawIconOnPlate(context, drawList, canvas, startBox, sideStyle, "res/start.png", true);

  // ---- information dialog ----
  if (info.open()) drawInfoDialog(info, *record, context.nowSec);

  // ---- per-chart settings dialog ----
  if (local.open) drawLocalSettingsDialog(context, *record);

  if (infoPressed) info.begin(*record, context.nowSec);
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
