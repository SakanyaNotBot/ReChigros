#include "rechigros/render/fx/RpeNoisePass.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string_view>

namespace rechigros::render::fx {
namespace {

using Ordered = nlohmann::ordered_json;

std::string number(double value) {
  if (!std::isfinite(value)) return "null";
  if (value == 0.0) return "0";
  // The bundled JSON writer is locale independent on all deployment targets. An integral
  // double has no trailing .0 in the JavaScript serialization used by the fingerprint.
  std::string text = Ordered(value).dump();
  if (text.ends_with(".0")) text.resize(text.size() - 2);
  const auto exponentAt = text.find_first_of("eE");
  if (exponentAt == std::string::npos) return text;
  const int exponent = std::stoi(text.substr(exponentAt + 1));
  const bool negative = text.front() == '-';
  std::string digits = text.substr(negative ? 1 : 0, exponentAt - (negative ? 1 : 0));
  const auto dot = digits.find('.');
  const int decimal = static_cast<int>(dot == std::string::npos ? digits.size() : dot) + exponent;
  if (dot != std::string::npos) digits.erase(dot, 1);
  if (std::abs(value) >= 1e-6 && std::abs(value) < 1e21) {
    if (decimal <= 0) digits = "0." + std::string(static_cast<std::size_t>(-decimal), '0') + digits;
    else if (static_cast<std::size_t>(decimal) >= digits.size()) digits.append(decimal - digits.size(), '0');
    else digits.insert(static_cast<std::size_t>(decimal), 1, '.');
    return (negative ? "-" : "") + digits;
  }
  return text.substr(0, exponentAt) + "e" + (exponent >= 0 ? "+" : "-") + std::to_string(std::abs(exponent));
}

std::string canonical(const Ordered& value) {
  if (value.is_number()) return number(value.get<double>());
  if (!value.is_structured()) return value.dump();
  std::string text(value.is_object() ? "{" : "[");
  bool first = true;
  if (value.is_object()) {
    // Integer property names precede other names in ascending numeric order.
    std::vector<std::pair<std::uint32_t, std::string>> numeric;
    std::vector<std::string> ordinary;
    for (const auto& [name, child] : value.items()) {
      std::uint32_t index{};
      const auto parsed = std::from_chars(name.data(), name.data() + name.size(), index);
      if (!name.empty() && parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size()
          && index != std::numeric_limits<std::uint32_t>::max() && std::to_string(index) == name) numeric.emplace_back(index, name);
      else ordinary.push_back(name);
    }
    std::sort(numeric.begin(), numeric.end());
    const auto append = [&](const std::string& name) {
      if (!first) text += ',';
      first = false;
      text += Ordered(name).dump() + ':' + canonical(value.at(name));
    };
    for (const auto& pair : numeric) append(pair.second);
    for (const auto& name : ordinary) append(name);
  } else {
    for (const auto& child : value) {
      if (!first) text += ',';
      first = false;
      text += canonical(child);
    }
  }
  return text + (value.is_object() ? '}' : ']');
}

std::string normalizedSource(std::string text) {
  for (auto at = text.find("\r\n"); at != std::string::npos; at = text.find("\r\n", at + 1)) text.replace(at, 2, "\n");
  const auto begin = text.find_first_not_of(" \t\r\n\v\f");
  if (begin == std::string::npos) return {};
  const auto end = text.find_last_not_of(" \t\r\n\v\f");
  return text.substr(begin, end - begin + 1);
}

} // namespace

std::string rpeNoiseSkinFingerprint(const Ordered& config,
    const std::map<std::string, std::string>& sources) {
  std::string text = canonical(config) + '\n';
  bool first = true;
  for (const auto& [name, source] : sources) {
    if (!first) text += '\n';
    first = false;
    text += name + '\n' + normalizedSource(source);
  }
  std::uint32_t a = 2166136261U, b = 5381U;
  std::size_t count = 0;
  const auto unit = [&](std::uint32_t value) {
    a = (a ^ value) * 16777619U;
    b = b * 33U ^ value;
    ++count;
  };
  for (std::size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i++]);
    std::uint32_t point = lead;
    int extra = 0;
    if ((lead & 0xe0) == 0xc0) { point = lead & 0x1f; extra = 1; }
    else if ((lead & 0xf0) == 0xe0) { point = lead & 0x0f; extra = 2; }
    else if ((lead & 0xf8) == 0xf0) { point = lead & 7; extra = 3; }
    for (int j = 0; j < extra && i < text.size(); ++j) point = point * 64 + (static_cast<unsigned char>(text[i++]) & 0x3f);
    if (point <= 0xffff) unit(point);
    else { point -= 0x10000; unit(0xd800 + (point >> 10)); unit(0xdc00 + (point & 0x3ff)); }
  }
  std::ostringstream key;
  key << count << ':' << std::hex << a << ':' << b;
  return key.str();
}

bool adaptRpeNoiseSkin(Ordered& config, std::map<std::string, std::string>& sources) {
  if (!config.is_object() || config.contains("padding")) return false;
  const auto key = rpeNoiseSkinFingerprint(config, sources);
  const bool ocean = key == "24481:85fe9955:ea87701d";
  if (!ocean && key != "29552:8068e241:baf581ad" && key != "23888:80e02b04:ffa256a8") return false;
  config["padding"] = {{"pixels", 32}, {"screenWidth", 0.071}, {"screenHeight", 0.071},
      {"screen", false}, {"geometryOnly", true}};
  if (ocean) {
    const auto edit = [&](const char* file, const char* from, const char* to) {
      const auto found = sources.find(file);
      if (found == sources.end()) return;
      if (const auto at = found->second.find(from); at != std::string::npos) found->second.replace(at, std::char_traits<char>::length(from), to);
    };
    edit("main.glsl", "clamp(uv+waveUV,vec2(0.0),vec2(1.0))", "uv+waveUV");
    edit("edgeBand.glsl", "clamp(uv + d, vec2(0.0), vec2(1.0))", "uv + d");
  }
  return true;
}

} // namespace rechigros::render::fx
