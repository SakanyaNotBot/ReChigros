#include "rechigros/game/RpeAnimationCurve.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace rechigros::game {
namespace {

constexpr int kMaxNodes = 256;
constexpr double kMaxAbsY = 10000.0;

double cubic(const double p[4], double t) noexcept {
  return ((p[3] * t + p[2]) * t + p[1]) * t + p[0];
}

// Bezier control points -> power-basis coefficients for t^0..t^3.
void polynomial(const double p[4], double out[4]) noexcept {
  out[0] = p[0];
  out[1] = 3.0 * (p[1] - p[0]);
  out[2] = 3.0 * (p[0] - 2.0 * p[1] + p[2]);
  out[3] = -p[0] + 3.0 * p[1] - 3.0 * p[2] + p[3];
}

bool finiteNumber(const nlohmann::json& value) {
  return value.is_number() && std::isfinite(value.get<double>());
}

struct Node {
  double x{}, y{};
  std::string mode{"corner"};
  bool hasIn{}, hasOut{};
  double in[2]{}, out[2]{};
};

bool readNodes(const nlohmann::json& curve, std::vector<Node>& nodes) {
  if (!curve.is_object()) return false;
  const auto version = curve.find("version");
  if (version == curve.end() || !version->is_number() || version->get<double>() != 1.0) return false;
  const auto nodesJson = curve.find("nodes");
  if (nodesJson == curve.end() || !nodesJson->is_array()) return false;
  const auto& list = *nodesJson;
  if (list.size() < 2 || list.size() > kMaxNodes) return false;
  nodes.reserve(list.size());
  for (const auto& item : list) {
    if (!item.is_object()) return false;
    Node node;
    const auto x = item.find("x");
    const auto y = item.find("y");
    if (x == item.end() || y == item.end() || !finiteNumber(*x) || !finiteNumber(*y)) return false;
    node.x = x->get<double>();
    node.y = y->get<double>();
    if (std::abs(node.y) > kMaxAbsY) return false;
    const auto mode = item.find("mode");
    if (mode != item.end() && mode->is_string()) node.mode = mode->get<std::string>();
    if (node.mode != "auto" && node.mode != "smooth" && node.mode != "corner"
        && node.mode != "linear" && node.mode != "hold") return false;
    const auto readHandle = [&item](const char* key, bool& present, double handle[2]) {
      const auto it = item.find(key);
      if (it == item.end() || it->is_null()) return true;
      if (!it->is_array() || it->size() != 2) return false;
      if (!finiteNumber((*it)[0]) || !finiteNumber((*it)[1])) return false;
      handle[0] = (*it)[0].get<double>();
      handle[1] = (*it)[1].get<double>();
      if (std::abs(handle[1]) > kMaxAbsY) return false;
      present = true;
      return true;
    };
    if (!readHandle("in", node.hasIn, node.in)) return false;
    if (!readHandle("out", node.hasOut, node.out)) return false;
    nodes.push_back(std::move(node));
  }
  if (nodes.front().x != 0.0 || nodes.front().y != 0.0) return false;
  if (nodes.back().x != 1.0 || nodes.back().y != 1.0) return false;
  for (std::size_t i = 1; i < nodes.size(); ++i) {
    if (nodes[i].x <= nodes[i - 1].x) return false;
  }
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const double prevX = i > 0 ? nodes[i - 1].x : nodes[i].x;
    const double nextX = i + 1 < nodes.size() ? nodes[i + 1].x : nodes[i].x;
    if (nodes[i].hasIn && (nodes[i].in[0] < prevX || nodes[i].in[0] > nodes[i].x)) return false;
    if (nodes[i].hasOut && (nodes[i].out[0] < nodes[i].x || nodes[i].out[0] > nextX)) return false;
  }
  return true;
}

void handle(const std::vector<Node>& nodes, std::size_t index, bool outgoing,
    double dx, double result[2]) {
  const Node& node = nodes[index];
  if (node.mode != "auto") {
    if (outgoing && node.hasOut) { result[0] = node.out[0]; result[1] = node.out[1]; return; }
    if (!outgoing && node.hasIn) { result[0] = node.in[0]; result[1] = node.in[1]; return; }
  }
  const Node& before = nodes[index > 0 ? index - 1 : 0];
  const Node& after = nodes[index + 1 < nodes.size() ? index + 1 : nodes.size() - 1];
  const double slope = (after.y - before.y) / (after.x - before.x);
  const double delta = outgoing ? dx / 3.0 : -dx / 3.0;
  result[0] = node.x + delta;
  result[1] = node.y + delta * slope;
}

struct CacheEntry {
  nlohmann::json nodes; // kept for collision-safe equality on a hash hit
  std::shared_ptr<const RpeAnimationCurve> curve;
};

std::mutex cacheMutex;
std::unordered_map<std::size_t, CacheEntry> cache;

} // namespace

double RpeAnimationCurve::primitive(const Segment& segment, double t) const noexcept {
  double sum = 0.0;
  double power = t;
  for (int k = 1; k <= 6; ++k) {
    sum += segment.ip[k] * power;
    power *= t;
  }
  return sum;
}

