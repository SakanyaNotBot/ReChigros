#pragma once

#include <cstdint>
#include <string_view>

namespace rechigros::game {

enum class RpeDialect : std::uint8_t { Auto, Legacy, Next };

struct RpeFormatInfo {
  bool isRpe{};
  bool ambiguous{};
  bool hasNextFeatures{};
  bool hasAttachUi{};
  bool hasRootEffects{};
  int version{};

  [[nodiscard]] RpeDialect resolve(RpeDialect requested = RpeDialect::Auto) const noexcept {
    if (!isRpe) return RpeDialect::Auto;
    if (hasNextFeatures) return RpeDialect::Next;
    return requested == RpeDialect::Next ? RpeDialect::Next : RpeDialect::Legacy;
  }
};

[[nodiscard]] inline RpeDialect rpeDialectFromName(std::string_view name) noexcept {
  if (name == "legacy" || name == "legacy17") return RpeDialect::Legacy;
  if (name == "next") return RpeDialect::Next;
  return RpeDialect::Auto;
}

[[nodiscard]] inline const char* rpeDialectName(RpeDialect dialect) noexcept {
  switch (dialect) {
    case RpeDialect::Legacy: return "legacy";
    case RpeDialect::Next: return "next";
    default: return "auto";
  }
}

} // namespace rechigros::game
