#include "rechigros/app/AppContext.hpp"

#include "ImportDialogs.hpp"

#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/platform/FileDialog.hpp"
#include "rechigros/platform/FileSystem.hpp"

#include "rechigros/app/Ui.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

// Chart list screen: the local library, the two catalogue placeholder tabs and the
// manage-mode layout. Geometry is authored in density units taken from the design
// layout, converted to screen pixels, then handed to the shared layout primitives in
// design coordinates so drawing and hit testing stay consistent.
namespace rechigros::app {
namespace {

// ---------------------------------------------------------------------------
// Palette and metrics (density units)
// ---------------------------------------------------------------------------

constexpr std::uint32_t kPanelFill = 0x7B070A10U;
constexpr std::uint32_t kCardFill = 0xB2171A20U;
constexpr std::uint32_t kCardStroke = 0x6FFFFFFFU;
constexpr std::uint32_t kCoverShade = 0x85000000U;
constexpr std::uint32_t kStateText = 0xDFFFFFFFU;
constexpr std::uint32_t kPlateFill = 0x8610171DU;
constexpr std::uint32_t kSearchFill = 0x9DE7EBF0U;
constexpr std::uint32_t kSearchStroke = 0x7EFFFFFFU;
constexpr std::uint32_t kPageFill = 0x99E2E6EBU;
constexpr std::uint32_t kPageStroke = 0x70FFFFFFU;
constexpr std::uint32_t kCheckFill = 0xFFFFFFFFU;
constexpr int kCoverAlpha = 184; // 0.72 * 255
constexpr int kGridColumns = 4;
constexpr int kOnlinePageSize = 16;
constexpr float kSlope = 0.2679492F; // tan(15 degrees)
constexpr double kTabSwitchIntervalSeconds = 0.26;
constexpr double kDialogEnterSeconds = 0.2;
// A press that stays inside the tap slop for this long claims the card it landed on and
// opens manage mode. The value is the platform's own long-press timeout.
constexpr double kLongPressSeconds = 0.5;
// Movement of up to this many density units is still a press rather than a scroll.
constexpr float kTapSlopDp = 6.0F;

const char* const kChartTabs[] = {"本地", "上架", "未上架"};

// ---------------------------------------------------------------------------
// Screen-space mapping
// ---------------------------------------------------------------------------

// Maps the density-unit geometry of the screen layout onto the current viewport. A
// density value `v` becomes `v * densityPixels` screen pixels measured from the screen
// origin; boxes are finally converted to the centred design canvas the draw helpers use.
struct ScreenMap {
  ui::Canvas canvas;
  ui::Point origin{};
  ui::Point viewport{};
  float scale{1.0F};

  static ScreenMap current() {
    ScreenMap map;
    map.canvas = ui::canvas();
    map.origin = map.canvas.origin;
    map.viewport = map.canvas.viewport;
    map.scale = map.canvas.scale;
    return map;
  }

  // Density units to pixels.
  [[nodiscard]] float px(float value) const { return canvas.dp(value); }
  // Density value to an integral pixel count. The epsilon compensates for the float
  // rounding of the density ratio so exact half-pixel values round the way the screen
  // layout rounds them.
  [[nodiscard]] int rpx(float value) const {
    return static_cast<int>(std::lround(static_cast<double>(canvas.dp(value)) + 1.0e-3));
  }
  [[nodiscard]] float designX(float pixel) const { return (pixel - origin.x) / scale; }
  [[nodiscard]] float designY(float pixel) const { return (pixel - origin.y) / scale; }
  // Pixel rectangle to a design-space box.
  [[nodiscard]] ui::Box box(float x0, float y0, float x1, float y1) const {
    return ui::Box{designX(x0), designY(y0), designX(x1), designY(y1)};
  }
};

[[nodiscard]] ui::TextStyle labelStyle(float sizeDp, bool bold, ui::Color color,
    ui::HAlign align = ui::HAlign::Left, ui::VAlign valign = ui::VAlign::Middle) {
  ui::TextStyle style;
  style.sizeDp = sizeDp;
  style.bold = bold;
  style.color = color;
  style.align = align;
  style.valign = valign;
  style.fitWidth = true;
  return style;
}

[[nodiscard]] bool insideRect(float x0, float y0, float x1, float y1, ui::Point point) {
  return point.x >= x0 && point.x < x1 && point.y >= y0 && point.y < y1;
}

// Releases the press inside the rectangle once, mirroring the panel helper for flat areas.
struct RectInteraction {
  bool pressed{};
  bool hovered{};
};

[[nodiscard]] RectInteraction rectInteraction(const char* id, float x0, float y0, float x1,
    float y1) {
  RectInteraction result;
  if (x1 <= x0 || y1 <= y0) return result;
  const auto state = ui::control(id, {{x0, y0}, {x1, y1}});
  // The button only reports a release after a press of its own, so a gesture that started on
  // another control or on the page before this one never reaches the handler.
  result.pressed = state.pressed;
  result.hovered = state.hovered;
  return result;
}

std::string toLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
      [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return value;
}

// Number of UTF-16 code units, which is what the marquee threshold counts.
std::size_t textLength(std::string_view text) {
  std::size_t length = 0;
  for (std::size_t index = 0; index < text.size();) {
    const auto lead = static_cast<unsigned char>(text[index]);
    std::size_t step = 1;
    if ((lead & 0x80U) == 0) {
      step = 1;
    } else if ((lead & 0xE0U) == 0xC0U) {
      step = 2;
    } else if ((lead & 0xF0U) == 0xE0U) {
      step = 3;
    } else {
      step = 4;
    }
    length += step == 4 ? 2 : 1;
    index += step;
  }
  return length;
}

bool shouldMarquee(std::string_view text) { return textLength(text) > 12; }

std::string nonEmpty(const std::string& value) {
  return value.empty() ? std::string("Unkown") : value;
}

std::string formatScore(int score) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%07d", score > 0 ? score : 0);
  return buffer;
}

bool matchesSearch(const ChartRecord& record, const std::string& query) {
  if (query.empty()) return true;
  const std::string haystack = toLower(record.songName + " " + record.difficulty);
  return haystack.find(query) != std::string::npos;
}

// ---------------------------------------------------------------------------
// Persistent screen state
// ---------------------------------------------------------------------------

struct TabAnimation {
  int from{};
  int to{};
  double startSec{};
};

struct GridState {
  int scroll{};
  bool dragging{};
  bool armed{};
  ui::Point dragStart{};
  int dragStartScroll{};
  float dragDistance{};
  // Press-and-hold bookkeeping. The target is fixed when the press lands, because by the
  // time the hold is long enough to count the row may already have scrolled away from the
  // finger.
  double pressStartSec{};
  int pressedCard{-1};
  bool longPressFired{};
};

struct DialogState {
  enum class Kind { None, Search, PageJump, ImportSource, DeleteConfirm };
  Kind kind{Kind::None};
  double openSec{-1.0};
  char buffer[256]{};
  bool focusPending{};
};

struct ListState {
  TabAnimation tabs;
  GridState grid;
  DialogState dialog;
  int onlinePage{};
  // 0 none, 1 chart package, 2 chart folder, 3 loose files. Set by the import dialog and
  // serviced after the frame so the picker never opens inside a draw.
  int pendingImport{};
  std::vector<const ChartRecord*> visible;
  double lastTabSwitchSec{-100.0};
};

// Immediate-mode screens keep their animation and scroll state next to the draw code.
ListState& state() {
  static ListState instance;
  return instance;
}

// ---------------------------------------------------------------------------
// Grid geometry
// ---------------------------------------------------------------------------

struct GridGeometry {
  int panelL{};
  int panelT{};
  int panelR{};
  int panelB{};
  int gridL{};
  int gridT{};
  int gridR{};
  int gridB{};
  int margins{};
  int bottomPadding{};
  std::array<int, kGridColumns + 1> borders{};
  int rowHeight{};

