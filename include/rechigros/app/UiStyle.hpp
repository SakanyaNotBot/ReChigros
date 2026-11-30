#pragma once

#include "rechigros/app/Ui.hpp"

#include <cstdint>

// Small drawing helpers shared by every screen. The application style is a dark
// backdrop with slightly tilted translucent panels, following the reference
// layout proportions without copying any platform-specific view code.
namespace rechigros::app::ui {

constexpr float kSkewRatio = 0.2679492F; // tan(15 degrees)

[[nodiscard]] inline ui::Color rgba(std::uint32_t value) {
  // Colours are written as 0xAARRGGBB, the layout the reference design tokens use.
  return ui::color(static_cast<int>((value >> 16) & 0xFFU), static_cast<int>((value >> 8) & 0xFFU),
      static_cast<int>(value & 0xFFU), static_cast<int>((value >> 24) & 0xFFU));
}

inline void drawLine(ui::Paint* output, ui::Point from, ui::Point to, ui::Color tint,
    float thickness = 1.0F) { output->line(from, to, tint, thickness); }
inline void drawPolyline(ui::Paint* output, const ui::Point* points, int count, ui::Color tint,
    bool closed, float thickness) { output->polyline(points, count, tint, thickness, closed); }
inline void drawPathStroke(ui::Paint* output, ui::Color tint, float thickness,
    bool closed = false) { output->strokePath(tint, thickness, closed); }
inline void drawRect(ui::Paint* output, ui::Point minimum, ui::Point maximum, ui::Color tint,
    float radius = 0.0F, float thickness = 1.0F) { output->strokeRect(minimum, maximum, tint, radius, thickness); }

// Full-window animated backdrop: three slowly rotating triangle grids. This is
// the fallback used when the GPU backdrop module is unavailable.
void drawBackdrop(ui::Paint* drawList, ui::Point size, double timeSec);

// Suppresses the CPU backdrop fallback while the GPU backdrop is drawing, so
// the shader output is not painted over.
void setBackdropSuppressed(bool suppressed);

// Draws one parallelogram panel. `skew` is the horizontal offset between the top
// and bottom edge; set `straightLeft`/`straightRight` to keep that edge vertical.
void drawPanel(ui::Paint* drawList, ui::Point topLeft, ui::Point bottomRight, float skew, ui::Color fill,
    ui::Color border, float borderWidth, bool straightLeft = false, bool straightRight = false);

// Text helpers working directly on a draw list, so layout can mix widgets and
// custom drawing without fighting a layout cursor.
void drawText(ui::Paint* drawList, ui::Point position, float size, ui::Color color, const char* text);
void drawTextCentered(ui::Paint* drawList, ui::Point center, float size, ui::Color color,
    const char* text);
[[nodiscard]] ui::Point measureText(const char* text, float size);

// Invisible hit area with a drawn tilted panel and centered label. Returns true
// on a release inside the panel.
bool skewButton(const char* id, const char* label, ui::Point topLeft, ui::Point size, float textSize,
    float skew = -1.0F, ui::Color fill = ui::color(34, 42, 53, 154), ui::Color border = ui::color(255, 255, 255, 150),
    bool straightLeft = false, bool straightRight = false, bool accentEdge = false);

// Square icon button that draws `texture` centered inside a tilted panel.
bool iconButton(const char* id, std::uint64_t texture, ui::Point topLeft, ui::Point size,
    const char* tooltip = nullptr, bool straightLeft = false, bool straightRight = false,
    bool accentEdge = false);

// Colour constants shared by the screens. The values mirror the interface palette so every
// surface, border and text tone matches the artwork it sits on.
constexpr std::uint32_t kTextPrimary = 0xFFF3F7FBU;
constexpr std::uint32_t kTextSecondary = 0xFFA9B4C2U;
constexpr std::uint32_t kTextMuted = 0xFF758294U;
constexpr std::uint32_t kPanelFill = 0xE61B222DU;
constexpr std::uint32_t kPanelFillHigh = 0xF0232B38U;
constexpr std::uint32_t kPanelPressed = 0xFF303B49U;
constexpr std::uint32_t kPanelBorder = 0xFF2F3B4AU;
constexpr std::uint32_t kPanelBorderStrong = 0xFF4A5A6EU;
constexpr std::uint32_t kAccent = 0xFF56D6C9U;
constexpr std::uint32_t kAccentAlt = 0xFF86A7C7U;
constexpr std::uint32_t kDanger = 0xFFFF6B7AU;
constexpr std::uint32_t kTopBar = 0xF00F141BU;
constexpr std::uint32_t kChip = 0xFF1F2A35U;
constexpr std::uint32_t kGradePerfect = 0xFFFEFFA9U;
constexpr std::uint32_t kGradeCombo = 0xFFA2EEFFU;
// Tab strip: a dark track with a bright plate behind the selected slice.
constexpr std::uint32_t kTabTrack = 0xB205070BU;
constexpr std::uint32_t kTabSelectedPlate = 0xFFE8EAEEU;
// Corner control plates and their bright leading edge.
constexpr std::uint32_t kIconButtonFill = 0x8610171DU;
constexpr std::uint32_t kIconButtonFillHover = 0xB2161F27U;
constexpr std::uint32_t kCornerEdge = 0xFFFFFFFFU;
// List surfaces: the scroll panel and the translucent chart card.
constexpr std::uint32_t kListPanel = 0x7B070A10U;
constexpr std::uint32_t kCardFill = 0xB2171A20U;
constexpr std::uint32_t kCardBorder = 0x6FFFFFFFU;
constexpr std::uint32_t kCoverShade = 0x85000000U;
// Settings backdrop plate and muted section heading.
constexpr std::uint32_t kSettingsBackdrop = 0x70505559U;
constexpr std::uint32_t kSectionHeading = 0xAFFFFFFFU;
// Detail screen scrims.
constexpr std::uint32_t kDetailCoverShade = 0x88000000U;
constexpr std::uint32_t kDetailTitlePanel = 0xB8000000U;
constexpr std::uint32_t kDetailInfoPanel = 0x7A000000U;

} // namespace rechigros::app::ui