double RpeAnimationCurve::parameter(const Segment& segment, double x) const noexcept {
  // Forty halvings resolve t to ~1e-12, keeping the worst-case |y| error below 1e-7
  // even for legal curves whose handles reach |y| = 10000.
  double a = 0.0, b = 1.0;
  for (int i = 0; i < 40; ++i) {
    const double m = (a + b) * 0.5;
    if (cubic(segment.xp, m) < x) a = m; else b = m;
  }
  return (a + b) * 0.5;
}

std::size_t RpeAnimationCurve::indexAt(double x) const noexcept {
  std::size_t low = 0, high = segments_.size() - 1;
  while (low < high) {
    const std::size_t mid = (low + high) / 2;
    if (x >= segments_[mid].x1) low = mid + 1; else high = mid;
  }
  return low;
}

double RpeAnimationCurve::value(double x) const noexcept {
  if (!(x > 0.0)) return 0.0;
  if (x >= 1.0) return 1.0;
  const std::size_t index = indexAt(x);
  const Segment& segment = segments_[index];
  if (x == segment.x0) return segment.y0;
  return cubic(segment.yp, parameter(segment, x));
}

double RpeAnimationCurve::cumulative(double x) const noexcept {
  if (!(x > 0.0)) return 0.0;
  if (x >= 1.0) return total_;
  const std::size_t index = indexAt(x);
  const Segment& segment = segments_[index];
  const double t = x <= segment.x0 ? 0.0 : (x >= segment.x1 ? 1.0 : parameter(segment, x));
  return prefix_[index] + primitive(segment, t);
}

double RpeAnimationCurve::integral(double a, double b) const noexcept {
  return cumulative(b) - cumulative(a);
}

std::shared_ptr<const RpeAnimationCurve> RpeAnimationCurve::compile(const nlohmann::json& curve) {
  if (!curve.is_object()) return nullptr;
  const auto version = curve.find("version");
  if (version == curve.end() || !version->is_number() || version->get<double>() != 1.0) return nullptr;
  const auto nodesJson = curve.find("nodes");
  if (nodesJson == curve.end() || !nodesJson->is_array()) return nullptr;
  if (nodesJson->size() < 2 || nodesJson->size() > kMaxNodes) return nullptr;

  // A hash hit returns the shared compiled curve without re-validating nodes or
  // rebuilding any segment; the stored payload equality guards against hash collisions.
  const std::size_t key = std::hash<nlohmann::json>{}(*nodesJson);
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    const auto found = cache.find(key);
    if (found != cache.end() && found->second.nodes == *nodesJson) return found->second.curve;
  }

  std::vector<Node> nodes;
  if (!readNodes(curve, nodes)) return nullptr;
  auto result = std::shared_ptr<RpeAnimationCurve>(new RpeAnimationCurve());
  auto& segments = result->segments_;
  segments.resize(nodes.size() - 1);
  for (std::size_t i = 0; i + 1 < nodes.size(); ++i) {
    const Node& a = nodes[i];
    const Node& b = nodes[i + 1];
    const double dx = b.x - a.x;
    double xs[4], ys[4];
    bool hold = false;
    if (a.mode == "hold") {
      xs[0] = a.x; xs[1] = a.x; xs[2] = b.x; xs[3] = b.x;
      ys[0] = a.y; ys[1] = a.y; ys[2] = a.y; ys[3] = a.y;
      hold = true;
    } else if (a.mode == "linear") {
      xs[0] = a.x; xs[1] = a.x + dx / 3.0; xs[2] = b.x - dx / 3.0; xs[3] = b.x;
      ys[0] = a.y; ys[1] = a.y + (b.y - a.y) / 3.0; ys[2] = b.y - (b.y - a.y) / 3.0; ys[3] = b.y;
    } else {
      double h1[2], h2[2];
      handle(nodes, i, true, dx, h1);
      handle(nodes, i + 1, false, dx, h2);
      xs[0] = a.x; xs[1] = h1[0]; xs[2] = h2[0]; xs[3] = b.x;
      ys[0] = a.y; ys[1] = h1[1]; ys[2] = h2[1]; ys[3] = b.y;
    }
    Segment& segment = segments[i];
    segment.x0 = xs[0];
    segment.x1 = xs[3];
    segment.y0 = ys[0];
    segment.hold = hold;
    polynomial(xs, segment.xp);
    polynomial(ys, segment.yp);
    for (int ii = 0; ii < 4; ++ii) {
      for (int j = 1; j < 4; ++j) {
        segment.ip[ii + j] += segment.yp[ii] * j * segment.xp[j] / (ii + j);
      }
    }
  }
  auto& prefix = result->prefix_;
  prefix.assign(segments.size() + 1, 0.0);
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const Segment& segment = segments[i];
    double full = 0.0;
    for (int k = 1; k <= 6; ++k) full += segment.ip[k];
    prefix[i + 1] = prefix[i] + full;
  }
  result->total_ = prefix.back();

  std::shared_ptr<const RpeAnimationCurve> compiled = result;
  std::lock_guard<std::mutex> lock(cacheMutex);
  const auto found = cache.find(key);
  if (found != cache.end() && found->second.nodes == *nodesJson) return found->second.curve;
  if (cache.size() >= 256) cache.erase(cache.begin());
  cache.emplace(key, CacheEntry{*nodesJson, compiled});
  return compiled;
}

} // namespace rechigros::game