  [[nodiscard]] int cardLeft(int column) const { return gridL + borders[column] + margins; }
  [[nodiscard]] int cardRight(int column) const {
    return gridL + borders[column + 1] - margins;
  }
  [[nodiscard]] int cardWidth(int column) const { return cardRight(column) - cardLeft(column); }
  [[nodiscard]] int cardHeight(int column) const {
    return static_cast<int>(std::lround(cardWidth(column) * 9.0 / 16.0));
  }
  [[nodiscard]] int cardTop(int row, int scroll) const {
    return gridT - scroll + row * rowHeight + margins;
  }
  [[nodiscard]] int gridHeight() const { return gridB - gridT; }
  [[nodiscard]] int contentHeight(int rows) const {
    return rows * rowHeight + bottomPadding;
  }
};

// Span borders distributed the way the grid layout manager spreads the leftover
// pixels: the remainder is handed out from the leading spans.
std::array<int, kGridColumns + 1> distributeSpans(int total) {
  std::array<int, kGridColumns + 1> borders{};
  borders[0] = 0;
  const int sizePerSpan = total / kGridColumns;
  const int remainder = total % kGridColumns;
  int consumed = 0;
  int additional = 0;
  for (int span = 1; span <= kGridColumns; ++span) {
    int itemSize = sizePerSpan;
    additional += remainder;
    if (additional > 0 && (kGridColumns - additional) < remainder) {
      itemSize += 1;
      additional -= kGridColumns;
    }
    consumed += itemSize;
    borders[static_cast<std::size_t>(span)] = consumed;
  }
  return borders;
}

GridGeometry computeGrid(const ScreenMap& map) {
  GridGeometry grid;
  const int viewportWidth = static_cast<int>(std::lround(map.viewport.x));
  const int viewportHeight = static_cast<int>(std::lround(map.viewport.y));
  grid.panelL = map.rpx(72.0F);
  grid.panelT = map.rpx(74.0F);
  grid.panelR = viewportWidth - map.rpx(98.0F);
  grid.panelB = viewportHeight - map.rpx(6.0F);
  grid.gridL = grid.panelL + map.rpx(8.0F);
  grid.gridT = grid.panelT + map.rpx(10.0F);
  grid.gridR = grid.panelR - map.rpx(8.0F);
  grid.gridB = grid.panelB;
  grid.margins = map.rpx(5.0F);
  grid.bottomPadding = map.rpx(18.0F);
  grid.borders = distributeSpans(std::max(1, grid.gridR - grid.gridL));
  int tallest = 0;
  for (int column = 0; column < kGridColumns; ++column) {
    tallest = std::max(tallest, grid.cardHeight(column));
  }
  grid.rowHeight = tallest + grid.margins * 2;
  return grid;
}

// ---------------------------------------------------------------------------
// Card drawing
// ---------------------------------------------------------------------------

// Draws the card name. The shared label pass owns the marquee motion and the continuous
// edge fade; the card only supplies the label box and its text style.
void drawCardName(ui::Paint* drawList, const ScreenMap& map, const ui::Box& designBox,
    const std::string& text, const ui::TextStyle& style, double nowSec) {
  ui::drawLabel(drawList, map.canvas, designBox, text, style, nowSec);
}

void drawChartCard(const ScreenMap& map, AppContext& context, const ChartRecord& record,
    int x0, int y0, int x1, int y1, bool manageMode, bool selected, double nowSec) {
  ui::Paint* drawList = ui::paint();
  if (x1 <= x0 || y1 <= y0) return;
  const ui::Point topLeft(static_cast<float>(x0), static_cast<float>(y0));
  const ui::Point bottomRight(static_cast<float>(x1), static_cast<float>(y1));

  // Plate fill, then the artwork and its shade, then the plate stroke on top.
  drawList->fillRect(topLeft, bottomRight, ui::argb(kCardFill));
  const std::uint64_t cover = coverTexture(context, record, 320);
  if (cover != 0) {
    drawList->pushClip(topLeft, bottomRight, true);
    ui::drawImage(drawList, ui::PxRect{topLeft, bottomRight}, cover,
        context.textures.width(cover), context.textures.height(cover), ui::ImageFit::CenterCrop,
        ui::color(255, 255, 255, kCoverAlpha));
    drawList->popClip();
  }
  drawList->fillRect(topLeft, bottomRight, ui::argb(kCoverShade));
  ui::PanelStyle border = ui::rectPanel(0x00000000U, ui::argb(kCardStroke));
  border.strokeWidthDp = 1.0F;
  ui::drawPanelShape(drawList, map.canvas, map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x1), static_cast<float>(y1)), border);

  const ui::Color white = ui::argb(0xFFFFFFFFU);
  const int halfWidth = (x1 - x0) / 2;
  const int bandHeight = map.rpx(28.0F);

  // Difficulty on the left half of the top band. The sizes are calibrated to the ink boxes
  // measured on the captured screen, which renders these labels smaller than the layout's
  // density values.
  ui::TextStyle difficultyStyle = labelStyle(9.2F, true, white);
  difficultyStyle.paddingLeftDp = 9.0F;
  difficultyStyle.paddingRightDp = 8.0F;
  ui::drawLabel(drawList, map.canvas,
      map.box(static_cast<float>(x0), static_cast<float>(y0),
          static_cast<float>(x0 + halfWidth), static_cast<float>(y0 + bandHeight)),
      nonEmpty(record.difficulty), difficultyStyle, nowSec);

  // Best score on the right half of the top band.
  ui::TextStyle scoreStyle = labelStyle(9.8F, false, white, ui::HAlign::Right);
  scoreStyle.paddingRightDp = 8.5F;
  ui::drawLabel(drawList, map.canvas,
      map.box(static_cast<float>(x0 + halfWidth), static_cast<float>(y0),
          static_cast<float>(x1), static_cast<float>(y0 + bandHeight)),
      formatScore(record.bestScore), scoreStyle, nowSec);

  // Chart name along the bottom edge; long names scroll, manage mode reserves the check
  // plate's corner.
  const int nameHeight = map.rpx(32.0F);
  const int nameBottom = y1 - map.rpx(4.0F);
  ui::TextStyle nameStyle = labelStyle(10.7F, true, white);
  nameStyle.fitWidth = false;
  nameStyle.marquee = manageMode || shouldMarquee(record.songName);
  nameStyle.paddingLeftDp = 10.0F;
  nameStyle.paddingRightDp = manageMode ? 44.0F : 12.0F;
  nameStyle.fadingEdgeDp = 18.0F;
  drawCardName(drawList, map,
      map.box(static_cast<float>(x0), static_cast<float>(nameBottom - nameHeight),
          static_cast<float>(x1), static_cast<float>(nameBottom)),
      nonEmpty(record.songName), nameStyle, nowSec);

  // Selection plate shown while managing the library.
  if (manageMode) {
    const int checkWidth = map.rpx(28.0F);
    const int checkHeight = map.rpx(20.0F);
    const int checkX = x1 - checkWidth;
    const int checkY = y1 - checkHeight;
    ui::PanelStyle check = ui::glassPanel(ui::argb(kCheckFill), ui::argb(kCheckFill));
    check.straightRight = true;
    check.strokeWidthDp = 1.0F;
    ui::drawPanelShape(drawList, map.canvas,
        map.box(static_cast<float>(checkX), static_cast<float>(checkY),
            static_cast<float>(x1), static_cast<float>(y1)),
        check);
    if (selected) {
      const std::uint64_t checked = assetTexture(context, "res/checked.png", 64);
      if (checked != 0) {
        const int padLeft = map.rpx(6.0F);
        const int padTop = map.rpx(3.0F);
        const int padRight = map.rpx(5.0F);
        const int padBottom = map.rpx(3.0F);
        ui::drawImage(drawList,
            ui::PxRect{ui::Point(static_cast<float>(checkX + padLeft),
                          static_cast<float>(checkY + padTop)),
                ui::Point(static_cast<float>(x1 - padRight),
                    static_cast<float>(y1 - padBottom))},
            checked, context.textures.width(checked), context.textures.height(checked),
            ui::ImageFit::FitCenter);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Corner plates, back plate, tab strip and search field
// ---------------------------------------------------------------------------

struct PlateMetrics {
  int width{};
  int height{};
};

PlateMetrics sidePlateMetrics(const ScreenMap& map) {
  PlateMetrics metrics;
  metrics.width = map.rpx(ui::kCornerPlateWidthDp);
  metrics.height = map.rpx(ui::kCornerPlateHeightDp);
  return metrics;
}

// One 78 x 48 dp corner plate with a bright leading edge and a centred icon.
bool drawSidePlate(const ScreenMap& map, AppContext& context, const char* id, const char* asset,
    int rightMarginDp, int bottomMarginDp, bool topAligned, int accentEdge, bool interactive) {
  const PlateMetrics metrics = sidePlateMetrics(map);
  const int viewportWidth = static_cast<int>(std::lround(map.viewport.x));
  const int viewportHeight = static_cast<int>(std::lround(map.viewport.y));
  const int x1 = viewportWidth - map.rpx(static_cast<float>(rightMarginDp));
  int y0 = 0;
  int y1 = 0;
  if (topAligned) {
    y0 = std::max(map.rpx(static_cast<float>(bottomMarginDp)),
        map.rpx(ui::kCornerPlateGapDp));
    y1 = y0 + metrics.height;
  } else {
    y1 = viewportHeight - (map.rpx(static_cast<float>(bottomMarginDp))
        + map.rpx(ui::kCornerPlateGapDp));
    y0 = y1 - metrics.height;
  }
  const int x0 = x1 - metrics.width;

  ui::PanelStyle style = ui::glassPanel(ui::argb(kPlateFill), 0x00FFFFFFU);
  style.strokeWidthDp = 0.0F;
  style.straightRight = true;
  style.accentEdge = accentEdge;
  style.accent = ui::argb(0xFFFFFFFFU);
  style.accentWidthDp = 3.2F;
  const ui::Box box = map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x1), static_cast<float>(y1));
  ui::Interaction interaction;
  if (interactive) {
    interaction = ui::panelInteraction(id, map.canvas, box, style);
  }
  const std::uint64_t texture = assetTexture(context, asset, 96);
  ui::drawIconPlate(ui::paint(), map.canvas, box, style, texture,
      context.textures.width(texture), context.textures.height(texture), 16.0F, 10.0F, 3.0F);
  return interaction.pressed;
}

// Page indicator plate used by the catalogue tabs: 88 x 34 dp above the two page buttons.
bool drawPagePlate(const ScreenMap& map, int page, int pageCount, bool interactive) {
  const int viewportWidth = static_cast<int>(std::lround(map.viewport.x));
  const int viewportHeight = static_cast<int>(std::lround(map.viewport.y));
  const int width = map.rpx(88.0F);
  const int height = map.rpx(34.0F);
  const int x1 = viewportWidth;
  const int x0 = x1 - width;
  const int y1 = viewportHeight - map.rpx(124.0F);
  const int y0 = y1 - height;
  ui::PanelStyle style = ui::glassPanel(ui::argb(kPageFill), ui::argb(kPageStroke));
  style.strokeWidthDp = 1.0F;
  style.straightRight = true;
  const ui::Box box = map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x1), static_cast<float>(y1));
  ui::Interaction interaction;
  if (interactive) {
    interaction = ui::panelInteraction("##library_page", map.canvas, box, style);
  }
  ui::drawPanelShape(ui::paint(), map.canvas, box, style);
  ui::TextStyle textStyle = labelStyle(12.4F, true, ui::argb(0xFFFFFFFFU), ui::HAlign::Center);
  const std::string text = std::to_string(page + 1) + "/" + std::to_string(pageCount);
  ui::drawLabel(ui::paint(), map.canvas, box, text, textStyle, 0.0);
  return interaction.pressed;
}

