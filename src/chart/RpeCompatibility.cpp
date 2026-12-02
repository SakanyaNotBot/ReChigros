#include "rechigros/chart/RpeChartParser.hpp"

#include "JsonSlice.hpp"
#include "rechigros/chart/RpePackage.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>
#include <string>

namespace rechigros::chart {
namespace {

using nlohmann::json;

void skipSpaces(std::string_view text, std::size_t& at) {
  while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])) != 0) ++at;
}

template<class Visitor>
bool members(std::string_view text, Visitor&& visitor) {
  std::size_t at = 0;
  skipSpaces(text, at);
  if (at == text.size() || text[at++] != '{') return false;
  for (;;) {
    skipSpaces(text, at);
    if (at == text.size()) return false;
    if (text[at] == '}') return true;
    const auto keyBegin = at;
    if (!json_slice::skipString(text, at)) return false;
    const auto keyEnd = at++;
    skipSpaces(text, at);
    if (at == text.size() || text[at++] != ':') return false;
    skipSpaces(text, at);
    const auto begin = at;
    if (!json_slice::skipValue(text, at)) return false;
    auto key = text.substr(keyBegin + 1, keyEnd - keyBegin - 1);
    std::string decoded;
    if (key.find('\\') != std::string_view::npos) {
      const auto parsed = json::parse(text.substr(keyBegin, keyEnd - keyBegin + 1), nullptr, false);
      if (!parsed.is_string()) return false;
      decoded = parsed.get<std::string>();
      key = decoded;
    }
    visitor(key, text.substr(begin, at - begin));
    skipSpaces(text, at);
    if (at < text.size() && text[at] == ',') {
      ++at;
      continue;
    }
    if (at < text.size() && text[at] == '}') return true;
    return false;
  }
}

template<class Visitor>
bool elements(std::string_view text, Visitor&& visitor) {
  std::size_t at = 0;
  skipSpaces(text, at);
  if (at == text.size() || text[at++] != '[') return false;
  for (;;) {
    skipSpaces(text, at);
    if (at == text.size()) return false;
    if (text[at] == ']') return true;
    const auto begin = at;
    if (!json_slice::skipValue(text, at)) return false;
    visitor(text.substr(begin, at - begin));
    skipSpaces(text, at);
    if (at < text.size() && text[at] == ',') {
      ++at;
      continue;
    }
    if (at < text.size() && text[at] == ']') return true;
    return false;
  }
}

bool extendedEvent(const json& value) {
  if (value.is_array()) {
    for (const auto& item : value) if (extendedEvent(item)) return true;
    return false;
  }
  if (!value.is_object()) return false;
  if (value.contains("startTime")) {
    if (const auto curve = value.find("customEasing"); curve != value.end() && curve->is_object()) {
      const auto definition = curve->find("curve");
      if (definition != curve->end() && definition->is_object()) {
        const auto version = definition->find("version");
        const auto nodes = definition->find("nodes");
        if (version != definition->end() && version->is_number_integer() && *version == 1
            && nodes != definition->end() && nodes->is_array() && nodes->size() >= 2) return true;
      }
    }
    if (const auto trajectory = value.find("trajectory");
        trajectory != value.end() && trajectory->is_object()) {
      const auto version = trajectory->find("version");
      const auto options = trajectory->find("options");
      if (version != trajectory->end() && version->is_number_integer() && *version == 1
          && options != trajectory->end() && options->is_object()) return true;
    }
  }
  for (const auto& [key, child] : value.items()) {
    if (key != "notes" && key != "notesAbove" && key != "notesBelow"
        && child.is_structured() && extendedEvent(child)) return true;
  }
  return false;
}

bool shaderEntries(const json& events) {
  if (!events.is_array()) return false;
  for (const auto& event : events) {
    if (event.is_object() && (event.contains("shader") || event.contains("shaderType") || event.contains("name"))) return true;
  }
  return false;
}

bool extendedTrack(std::string_view value) {
  if (value.find("customEasing") == std::string_view::npos
      && value.find("trajectory") == std::string_view::npos
      && value.find("paintEvents") == std::string_view::npos
      && value.find("\\u") == std::string_view::npos) return false;
  const auto parsed = json::parse(value, nullptr, false);
  if (parsed.is_discarded()) return false;
  if (parsed.is_object()) {
    const auto paint = parsed.find("paintEvents");
    if (paint != parsed.end() && shaderEntries(*paint)) return true;
  }
  return extendedEvent(parsed);
}

bool nonemptyObjects(std::string_view value) {
  bool found = false;
  elements(value, [&](std::string_view item) {
    if (!item.empty() && item.front() == '{') found = true;
  });
  return found;
}

bool attachUi(std::string_view value) {
  const auto parsed = json::parse(value, nullptr, false);
  if (parsed.is_number_integer()) return parsed >= 1 && parsed <= 7;
  if (!parsed.is_string()) return false;
  auto name = parsed.get<std::string>();
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return name == "pause" || name == "combonumber" || name == "combo_number" || name == "combo" || name == "score"
      || name == "bar" || name == "name" || name == "level"
      || (name.size() == 1 && name[0] >= '1' && name[0] <= '7');
}

