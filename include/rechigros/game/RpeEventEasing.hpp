#pragma once

#include "rechigros/game/Event.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <string>

namespace rechigros::game {

// Fills the easing payload of an RPE event from JSON with optional-safe reads.
// Standard tracks store a zero-based tween index; speed tracks keep the authored
// one-based index. A valid customEasing curve is compiled and takes priority over
// the standard and Bezier fields at evaluation time. A present-but-malformed
// customEasing throws std::invalid_argument.
void parseRpeEasing(EasingSpec& target, const nlohmann::json& source, bool oneBasedType = false);

// Compiles only the customEasing curve/domain of an event, leaving standard fields intact.
// Validates the curve and domain; throws std::invalid_argument on a malformed payload.
void parseRpeCustomCurve(EasingSpec& target, const nlohmann::json& source);

// Shape of a customEasing source override. Absent means the event keeps its authored
// endpoints; the remaining kinds mirror the JSON value shape of sourceStart/sourceEnd.
enum class RpeCustomSourceKind { Absent, Scalar, Vector, String, Boolean };

// Borrowed view of customEasing.sourceStart/sourceEnd. The pointers reference the event
// JSON and stay valid only while it lives; reading the view copies nothing. Validation
// covers the source pair only (pairing, matching kind, equal vector length, finite
// numbers); curve and domain validity belong to parseRpeCustomCurve.
struct RpeCustomSource {
  RpeCustomSourceKind kind{RpeCustomSourceKind::Absent};
  const nlohmann::json* start{nullptr};
  const nlohmann::json* end{nullptr};
  std::size_t size{0}; // component count when kind is Vector
  explicit operator bool() const noexcept { return kind != RpeCustomSourceKind::Absent; }
};

// Reads the source override pair. Returns Absent when customEasing carries no source
// override; throws std::invalid_argument when the pair is malformed.
RpeCustomSource rpeCustomSource(const nlohmann::json& event);

// Typed source readers. Each returns false when there is no override and otherwise
// writes the raw authored-unit endpoints; a kind mismatch throws std::invalid_argument.
// Unit conversion (speed /4.5, alpha normalization, color /255, move /stage) is the
// caller's responsibility and happens after the override.
bool rpeCustomScalar(const nlohmann::json& event, double& start, double& end);
bool rpeCustomVector(const nlohmann::json& event, std::size_t count,
    std::array<double, 4>& start, std::array<double, 4>& end);
bool rpeCustomString(const nlohmann::json& event, std::string& start, std::string& end);

} // namespace rechigros::game