bool drawBackPlate(const ScreenMap& map, AppContext& context, bool interactive) {
  const int x0 = 0;
  const int y0 = map.rpx(ui::kCornerPlateGapDp);
  const int x1 = map.rpx(ui::kCornerPlateWidthDp);
  const int y1 = y0 + map.rpx(ui::kCornerPlateHeightDp);
  ui::PanelStyle style = ui::glassPanel(ui::argb(kPlateFill), 0x00FFFFFFU);
  style.strokeWidthDp = 0.0F;
  style.straightLeft = true;
  style.accentEdge = 2; // right edge
  style.accent = ui::argb(0xFFFFFFFFU);
  style.accentWidthDp = 3.2F;
  const ui::Box box = map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x1), static_cast<float>(y1));
  ui::Interaction interaction;
  if (interactive) {
    interaction = ui::panelInteraction("##library_back", map.canvas, box, style);
  }
  // The visible arrow is centred on the parallelogram's centroid, not its bounding box.
  const float widthDp = ui::kCornerPlateWidthDp;
  const float heightDp = ui::kCornerPlateHeightDp;
  const float skewDp = std::min(heightDp * kSlope, widthDp * 0.42F);
  const float imageSizeDp = std::min(widthDp - 32.0F, heightDp - 20.0F);
  const float translateXDp = -skewDp * 0.25F + imageSizeDp * (0.5F - 87.337F / 200.0F);
  const std::uint64_t texture = assetTexture(context, "res/return.png", 96);
  ui::drawIconPlate(ui::paint(), map.canvas, box, style, texture,
      context.textures.width(texture), context.textures.height(texture), 16.0F, 10.0F,
      translateXDp);
  return interaction.pressed;
}