int versionNumber(std::string_view text) {
  const auto parsed = json::parse(text, nullptr, false);
  if (!parsed.is_number_integer()) return 0;
  const auto value = parsed.get<std::int64_t>();
  return value >= 0 && value <= 100000 ? static_cast<int>(value) : 0;
}

} // namespace

game::RpeFormatInfo RpeChartParser::inspect(std::string_view text) {
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF
      && static_cast<unsigned char>(text[1]) == 0xBB
      && static_cast<unsigned char>(text[2]) == 0xBF) text.remove_prefix(3);
  game::RpeFormatInfo info;
  bool official = false;
  bool header = false;
  bool linesPresent = false;
  const bool valid = members(text, [&](std::string_view key, std::string_view value) {
    if (key == "formatVersion" || key == "FormatVersion") official = true;
    if (key == "BPMList" || key == "bpmList" || key == "BpmList") header = true;
    if (key == "RPEVersion" || key == "rpeVersion") {
      header = true;
      info.version = versionNumber(value);
    }
    if (key == "META" || key == "meta" || key == "Meta") {
      if (!value.empty() && value.front() == '{') header = true;
      members(value, [&](std::string_view metaKey, std::string_view metaValue) {
        if (metaKey == "RPEVersion" || metaKey == "rpeVersion") {
          header = true;
          info.version = versionNumber(metaValue);
        }
        if (metaKey == "effects") info.hasNextFeatures |= extendedTrack(metaValue);
      });
    }
    if (key == "judgeLineList" || key == "JudgeLineList" || key == "judgeLines"
        || key == "judgeLinesList" || key == "lines") {
      linesPresent = true;
      if (key == "JudgeLineList") header = true;
      const bool inspectLines = value.find("attachUI") != std::string_view::npos
          || value.find("attachUi") != std::string_view::npos || value.find("attach_ui") != std::string_view::npos
          || value.find("customEasing") != std::string_view::npos || value.find("trajectory") != std::string_view::npos
          || value.find("paintEvents") != std::string_view::npos || value.find("\\u") != std::string_view::npos;
      if (!inspectLines) return;
      elements(value, [&](std::string_view line) {
        members(line, [&](std::string_view lineKey, std::string_view lineValue) {
          if (lineKey == "attachUI" || lineKey == "attachUi" || lineKey == "attach_ui") {
            info.hasAttachUi |= attachUi(lineValue);
          }
          if (lineKey == "eventLayers" || lineKey == "EventLayers" || lineKey == "layers"
              || lineKey == "extended" || lineKey == "Extended") {
            if (!info.hasNextFeatures) info.hasNextFeatures = extendedTrack(lineValue);
          }
        });
      });
    }
    if (key == "effects") {
      info.hasRootEffects = !value.empty() && value.front() == '[';
      info.hasNextFeatures |= extendedTrack(value);
    }
    if (key == "shaderEvents") {
      const auto effects = json::parse(value, nullptr, false);
      info.hasNextFeatures |= !effects.is_discarded() && (shaderEntries(effects) || extendedEvent(effects));
    }
    if (key == "blockAreaList" || key == "noiseAreaLayers") {
      info.hasNextFeatures |= nonemptyObjects(value);
    }
    if (key == "globalEvents") {
      members(value, [&](std::string_view globalKey, std::string_view globalValue) {
        if (globalKey != "types") return;
        members(globalValue, [&](std::string_view, std::string_view definition) {
          if (!definition.empty() && definition.front() == '{') info.hasNextFeatures = true;
        });
      });
    }
  });
  if (!valid || official || !header || !linesPresent) return {};
  info.isRpe = true;
  info.hasNextFeatures |= info.version >= 210;
  info.ambiguous = !info.hasNextFeatures;
  return info;
}

void RpeChartParser::inspectSidecar(game::RpeFormatInfo& info, std::string_view text) {
  if (!info.isRpe || info.hasRootEffects || info.hasNextFeatures) return;
  members(text, [&](std::string_view key, std::string_view value) {
    if (key == "effects") info.hasNextFeatures |= extendedTrack(value);
  });
  info.ambiguous = !info.hasNextFeatures;
}

game::RpeFormatInfo RpeChartParser::inspectFile(const std::filesystem::path& path,
    const std::filesystem::path& packRoot) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("Cannot inspect chart file");
  input.seekg(0, std::ios::end);
  const auto length = input.tellg();
  input.seekg(0, std::ios::beg);
  std::string text;
  if (length > 0) text.resize(static_cast<std::size_t>(length));
  if (!text.empty()) input.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<std::size_t>(input.gcount()));
  auto info = inspect(text);
  if (info.isRpe && info.ambiguous && !info.hasRootEffects) {
    const auto extra = rpeExtraFile(path, packRoot);
    if (!extra.empty()) {
      std::ifstream sidecar(extra, std::ios::binary);
      const std::string extraText{std::istreambuf_iterator<char>(sidecar),
          std::istreambuf_iterator<char>()};
      inspectSidecar(info, extraText);
    }
  }
  return info;
}

} // namespace rechigros::chart
