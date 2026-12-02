#pragma once

#include <nlohmann/json.hpp>

#include <memory>
#include <vector>

namespace rechigros::game {

// A time-monotone piecewise cubic animation curve. Nodes carry absolute handles and
// one of the modes auto/smooth/corner/linear/hold; the compiled form stores per-segment
// polynomial coefficients and an exact integral so playback never re-parses JSON.
class RpeAnimationCurve final {
public:
  // Compiles and caches a curve by its node payload. Returns nullptr when the payload
  // fails validation, letting the caller fall back to the standard easing fields.
  static std::shared_ptr<const RpeAnimationCurve> compile(const nlohmann::json& curve);

  [[nodiscard]] double value(double x) const noexcept;
  // Exact integral of y dx over [a, b], both clamped to the unit domain.
  [[nodiscard]] double integral(double a, double b) const noexcept;

private:
  struct Segment {
    double x0{}, x1{}, y0{};
    double xp[4]{}; // cubic x(t) coefficients, t^0..t^3
    double yp[4]{}; // cubic y(t) coefficients, t^0..t^3
    double ip[7]{}; // integral primitive coefficients, t^1..t^6
    bool hold{};
  };

  [[nodiscard]] double primitive(const Segment& segment, double t) const noexcept;
  [[nodiscard]] double parameter(const Segment& segment, double x) const noexcept;
  [[nodiscard]] std::size_t indexAt(double x) const noexcept;
  [[nodiscard]] double cumulative(double x) const noexcept;

  std::vector<Segment> segments_;
  std::vector<double> prefix_;
  double total_{};
};

} // namespace rechigros::game