int drawTabStrip(const ScreenMap& map, AppContext& context, bool interactive) {
  const int x0 = map.rpx(170.0F);
  const int y0 = map.rpx(11.0F);
  const int width = map.rpx(330.0F);
  const int height = map.rpx(42.0F);
  const ui::Box box = map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x0 + width), static_cast<float>(y0 + height));
  int clicked = -1;
  if (interactive) {
    const RectInteraction interaction = rectInteraction("##library_tabs",
        static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x0 + width),
        static_cast<float>(y0 + height));
    if (interaction.pressed) {
      // The slice comes from the press position, so a finger that slides from one tab to the
      // next before lifting selects the tab it was pressed on.
      clicked = ui::hitTabBar(map.canvas, box,
          ui::input().pressOrigin,
          static_cast<int>(std::size(kChartTabs)));
    }
  }
  const ListState& current = state();
  ui::Paint* drawList = ui::paint();
  const float pixelWidth = static_cast<float>(width);
  const float pixelHeight = static_cast<float>(height);
  const float barTop = pixelHeight * 0.14F;
  const float barBottom = pixelHeight * 0.86F;
  const float trackSkew = std::tan(15.0F * 3.14159265358979323846F / 180.0F)
      * (barBottom - barTop);
  // The sliding plate spans the full tab height, so its trailing edge slants further than
  // the dark track behind it.
  const float plateSkew = std::tan(15.0F * 3.14159265358979323846F / 180.0F) * pixelHeight;
  const auto skewRect = [&](float leftTop, float top, float rightTop, float bottom,
      float skew, ui::Color color) {
    ui::Point points[4];
    points[0] = ui::Point(static_cast<float>(x0) + leftTop, static_cast<float>(y0) + top);
    points[1] = ui::Point(static_cast<float>(x0) + rightTop, static_cast<float>(y0) + top);
    points[2] = ui::Point(static_cast<float>(x0) + rightTop - skew, static_cast<float>(y0) + bottom);
    points[3] = ui::Point(static_cast<float>(x0) + leftTop - skew, static_cast<float>(y0) + bottom);
    drawList->fillPolygon(points, 4, color);
  };

  static constexpr float kCenters[3] = {0.22F, 0.50F, 0.78F};
  static constexpr float kWidths[3] = {0.23F, 0.23F, 0.29F};
  const float progress = ui::progress(current.tabs.startSec, 0.34F,
      ui::Interp::EaseOutCubic, context.nowSec);
  const bool moving = current.tabs.from != current.tabs.to && current.tabs.startSec > 0.0;
  const int fromIndex = std::clamp(current.tabs.from, 0, 2);
  const int toIndex = std::clamp(current.tabs.to, 0, 2);
  const float selectedCenter = kCenters[fromIndex]
      + (kCenters[toIndex] - kCenters[fromIndex]) * progress;
  const float selectedWidth = kWidths[fromIndex]
      + (kWidths[toIndex] - kWidths[fromIndex]) * progress;
  const float selectedLeft = selectedCenter - selectedWidth * 0.5F;
  const float selectedRight = selectedCenter + selectedWidth * 0.5F;

  skewRect(pixelWidth * 0.055F + trackSkew, barTop, pixelWidth * 0.945F, barBottom, trackSkew,
      ui::color(5, 7, 11, 178));
  skewRect(selectedLeft * pixelWidth + trackSkew, 0.0F, selectedRight * pixelWidth, pixelHeight,
      plateSkew, ui::color(232, 234, 238, 255));

  for (int index = 0; index < 3; ++index) {
    float selectedAmount = 0.0F;
    if (!moving) {
      selectedAmount = index == toIndex ? 1.0F : 0.0F;
    } else if (index == fromIndex) {
      selectedAmount = 1.0F - progress;
    } else if (index == toIndex) {
      selectedAmount = progress;
    }
    const int tone = static_cast<int>(std::lround(255.0F * (1.0F - selectedAmount)));
    const ui::Color color = ui::color(tone, tone, tone, 255);
    const float available = std::max(1.0F,
        std::round(kWidths[index] * pixelWidth - trackSkew - map.px(8.0F)));
    const float centerX = static_cast<float>(x0) + kCenters[index] * pixelWidth;
    // The label is baked into a fixed box centred on the slice and lets the box
    // fit the text; the calibrated size keeps the ink box on the captured one.
    ui::TextStyle style = labelStyle(11.8F, true, color, ui::HAlign::Center);
    ui::drawLabel(drawList, map.canvas,
        map.box(centerX - available * 0.5F, static_cast<float>(y0),
            centerX + available * 0.5F, static_cast<float>(y0 + height)),
        kChartTabs[index], style, context.nowSec);
  }
  return clicked;
}

