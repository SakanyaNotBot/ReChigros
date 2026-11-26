#pragma once

#include "rechigros/game/Chart.hpp"
#include "rechigros/game/RpeCompatibility.hpp"

#include <filesystem>
#include <string_view>

namespace rechigros::chart {
class RpeChartParser final {
public:
  static game::Chart parse(const std::filesystem::path& path);
  static game::Chart parseFile(const std::filesystem::path& path, game::RpeDialect dialect);
  static game::Chart parse(std::string_view text,
      const std::filesystem::path& baseDirectory = {},
      game::RpeDialect dialect = game::RpeDialect::Auto);
  static game::Chart parse(std::string_view text, const std::filesystem::path& baseDirectory,
      game::RpeDialect dialect, const game::RpeFormatInfo& inspected);

  [[nodiscard]] static game::RpeFormatInfo inspect(std::string_view text);
  static void inspectSidecar(game::RpeFormatInfo& info, std::string_view text);
  [[nodiscard]] static game::RpeFormatInfo inspectFile(const std::filesystem::path& path,
      const std::filesystem::path& packRoot = {});
};
}
