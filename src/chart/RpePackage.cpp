#include "rechigros/chart/RpePackage.hpp"

#include "rechigros/chart/ChartLoader.hpp"
#include "rechigros/chart/RpeChartParser.hpp"
#include "RpeResourceResolver.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <regex>
#include <set>
#include <string_view>

namespace rechigros::chart {
namespace {

std::string utf8(const std::filesystem::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

std::filesystem::path fromUtf8(std::string_view text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

bool outside(const std::filesystem::path& relative) {
  return relative.empty() || relative.is_absolute() || *relative.begin() == "..";
}

std::string readText(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string extension(const std::filesystem::path& path) {
  auto value = utf8(path.extension());
  std::transform(value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

} // namespace

std::filesystem::path validatedRpePackRoot(const std::filesystem::path& chart,
    const std::filesystem::path& requestedRoot) {
  if (requestedRoot.empty()) return {};
  std::error_code error;
  const auto root = std::filesystem::weakly_canonical(requestedRoot, error);
  if (error) return {};
  const auto directory = std::filesystem::weakly_canonical(chart.parent_path(), error);
  if (error || outside(directory.lexically_relative(root))) return {};
  return root;
}

std::filesystem::path rpeExtraFile(const std::filesystem::path& chart,
    const std::filesystem::path& packRoot) {
  const auto root = validatedRpePackRoot(chart, packRoot);
  for (const auto& directory : {chart.parent_path(), root}) {
    if (directory.empty()) continue;
    for (const char* name : {"extra.json", "Extra.json"}) {
      std::error_code error;
      const auto path = directory / name;
      if (std::filesystem::is_regular_file(path, error)) return path;
    }
  }
  return {};
}

std::string rpeCompanionKey(const std::filesystem::path& chart,
    const std::filesystem::path& packRoot) {
  const auto path = rpeExtraFile(chart, packRoot);
  if (path.empty()) return {};
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) return {};
  const auto modified = std::filesystem::last_write_time(path, error);
  if (error) return {};
  return utf8(path) + "|" + std::to_string(size) + "|"
      + std::to_string(static_cast<long long>(modified.time_since_epoch().count()));
}

std::vector<std::filesystem::path> collectRpeAssets(const std::filesystem::path& chartFile) {
  if (!RpeChartParser::inspectFile(chartFile).isRpe) return {};
  const auto root = std::filesystem::weakly_canonical(chartFile.parent_path());
  const auto chart = ChartLoader::loadFromFile(chartFile, {}, {}, true,
      game::RpeDialect::Auto, root);
  std::set<std::filesystem::path> required;
  std::vector<std::filesystem::path> pending;
  const auto main = std::filesystem::weakly_canonical(chartFile);
  const auto keep = [&](const std::filesystem::path& candidate) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(candidate, error)) return;
    const auto path = std::filesystem::weakly_canonical(candidate, error);
    if (error || path == main) return;
    const auto relative = path.lexically_relative(root);
    if (!outside(relative) && required.insert(relative).second) pending.push_back(path);
  };
  RpeResourceResolver resolver(root, root);
  const auto media = [&](const std::string& reference) {
    if (!reference.empty()) keep(resolver.resolveMedia(reference));
  };
  for (const auto& line : chart->judgeLineList) {
    if (!line) continue;
    media(line->texture);
    for (const auto* notes : {&line->notes, &line->notesAbove, &line->notesBelow}) {
      for (const auto& note : *notes) media(note.hitSound);
    }
  }
  for (const auto& effect : chart->prprEffects) {
    const auto& name = effect.sourceName.empty() ? effect.shader : effect.sourceName;
    if (chart->prprShaderSources.contains(name)) {
      keep(resolver.resolveShader(!name.empty() && name.front() == '/' ? name.substr(1) : name));
    }
  }
  for (const auto& video : chart->prprVideos) media(video.path);
  for (const auto& layer : chart->rpeNoiseLayers) {
    if (layer.skin.empty()) continue;
    const auto directory = std::filesystem::weakly_canonical(chart->packDir / fromUtf8(layer.skin));
    if (outside(directory.lexically_relative(root))) continue;
    std::error_code error;
    std::filesystem::recursive_directory_iterator walk(directory,
        std::filesystem::directory_options::skip_permission_denied, error), end;
    for (; !error && walk != end; walk.increment(error)) keep(walk->path());
  }
  keep(rpeExtraFile(chartFile, root));

  static const std::regex references(
      R"REF(//\s*@texture\s+(\S+)|#include\s*["<]([^">]+)[">])REF");
  for (std::size_t index = 0; index < pending.size(); ++index) {
    const auto source = pending[index];
    const auto ext = extension(source);
    if (ext != ".json" && ext != ".glsl" && ext != ".frag" && ext != ".fs"
        && ext != ".fsh" && ext != ".vert") continue;
    const auto text = readText(source);
    RpeResourceResolver local(source.parent_path(), root);
    if (ext == ".json") {
      const auto document = nlohmann::json::parse(text, nullptr, false);
      const auto visit = [&](const auto& self, const nlohmann::json& value) -> void {
        if (value.is_string()) { keep(local.resolveMedia(value.get<std::string>())); return; }
        if (value.is_array()) {
          for (const auto& child : value) self(self, child);
        } else if (value.is_object()) {
          for (const auto& [key, child] : value.items()) {
            if (key == "textEvents" || key == "skinPresets" || key == "rpeNextLegacySource") continue;
            if (key == "shader" && child.is_string()) {
              auto name = child.get<std::string>();
              if (!name.empty() && name.front() == '/') name.erase(0, 1);
              keep(local.resolveShader(name));
            } else {
              self(self, child);
            }
          }
        }
      };
      if (!document.is_discarded()) visit(visit, document);
    } else {
      for (std::sregex_iterator match(text.begin(), text.end(), references), end;
           match != end; ++match) {
        const auto reference = (*match)[1].matched ? (*match)[1].str() : (*match)[2].str();
        keep(local.resolveMedia(reference));
      }
    }
  }
  return {required.begin(), required.end()};
}

} // namespace rechigros::chart