bool drawSearchField(const ScreenMap& map, AppContext& context, bool interactive) {
  const int viewportWidth = static_cast<int>(std::lround(map.viewport.x));
  const int x1 = viewportWidth - map.rpx(98.0F);
  const int x0 = x1 - map.rpx(172.0F);
  const int y0 = map.rpx(14.0F);
  const int y1 = y0 + map.rpx(36.0F);
  ui::PanelStyle style = ui::rectPanel(ui::argb(kSearchFill), ui::argb(kSearchStroke));
  style.strokeWidthDp = 1.0F;
  const ui::Box box = map.box(static_cast<float>(x0), static_cast<float>(y0),
      static_cast<float>(x1), static_cast<float>(y1));
  bool pressed = false;
  if (interactive) {
    const RectInteraction interaction = rectInteraction("##library_search",
        static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1),
        static_cast<float>(y1));
    pressed = interaction.pressed;
  }
  ui::drawPanelShape(ui::paint(), map.canvas, box, style);
  ui::TextStyle textStyle = labelStyle(11.9F, true, ui::argb(0xFFFFFFFFU));
  textStyle.paddingLeftDp = 18.0F;
  textStyle.paddingRightDp = 14.0F;
  const std::string text = context.searchQuery.empty() ? std::string("搜索曲名")
                                                       : context.searchQuery;
  ui::drawLabel(ui::paint(), map.canvas, box, text, textStyle, context.nowSec);
  return pressed;
}

// ---------------------------------------------------------------------------
// Scrolling and card hits
// ---------------------------------------------------------------------------

void clampScroll(const GridGeometry& grid, int rows) {
  ListState& current = state();
  const int maxScroll = std::max(0, grid.contentHeight(rows) - grid.gridHeight());
  current.grid.scroll = std::clamp(current.grid.scroll, 0, maxScroll);
}

// Index of the card under a screen point, or -1 when the point is outside the grid or on
// the gutters between cards. The scroll offset is passed in because a press and its release
// are resolved against the offset that was current at that moment.
int cardAtPoint(const GridGeometry& grid, ui::Point point, int scroll, int recordCount) {
  if (!insideRect(static_cast<float>(grid.gridL), static_cast<float>(grid.gridT),
          static_cast<float>(grid.gridR), static_cast<float>(grid.gridB), point)) {
    return -1;
  }
  const int localX = static_cast<int>(std::lround(point.x)) - grid.gridL;
  const int localY = static_cast<int>(std::lround(point.y)) - grid.gridT + scroll;
  int column = -1;
  for (int candidate = 0; candidate < kGridColumns; ++candidate) {
    if (localX >= grid.borders[static_cast<std::size_t>(candidate)]
        && localX < grid.borders[static_cast<std::size_t>(candidate) + 1]) {
      column = candidate;
      break;
    }
  }
  if (column < 0) return -1;
  const int row = localY / grid.rowHeight;
  if (row < 0) return -1;
  // localY is measured from the top of the scroll content, so a card starts at its row
  // offset plus the outer margin, not at the row offset plus the grid's screen origin.
  const int top = row * grid.rowHeight + grid.margins;
  const int height = grid.cardHeight(column);
  if (localY < top || localY >= top + height) return -1;
  const int index = row * kGridColumns + column;
  if (index < 0 || index >= recordCount) return -1;
  const int cardLeft = grid.cardLeft(column) - grid.gridL;
  const int cardWidth = grid.cardWidth(column);
  if (localX < cardLeft || localX >= cardLeft + cardWidth) return -1;
  return index;
}

struct GridInputResult {
  // Card index whose tap was released this frame, or -1.
  int tappedCard{-1};
  // Card index that completed a press-and-hold this frame, or -1. A hold is reported once
  // per gesture and is never also reported as a tap.
  int heldCard{-1};
};

