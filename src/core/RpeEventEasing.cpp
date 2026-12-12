#include "rechigros/game/RpeEventEasing.hpp"

#include "rechigros/game/Easing.hpp"
#include "rechigros/game/RpeAnimationCurve.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace rechigros::game {
namespace {

const nlohmann::json* field(const nlohmann::json& object, const char* key) {
  if (!object.is_object()) return nullptr;
  const auto found = object.find(key);
  if (found == object.end() || found->is_null()) return nullptr;
  return &*found;
}

double number(const nlohmann::json& object, const char* key, double fallback) {
  const auto* value = field(object, key);
  if (value == nullptr) return fallback;
  if (value->is_number()) return value->get<double>();
  if (value->is_boolean()) return value->get<bool>() ? 1.0 : 0.0;
  return fallback;
}

int integer(const nlohmann::json& object, const char* key, int fallback) {
  const auto* value = field(object, key);
  if (value == nullptr || !value->is_number()) return fallback;
  const double result = value->get<double>();
  if (!std::isfinite(result)) return fallback;
  return static_cast<int>(result);
}

bool boolean(const nlohmann::json& object, const char* key, bool fallback) {
  const auto* value = field(object, key);
  if (value == nullptr) return fallback;
  if (value->is_boolean()) return value->get<bool>();
  if (value->is_number()) return value->get<double>() != 0.0;
  return fallback;
}

// Validates the curve and cropped domain of a present customEasing object.
void validateCurveAndDomain(const nlohmann::json& custom,
    std::shared_ptr<const RpeAnimationCurve>& curve, double& left, double& right) {
  const auto* curveNode = field(custom, "curve");
  if (curveNode == nullptr) throw std::invalid_argument("customEasing.curve is required");
  curve = RpeAnimationCurve::compile(*curveNode);
  if (curve == nullptr) throw std::invalid_argument("customEasing.curve is invalid");
  left = 0.0;
  right = 1.0;
  const auto* domain = field(custom, "domain");
  if (domain == nullptr) return;
  if (!domain->is_array() || domain->size() != 2
      || !(*domain)[0].is_number() || !(*domain)[1].is_number()) {
    throw std::invalid_argument("customEasing.domain must be two numbers");
  }
  const double a = (*domain)[0].get<double>();
  const double b = (*domain)[1].get<double>();
  if (!std::isfinite(a) || !std::isfinite(b) || a < 0.0 || b > 1.0 || a >= b) {
    throw std::invalid_argument("customEasing.domain must satisfy 0 <= left < right <= 1");
  }
  left = a;
  right = b;
}

RpeCustomSourceKind sourceKind(const nlohmann::json& value) {
  if (value.is_string()) return RpeCustomSourceKind::String;
  if (value.is_boolean()) return RpeCustomSourceKind::Boolean;
  if (value.is_number()) {
    if (!std::isfinite(value.get<double>())) {
      throw std::invalid_argument("customEasing source numbers must be finite");
    }
    return RpeCustomSourceKind::Scalar;
  }
  if (value.is_array()) {
    for (const auto& component : value) {
      if (!component.is_number() || !std::isfinite(component.get<double>())) {
        throw std::invalid_argument("customEasing source arrays must hold finite numbers");
      }
    }
    return RpeCustomSourceKind::Vector;
  }
  throw std::invalid_argument("customEasing source must be a number, boolean, string or number array");
}

} // namespace

void parseRpeCustomCurve(EasingSpec& target, const nlohmann::json& source) {
  const auto* custom = field(source, "customEasing");
  if (custom == nullptr) return;
  if (!custom->is_object()) throw std::invalid_argument("customEasing must be an object");
  std::shared_ptr<const RpeAnimationCurve> curve;
  double left = 0.0;
  double right = 1.0;
  validateCurveAndDomain(*custom, curve, left, right);
  target.customCurve = std::move(curve);
  target.customDomainLeft = left;
  target.customDomainRight = right;
}

void parseRpeEasing(EasingSpec& target, const nlohmann::json& source, bool oneBasedType) {
  const int easingType = std::max(0, integer(source, "easingType", 1));
  target.type = oneBasedType ? easingType : std::max(0, easingType - 1);
  target.left = static_cast<float>(number(source, "easingLeft", 0.0));
  target.right = static_cast<float>(number(source, "easingRight", 1.0));
  target.bezier = boolean(source, "bezier", false);
  target.bezierPoints = {0.0F, 0.0F, 1.0F, 1.0F};
  const auto* points = field(source, "bezierPoints");
  if (points != nullptr && points->is_array() && points->size() >= 4) {
    for (std::size_t i = 0; i < 4; ++i) {
      if ((*points)[i].is_number()) target.bezierPoints[i] = (*points)[i].get<float>();
    }
  }
  if (target.bezier) {
    target.bezierLut = Easing::buildBezierLut(target.bezierPoints[0], target.bezierPoints[1],
        target.bezierPoints[2], target.bezierPoints[3]);
  }
  parseRpeCustomCurve(target, source);
}

RpeCustomSource rpeCustomSource(const nlohmann::json& event) {
  const auto* custom = field(event, "customEasing");
  if (custom == nullptr || !custom->is_object()) return {};
  const auto* startValue = field(*custom, "sourceStart");
  const auto* endValue = field(*custom, "sourceEnd");
  if ((startValue == nullptr) != (endValue == nullptr)) {
    throw std::invalid_argument("customEasing.sourceStart and sourceEnd must be paired");
  }
  if (startValue == nullptr) return {};
  const RpeCustomSourceKind kind = sourceKind(*startValue);
  if (sourceKind(*endValue) != kind) {
    throw std::invalid_argument("customEasing.sourceStart and sourceEnd must share a type");
  }
  RpeCustomSource result;
  result.kind = kind;
  result.start = startValue;
  result.end = endValue;
  if (kind == RpeCustomSourceKind::Vector) {
    if (startValue->size() != endValue->size()) {
      throw std::invalid_argument("customEasing source arrays must have equal length");
    }
    result.size = startValue->size();
  }
  return result;
}

bool rpeCustomScalar(const nlohmann::json& event, double& start, double& end) {
  const auto source = rpeCustomSource(event);
  if (!source) return false;
  if (source.kind != RpeCustomSourceKind::Scalar) {
    throw std::invalid_argument("customEasing source must be a number for a scalar track");
  }
  start = source.start->get<double>();
  end = source.end->get<double>();
  return true;
}

bool rpeCustomVector(const nlohmann::json& event, std::size_t count,
    std::array<double, 4>& start, std::array<double, 4>& end) {
  const auto source = rpeCustomSource(event);
  if (!source) return false;
  if (source.kind != RpeCustomSourceKind::Vector) {
    throw std::invalid_argument("customEasing source must be an array for a vector track");
  }
  if (count > 4 || source.size != count) {
    throw std::invalid_argument("customEasing source array length does not match the track");
  }
  for (std::size_t index = 0; index < count; ++index) {
    start[index] = (*source.start)[index].get<double>();
    end[index] = (*source.end)[index].get<double>();
  }
  return true;
}

bool rpeCustomString(const nlohmann::json& event, std::string& start, std::string& end) {
  const auto source = rpeCustomSource(event);
  if (!source) return false;
  if (source.kind != RpeCustomSourceKind::String) {
    throw std::invalid_argument("customEasing source must be a string for a text track");
  }
  start = source.start->get<std::string>();
  end = source.end->get<std::string>();
  return true;
}

} // namespace rechigros::game
