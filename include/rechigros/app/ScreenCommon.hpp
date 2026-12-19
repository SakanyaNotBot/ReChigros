#pragma once

#include "rechigros/app/AppContext.hpp"

#include "rechigros/app/Ui.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace rechigros::app {

struct ScreenSize {
  float width{};
  float height{};
};

[[nodiscard]] ScreenSize viewportSize();
// Uniform scale for the 731x415 design space; clamped so tiny and huge windows
// both stay usable.
[[nodiscard]] float layoutScale();
[[nodiscard]] ui::Point designPosition(ui::Point size, float scale, float x, float y);

// Texture for an asset stored below `assets/`, e.g. "res/start.png".
[[nodiscard]] std::uint64_t whiteIconTexture(const char* relativePath);
[[nodiscard]] std::uint64_t assetTexture(AppContext& context, const std::string& relativePath,
    int maxSize = 0);
[[nodiscard]] std::uint64_t coverTexture(AppContext& context, const ChartRecord& record,
    int maxSize);
// A visible backdrop can use completed pixels of the same artwork while its larger image loads.
[[nodiscard]] std::uint64_t coverBackdropTexture(AppContext& context, const ChartRecord& record);
[[nodiscard]] const char* gradeAssetName(int gradeIndex);
[[nodiscard]] ui::Color gradeColor(int gradeIndex);
void drawGradeImage(AppContext& context, ui::Paint* drawList, ui::Point center, float size,
    int gradeIndex, float alpha = 1.0F);

void drawTextRight(ui::Paint* drawList, ui::Point rightCenter, float size, ui::Color color,
    const char* text);
void drawTextLeftCentered(ui::Paint* drawList, ui::Point leftCenter, float size, ui::Color color,
    const char* text);
[[nodiscard]] std::string formatPlayTime(double seconds);

// Directory of the selected skin, or an empty path when nothing is selected or the stored
// identifier does not name an installed directory. The identifier doubles as the skin's
// display name and is kept in UTF-8, so it is converted to the native path form explicitly
// instead of being handed to the path type as a narrow string: on Windows that conversion
// goes through the ANSI code page and throws for a name the code page cannot represent.
[[nodiscard]] std::filesystem::path installedSkinDirectory(const AppContext& context);

// Draws the standard top-left back control and reports a click.
bool backButton(AppContext& context, const char* id, float scale);

} // namespace rechigros::app