// Handles wheel and drag scrolling, the press-and-hold that claims a card, and the tap that
// selects or opens one. `gestureOwned` is false when the press in flight began on another
// page; such a press may not start a drag or resolve as a tap here.
GridInputResult updateGridInput(const ScreenMap& map, const GridGeometry& grid, int rows,
    const std::vector<const ChartRecord*>& visible, double nowSec, bool gestureOwned) {
  GridInputResult result;
  ListState& current = state();
  const int recordCount = static_cast<int>(visible.size());
  const int maxScroll = std::max(0, grid.contentHeight(rows) - grid.gridHeight());
  const bool hovered = insideRect(static_cast<float>(grid.gridL), static_cast<float>(grid.gridT),
      static_cast<float>(grid.gridR), static_cast<float>(grid.gridB), ui::input().pointer);
  const float tapSlop = map.px(kTapSlopDp);

  if (hovered && ui::input().wheel.y != 0.0F) {
    current.grid.scroll -= static_cast<int>(std::lround(ui::input().wheel.y * map.px(80.0F)));
  }
  if (hovered && gestureOwned && ui::input().pressed) {
    current.grid.dragging = true;
    current.grid.armed = true;
    current.grid.dragStart = ui::input().pointer;
    current.grid.dragStartScroll = current.grid.scroll;
    current.grid.dragDistance = 0.0F;
    // The card is resolved on the press, not when the hold expires: by then the grid may
    // have scrolled and the finger would no longer sit over the card it started on.
    current.grid.pressStartSec = nowSec;
    current.grid.pressedCard = cardAtPoint(grid, ui::input().pointer, current.grid.scroll, recordCount);
    current.grid.longPressFired = false;
  }
  if (current.grid.dragging) {
    const ui::Point delta(ui::input().pointer.x - current.grid.dragStart.x,
        ui::input().pointer.y - current.grid.dragStart.y);
    current.grid.dragDistance = std::max(current.grid.dragDistance,
        std::sqrt(delta.x * delta.x + delta.y * delta.y));
    current.grid.scroll = current.grid.dragStartScroll
        - static_cast<int>(std::lround(delta.y));
    if (!ui::input().down) {
      current.grid.dragging = false;
    }
  }
  current.grid.scroll = std::clamp(current.grid.scroll, 0, maxScroll);

  // A hold only counts while the finger stays put: moving past the tap slop hands the
  // gesture to the scroll view. It also has to still be down now; a release that happened
  // between two frames never reached the hold threshold while the finger was down.
  if (current.grid.armed && !current.grid.longPressFired && current.grid.pressedCard >= 0
      && current.grid.dragDistance <= tapSlop
      && ui::input().down
      && nowSec - current.grid.pressStartSec >= kLongPressSeconds) {
    current.grid.longPressFired = true;
    result.heldCard = current.grid.pressedCard;
  }

  if (current.grid.armed) {
    if (ui::input().down) return result;
    current.grid.armed = false;
    const bool wasDrag = current.grid.dragDistance > tapSlop;
    const bool consumedByHold = current.grid.longPressFired;
    current.grid.pressedCard = -1;
    current.grid.longPressFired = false;
    current.grid.dragDistance = 0.0F;
    // A drag scrolled the list and a hold already acted on the card; neither is a tap.
    if (wasDrag || consumedByHold) return result;
  } else {
    return result;
  }
  if (!ui::input().released) return result;
  // The tap is resolved against the offset on screen at release, which is the one the user
  // was looking at when the finger came up.
  const int tapped = cardAtPoint(grid, ui::input().pointer, current.grid.scroll, recordCount);
  if (tapped < 0) return result;
  // The click was released this frame; consume the drag bookkeeping.
  current.grid.dragDistance = 0.0F;
  result.tappedCard = tapped;
  return result;
}

// ---------------------------------------------------------------------------
// Dialogs
// ---------------------------------------------------------------------------

void beginDialog(DialogState& dialog, DialogState::Kind kind, double nowSec) {
  ui::openModal("##library_dialog");
  dialog.kind = kind;
  dialog.openSec = nowSec;
  dialog.focusPending = true;
}

void closeDialog(DialogState& dialog) {
  ui::closeModal();
  dialog = {};
}

void drawDialog(AppContext& context, int pageCount) {
  ListState& current = state();
  DialogState& dialog = current.dialog;
  const float eased = ui::progress(dialog.openSec, static_cast<float>(kDialogEnterSeconds),
      ui::Interp::EaseOutCubic, context.nowSec);
  const char* title = nullptr;
  std::string message;
  std::array<const char*, 3> labels{};
  int buttonCount = 2;
  using Kind = DialogState::Kind;
  switch (dialog.kind) {
    case Kind::Search:
      title = "搜索曲名";
      labels = {"取消", "显示全部", "搜索"};
      buttonCount = 3;
      break;
    case Kind::PageJump:
      title = "跳转页号";
      labels = {"取消", "确定"};
      break;
    case Kind::ImportSource:
      title = "导入谱面";
      message = "选择要导入的来源";
      labels = {"压缩包", "散文件"};
      if (platform::FileDialog::supportsChartFolder()) {
        labels = {"压缩包", "文件夹", "散文件"};
        buttonCount = 3;
      }
      break;
    case Kind::DeleteConfirm:
      title = "确认删除";
      message = "确定要删除选中的 " + std::to_string(context.selectedIds.size()) + " 个谱面吗？";
      labels = {"取消", "删除"};
      break;
    case Kind::None: return;
  }

  ui::Dialog panel(title, 54.0F, eased);
  if (message.empty()) {
    const bool pageJump = dialog.kind == Kind::PageJump;
    panel.input("##library_dialog_input", 6.0F, 48.0F, dialog.buffer, sizeof(dialog.buffer),
        pageJump, dialog.focusPending, pageJump ? "输入页号" : "输入曲名");
    dialog.focusPending = false;
  } else {
    panel.label(0.0F, 54.0F, message, 17.0F, ui::argb(0xE6FFFFFFU));
  }

  int pressedButton = -1;
  for (int index = 0; index < buttonCount; ++index) {
    const bool primary = dialog.kind == Kind::ImportSource || index == buttonCount - 1;
    if (panel.action(labels[index], labels[index], index, buttonCount, primary)) {
      pressedButton = index;
    }
  }
  if (pressedButton < 0) {
    if (panel.dismissed()) closeDialog(dialog);
    return;
  }
  if (dialog.kind == Kind::ImportSource) {
    current.pendingImport = pressedButton == buttonCount - 1 ? 3 : pressedButton + 1;
  } else if (dialog.kind == Kind::Search && pressedButton > 0) {
    std::string query = pressedButton == 1 ? "" : dialog.buffer;
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.front()))) {
      query.erase(query.begin());
    }
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.back()))) {
      query.pop_back();
    }
    context.searchQuery = query;
    current.grid.scroll = 0;
    current.onlinePage = 0;
  } else if (dialog.kind == Kind::DeleteConfirm && pressedButton == 1) {
    const auto ids = context.selectedIds;
    context.library.remove(ids);
    context.selectedIds.clear();
    context.manageMode = false;
  } else if (dialog.kind == Kind::PageJump && pressedButton == 1) {
    const int target = std::atoi(dialog.buffer);
    current.onlinePage = std::clamp(target - 1, 0, std::max(0, pageCount - 1));
    current.grid.scroll = 0;
  }
  closeDialog(dialog);
}

} // namespace

// ---------------------------------------------------------------------------
// Screen entry point
// ---------------------------------------------------------------------------

void leaveLibraryScreen() {
  auto& current = state();
  const int scroll = current.grid.scroll;
  current.grid = GridState{};
  current.grid.scroll = scroll;
  current.dialog = DialogState{};
  current.pendingImport = 0;
}

int libraryScrollPosition() { return state().grid.scroll; }

void drawLibraryScreen(AppContext& context) {
  const ScreenMap map = ScreenMap::current();
  ListState& current = state();
  const double nowSec = context.nowSec;

  ui::Paint* drawList = ui::paint();
  ui::drawBackdrop(drawList, ui::Point(map.viewport.x, map.viewport.y), nowSec);

  context.libraryTab = std::clamp(context.libraryTab, 0, 2);
  if (context.libraryTab != current.tabs.to) {
    current.tabs.from = context.libraryTab;
    current.tabs.to = context.libraryTab;
    current.tabs.startSec = 0.0;
    current.grid = GridState{};
  }
  const bool localTab = context.libraryTab == 0;
  if (!localTab) {
    context.manageMode = false;
    context.selectedIds.clear();
  } else if (!context.manageMode) {
    context.selectedIds.clear();
  }

  const bool dialogOpen = current.dialog.kind != DialogState::Kind::None;
  const bool interactive = !dialogOpen;
  const GridGeometry grid = computeGrid(map);
  const int viewportWidth = static_cast<int>(std::lround(map.viewport.x));
  const int viewportHeight = static_cast<int>(std::lround(map.viewport.y));

  // Popups are opened from the action handlers at the end of the frame; the modal
  // stack needs a current window, so the request is serviced here at the start of the
  // next frame.
  // List panel.
  drawList->fillRect(ui::Point(static_cast<float>(grid.panelL), static_cast<float>(grid.panelT)),
      ui::Point(static_cast<float>(grid.panelR), static_cast<float>(grid.panelB)),
      ui::argb(kPanelFill));

  // Records shown by the current tab. The catalogue tabs have no network content in this
  // port and deliberately stay empty; their page controls still match the other tabs.
  // The warm-up scan never blocks this screen: until it has published the index the grid
  // draws an empty scanning state and the list appears on the frame it completes.
  const bool libraryReady = context.library.ready();
  auto& visible = current.visible;
  visible.clear();
  if (localTab && libraryReady) {
    const auto query = toLower(context.searchQuery);
    const auto& records = context.library.records();
    visible.reserve(records.size());
    for (const auto& record : records) {
      if (matchesSearch(record, query)) visible.push_back(&record);
    }
  }
  const int onlinePageCount = std::max(1,
      static_cast<int>((visible.size() + static_cast<std::size_t>(kOnlinePageSize) - 1)
          / static_cast<std::size_t>(kOnlinePageSize)));
  current.onlinePage = std::clamp(current.onlinePage, 0, onlinePageCount - 1);

  const int rows = localTab
      ? static_cast<int>((visible.size() + static_cast<std::size_t>(kGridColumns) - 1)
          / static_cast<std::size_t>(kGridColumns))
      : 0;
  if (!interactive) {
    // Keep the scroll inside the content while a dialog is up.
  }
  if (!localTab || libraryReady) clampScroll(grid, rows);
  int clickedCard = -1;
  int heldCard = -1;
  if (interactive && (!localTab || libraryReady)) {
    const GridInputResult input =
        updateGridInput(map, grid, rows, visible, nowSec, ui::pagePressOwned());
    clickedCard = input.tappedCard;
    heldCard = input.heldCard;
  }

  // Card grid, clipped to the scroll viewport.
  drawList->pushClip(ui::Point(static_cast<float>(grid.gridL), static_cast<float>(grid.gridT)),
      ui::Point(static_cast<float>(grid.gridR), static_cast<float>(grid.gridB)), true);
  if (localTab && !libraryReady) {
    const char* scanning = "正在扫描本地谱面...";
    const float textSize = map.px(16.0F);
    const ui::Point extent = ui::measureText(std::string_view(scanning), textSize);
    const ui::Point centre((grid.gridL + grid.gridR) * 0.5F, (grid.gridT + grid.gridB) * 0.5F);
    drawList->text({centre.x - extent.x * 0.5F, centre.y - extent.y * 0.5F}, textSize,
        ui::argb(ui::kTextSecondary), scanning);
  }
  for (std::size_t index = 0; index < visible.size(); ++index) {
    const int column = static_cast<int>(index) % kGridColumns;
    const int row = static_cast<int>(index) / kGridColumns;
    const int x0 = grid.cardLeft(column);
    const int x1 = grid.cardRight(column);
    const int y0 = grid.cardTop(row, current.grid.scroll);
    const int y1 = y0 + grid.cardHeight(column);
    if (y1 < grid.gridT || y0 > grid.gridB) continue;
    const auto selected = std::find(context.selectedIds.begin(), context.selectedIds.end(),
                                visible[index]->id)
        != context.selectedIds.end();
    drawChartCard(map, context, *visible[index], x0, y0, x1, y1, context.manageMode, selected,
        nowSec);
  }
  drawList->popClip();

  // Empty / loading state inside the panel. While the local index is still scanning the
  // placeholder above owns the panel; the empty-state label must not claim the library is
  // empty before the scan has published its result.
  if (!localTab || (libraryReady && visible.empty())) {
    const std::string stateText = localTab ? std::string("本地暂无谱面") : std::string("暂无谱面");
    const ui::Box stateBox = map.box(static_cast<float>(grid.panelL),
        static_cast<float>(grid.panelT + map.rpx(26.0F)),
        static_cast<float>(grid.panelR),
        static_cast<float>(grid.panelT + map.rpx(26.0F) + map.rpx(34.0F)));
    ui::TextStyle stateStyle = labelStyle(11.4F, true, ui::argb(kStateText),
        ui::HAlign::Center);
    ui::drawLabel(drawList, map.canvas, stateBox, stateText, stateStyle, nowSec);
  }

  // Manage-mode selection counter at the top centre of the screen.
  if (localTab && context.manageMode && !visible.empty()) {
    const int labelWidth = map.rpx(260.0F);
    const int labelHeight = map.rpx(22.0F);
    const int labelX = (viewportWidth - labelWidth) / 2;
    const int labelY = map.rpx(64.0F);
    const std::string text = "已选择 " + std::to_string(context.selectedIds.size()) + " / "
        + std::to_string(visible.size());
    ui::TextStyle style = labelStyle(8.2F, true, ui::argb(kStateText), ui::HAlign::Center);
    ui::drawLabel(drawList, map.canvas,
        map.box(static_cast<float>(labelX), static_cast<float>(labelY),
            static_cast<float>(labelX + labelWidth), static_cast<float>(labelY + labelHeight)),
        text, style, nowSec);
  }

  // Top bar: back plate, tab strip and search field. These stay visible but inert while a
  // dialog covers the screen.
  const bool backPressed = drawBackPlate(map, context, interactive);
  const int clickedTab = drawTabStrip(map, context, interactive);
  const bool searchPressed = drawSearchField(map, context, interactive);

  // Bottom-right action plates.
  bool importPressed = false;
  bool managePressed = false;
  bool deletePressed = false;
  bool selectAllPressed = false;
  bool cancelManagePressed = false;
  bool refreshPressed = false;
  bool pagePressed = false;
  if (localTab) {
    if (!context.manageMode) {
      managePressed = drawSidePlate(map, context, "##library_manage", "res/edit.png", 0, 58,
          false, 1, interactive);
      importPressed = drawSidePlate(map, context, "##library_import", "res/import.png", 0, 0,
          false, 1, interactive);
    } else {
      deletePressed = drawSidePlate(map, context, "##library_delete", "res/delete.png", 0, 116,
          false, 1, interactive);
      selectAllPressed = drawSidePlate(map, context, "##library_select_all", "res/all.png", 0,
          58, false, 1, interactive);
      cancelManagePressed = drawSidePlate(map, context, "##library_cancel", "res/cancel.png", 0,
          0, false, 1, interactive);
    }
  } else {
    refreshPressed = drawSidePlate(map, context, "##library_refresh", "res/refresh.png", 0, 8,
        true, 1, interactive);
    // Page navigation: next above the indicator, previous below it.
    (void)drawSidePlate(map, context, "##library_next", "res/next.png", 0, 58, false, 1,
        interactive);
    pagePressed = drawPagePlate(map, current.onlinePage, onlinePageCount, interactive);
    (void)drawSidePlate(map, context, "##library_last", "res/last.png", 0, 0, false, 1,
        interactive);
  }

  // Modal dialogs and the library import/delete confirmations.
  if (dialogOpen) {
    drawDialog(context, onlinePageCount);
  }


  // Actions are applied after the window closes so navigation does not disturb drawing.
  if (backPressed) {
    context.manageMode = false;
    context.selectedIds.clear();
    navigateTo(context, Screen::Home);
  } else if (clickedTab >= 0 && clickedTab != context.libraryTab
      && nowSec - current.lastTabSwitchSec >= kTabSwitchIntervalSeconds) {
    current.lastTabSwitchSec = nowSec;
    current.tabs.from = current.tabs.to;
    current.tabs.to = clickedTab;
    current.tabs.startSec = nowSec;
    current.grid = GridState{};
    context.libraryTab = clickedTab;
    context.manageMode = false;
    context.selectedIds.clear();
    if (clickedTab != 0) current.onlinePage = 0;
  } else if (searchPressed) {
    beginDialog(current.dialog, DialogState::Kind::Search, nowSec);
    std::snprintf(current.dialog.buffer, sizeof(current.dialog.buffer), "%s",
        context.searchQuery.c_str());
  } else if (pagePressed) {
    beginDialog(current.dialog, DialogState::Kind::PageJump, nowSec);
    std::snprintf(current.dialog.buffer, sizeof(current.dialog.buffer), "%d",
        current.onlinePage + 1);
  } else if (managePressed) {
    context.manageMode = true;
    context.selectedIds.clear();
  } else if (importPressed) {
    beginDialog(current.dialog, DialogState::Kind::ImportSource, nowSec);
  } else if (deletePressed) {
    if (context.selectedIds.empty()) {
      notify(context, "未选择谱面");
    } else {
      beginDialog(current.dialog, DialogState::Kind::DeleteConfirm, nowSec);
    }
  } else if (selectAllPressed) {
    if (context.selectedIds.size() >= visible.size()) {
      context.selectedIds.clear();
    } else {
      context.selectedIds.clear();
      for (const ChartRecord* record : visible) context.selectedIds.push_back(record->id);
    }
  } else if (cancelManagePressed) {
    context.manageMode = false;
    context.selectedIds.clear();
  } else if (refreshPressed) {
    notify(context, "在线谱面暂不可用");
  } else if (heldCard >= 0 && heldCard < static_cast<int>(visible.size())) {
    // Holding a card is a second way into manage mode. Unlike the plate it keeps whatever
    // was already selected once the mode is on, so a hold while managing only adds to the
    // selection instead of starting it over.
    if (!context.manageMode) {
      context.manageMode = true;
      context.selectedIds.clear();
    }
    const std::string& heldId = visible[static_cast<std::size_t>(heldCard)]->id;
    if (std::find(context.selectedIds.begin(), context.selectedIds.end(), heldId)
        == context.selectedIds.end()) {
      context.selectedIds.push_back(heldId);
    }
  } else if (clickedCard >= 0 && clickedCard < static_cast<int>(visible.size())) {
    const ChartRecord& record = *visible[static_cast<std::size_t>(clickedCard)];
    if (context.manageMode) {
      const auto iterator = std::find(context.selectedIds.begin(), context.selectedIds.end(),
          record.id);
      if (iterator == context.selectedIds.end()) {
        context.selectedIds.push_back(record.id);
      } else {
        context.selectedIds.erase(iterator);
      }
    } else {
      openChartDetail(context, record.id);
    }
  }

  // Import actions run after the frame so the platform picker can block and the resulting
  // navigation happens outside the draw list.
  if (current.pendingImport != 0) {
    const int action = current.pendingImport;
    current.pendingImport = 0;
    switch (action) {
      case 1: (void)importChartPackageFromDialog(context); break;
      case 2: (void)importChartFolderFromDialog(context); break;
      case 3: (void)importChartFilesFromDialog(context); break;
      default: break;
    }
  }
}

} // namespace rechigros::app
