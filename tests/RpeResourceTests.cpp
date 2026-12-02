#include "rechigros/chart/ChartLoader.hpp"
#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/chart/RpePackage.hpp"
#include "rechigros/game/Chart.hpp"
#include "TestScratch.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

namespace fs = std::filesystem;

void require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

bool close(double value, double expected) {
  return std::abs(value - expected) < 1.0e-6;
}

void writeFile(const fs::path& path, std::string_view content) {
  std::error_code error;
  fs::create_directories(path.parent_path(), error);
  std::ofstream out(path, std::ios::binary);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string toUtf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

fs::path fromUtf8(std::string_view text) {
  return fs::path(std::u8string(text.begin(), text.end()));
}

bool readable(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  input.seekg(0, std::ios::end);
  return input.tellg() > 0;
}

// A minimal Next chart: declared modern version, no root effects array, one line carrying a
// texture and a note carrying a hitsound.
std::string nextChart(std::string_view texture, std::string_view hitsound) {
  return std::string(R"({"META":{"RPEVersion":240},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
    "judgeLineList":[{"Texture":")") + std::string(texture)
      + R"(","notes":[{"type":1,"startTime":[0,0,1],"endTime":[0,0,1],"speed":1,"positionX":0,"hitsound":")"
      + std::string(hitsound) + R"("}]}]})";
}

} // namespace

int main() {
  using rechigros::chart::ChartLoader;
  using rechigros::game::RpeDialect;

  // --- nested chart, pack root and a shared hitsound ------------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-nested");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartDir = root / "charts" / "song";
    writeFile(root / "cue.ogg", "sound-bytes");
    writeFile(root / "sounds" / "deep.ogg", "deep-bytes");
    writeFile(root / "tex" / "LineTex.png", "png-bytes");
    const auto chartPath = chartDir / "chart.json";
    writeFile(chartPath, nextChart("tex/linetex.png", "cue.ogg"));

    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    require(chart != nullptr, "nested chart loads with an explicit pack root");
    require(chart->judgeLineList.size() == 1, "one judge line is parsed");
    const auto& line = *chart->judgeLineList.front();
    const auto texture = fromUtf8(line.texture);
    require(fs::exists(texture) && texture.filename() == "LineTex.png",
        "a case-only texture reference resolves to the single pack file");
    require(!line.notes.empty(), "the merged note collection is populated");
    const auto hitsound = fromUtf8(line.notes.front().hitSound);
    require(fs::exists(hitsound)
            && fs::weakly_canonical(hitsound) == fs::weakly_canonical(root / "cue.ogg"),
        "a shared hitsound resolves at the pack root");

    // A reference whose path is absent but whose basename is unique falls back to that file.
    writeFile(chartPath, nextChart("tex/linetex.png", "missing/deep.ogg"));
    const auto fallback = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    const auto deep = fromUtf8(fallback->judgeLineList.front()->notes.front().hitSound);
    require(fs::exists(deep) && deep.filename() == "deep.ogg",
        "a unique basename resolves a shared hitsound in a subdirectory");
    fs::remove_all(root, ignored);
  }

  // --- unique case match versus ambiguous basename --------------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-case");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartDir = root / "song";
    writeFile(root / "CaseOnly.png", "png");
    writeFile(root / "a" / "dup.png", "a");
    writeFile(root / "b" / "dup.png", "b");
    const auto chartPath = chartDir / "chart.json";
    writeFile(chartPath, nextChart("caseonly.png", "dup.png"));

    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    const auto& line = *chart->judgeLineList.front();
    require(fromUtf8(line.texture).filename() == "CaseOnly.png",
        "a unique case-only match selects the single file");
    const auto hitsound = fromUtf8(line.notes.front().hitSound);
    require(hitsound.filename() == "dup.png" && !fs::exists(hitsound),
        "an ambiguous basename is never guessed and stays unresolved");
    fs::remove_all(root, ignored);
  }

  // --- explicit root scope boundary -----------------------------------------
  {
    const auto base = rechigros::test::scratchDirectory("rpe-res-scope");
    std::error_code ignored;
    fs::remove_all(base, ignored);
    const auto packA = base / "packA";
    const auto packB = base / "packB";
    const auto chartDir = packA / "song";
    writeFile(packA / "res.png", "A");
    writeFile(packB / "res.png", "B");
    const auto chartPath = chartDir / "chart.json";
    writeFile(chartPath, nextChart("res.png", "cue.ogg"));

    const auto inside = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, packA);
    require(fs::weakly_canonical(fromUtf8(inside->judgeLineList.front()->texture)) == fs::weakly_canonical(packA / "res.png"),
        "a valid explicit root resolves its own resource");

    // A root that does not contain the chart is ignored; the sibling pack is never searched.
    const auto outside = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, packB);
    const auto texture = fromUtf8(outside->judgeLineList.front()->texture);
    require(fs::weakly_canonical(texture) != fs::weakly_canonical(packB / "res.png"),
        "an explicit root outside the chart cannot pull a sibling pack's resource");
    fs::remove_all(base, ignored);
  }

  // --- file-backed shader source through the strict resolver ----------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-shader");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartDir = root / "song";
    writeFile(root / "shaders" / "Fog.glsl", "void main(){}");
    const auto chartPath = chartDir / "chart.json";
    writeFile(chartPath, R"({"META":{"RPEVersion":240},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "effects":[{"shader":"/shaders/fog.glsl","start":[0,0,1],"end":[1,0,1]}],
      "judgeLineList":[]})");
    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    require(chart->prprShaderSources.contains("/shaders/fog.glsl"),
        "a file shader resolves by unique case and loads its source");
    require(chart->prprShaderSources["/shaders/fog.glsl"] == "void main(){}",
        "the shader source is the file's bytes");

    // A bare basename that only matches a file in a subdirectory is not guessed for shaders.
    writeFile(chartPath, R"({"META":{"RPEVersion":240},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "effects":[{"shader":"fog.glsl","start":[0,0,1],"end":[1,0,1]}],"judgeLineList":[]})");
    const auto strict = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    require(strict->prprShaderSources.empty(),
        "a shader reference is never resolved by basename alone");
    fs::remove_all(root, ignored);
  }

  // --- Next sidecar uses the chart tempo and typed curve variables ------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-next");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartPath = root / "chart.json";
    // Chart tempo is 120 BPM; the sidecar declares 60 BPM, which Next must ignore.
    writeFile(chartPath, R"({"META":{"RPEVersion":240},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "judgeLineList":[]})");
    writeFile(root / "extra.json", R"({"bpm":60,"effects":[{
      "shader":"official_bloom","start":[0,0,1],"end":[4,0,1],
      "vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":0,"end":10,"easingType":1,
        "customEasing":{"curve":{"version":1,"nodes":[{"x":0,"y":0,"mode":"linear"},{"x":1,"y":1,"mode":"linear"}]},
          "sourceStart":100,"sourceEnd":200}}]}}]})");
    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto);
    require(chart->rpeDialect == RpeDialect::Next, "the chart resolves to the Next dialect");
    require(chart->prprEffects.size() == 1, "the sidecar effect is the fallback source");
    const auto& effect = chart->prprEffects.front();
    require(close(effect.endTime, 2.0),
        "a Next sidecar span converts beats on the chart tempo, ignoring the sidecar bpm");
    require(close(effect.startBeat, 0.0), "the sidecar keeps the authored musical start beat");
    const auto variable = effect.variables.find("k");
    require(variable != effect.variables.end(), "the curve variable is read");
    // 120 BPM: the span [0,2] beats is [0,1] seconds; its midpoint evaluates the source override.
    const auto midway = variable->second.evaluate(0.5);
    require(midway.size() == 1 && close(midway[0], 150.0),
        "the custom source override replaces the authored endpoints before evaluation");
    fs::remove_all(root, ignored);
  }

  // --- legacy and official sidecars keep the pack bpm ------------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-legacy");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto extra = R"({"bpm":60,"effects":[{
      "shader":"official_bloom","start":[0,0,1],"end":[4,0,1],
      "vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":0,"end":10,"easingType":1}]}}]})";
    writeFile(root / "extra.json", extra);

    const auto legacyPath = root / "legacy.json";
    writeFile(legacyPath, R"({"META":{"RPEVersion":170},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "judgeLineList":[]})");
    const auto legacy = ChartLoader::loadFromFile(legacyPath, {}, {}, true, RpeDialect::Auto);
    require(legacy->rpeDialect == RpeDialect::Legacy, "the shared-format chart resolves to legacy");
    require(legacy->rpeInfo.ambiguous && !legacy->rpeInfo.hasNextFeatures,
        "a curve-free sidecar leaves the shared-format compatibility choice");
    require(close(legacy->prprEffects.front().endTime, 4.0),
        "a legacy sidecar span still converts beats on the pack bpm");
    const auto legacyVar = legacy->prprEffects.front().variables.find("k");
    // 60 BPM: the span [0,2] beats is [0,2] seconds; the authored endpoints are kept.
    const auto legacyMid = legacyVar->second.evaluate(1.0);
    require(legacyMid.size() == 1 && close(legacyMid[0], 5.0),
        "the legacy sidecar keeps its authored endpoints and easing");

    const auto officialPath = root / "official.json";
    writeFile(officialPath, R"({"formatVersion":3,"judgeLineList":[]})");
    const auto official = ChartLoader::loadFromFile(officialPath, {}, {}, true, RpeDialect::Auto);
    require(close(official->prprEffects.front().endTime, 4.0),
        "an official sidecar span still converts beats on the pack bpm");
    fs::remove_all(root, ignored);
  }

  // --- a shared-format chart with a curve sidecar loads as Next --------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-sidecar-next");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartPath = root / "chart.json";
    writeFile(chartPath, R"({"META":{"RPEVersion":170},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "judgeLineList":[]})");
    writeFile(root / "extra.json", R"({"bpm":60,"effects":[{
      "shader":"official_bloom","start":[0,0,1],"end":[4,0,1],
      "vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":0,"end":10,"easingType":1,
        "customEasing":{"curve":{"version":1,"nodes":[{"x":0,"y":0,"mode":"linear"},{"x":1,"y":1,"mode":"linear"}]},
          "sourceStart":100,"sourceEnd":200}}]}}]})");

    const auto info = rechigros::chart::RpeChartParser::inspectFile(chartPath);
    require(info.hasNextFeatures && !info.ambiguous,
        "inspection merges a legal sidecar curve into a shared-format chart");
    require(info.resolve(RpeDialect::Legacy) == RpeDialect::Next,
        "a legacy override cannot disable the merged sidecar curve");

    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto);
    require(chart->rpeDialect == RpeDialect::Next,
        "loading and inspection agree the sidecar curve selects Next");
    require(close(chart->prprEffects.front().endTime, 2.0),
        "the merged Next sidecar converts beats on the chart tempo");
    const auto midway = chart->prprEffects.front().variables.find("k")->second.evaluate(0.5);
    require(midway.size() == 1 && close(midway[0], 150.0),
        "the merged Next sidecar evaluates the custom source override");
    fs::remove_all(root, ignored);
  }

  // --- an empty root effects array blocks the sidecar ------------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-root-block");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartPath = root / "chart.json";
    writeFile(chartPath, R"({"META":{"RPEVersion":170},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "effects":[],"judgeLineList":[]})");
    writeFile(root / "extra.json", R"({"effects":[{"shader":"official_bloom",
      "start":[0,0,1],"end":[4,0,1],"vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],
        "start":0,"end":10,"customEasing":{"curve":{"version":1,
          "nodes":[{"x":0,"y":0},{"x":1,"y":1}]}}}]}}]})");

    const auto info = rechigros::chart::RpeChartParser::inspectFile(chartPath);
    require(info.ambiguous && info.hasRootEffects && !info.hasNextFeatures,
        "an empty root effects array keeps the chart ambiguous despite a curve sidecar");
    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto);
    require(chart->rpeDialect == RpeDialect::Legacy, "the blocked sidecar loads as legacy");
    require(chart->prprEffects.empty(),
        "the root effects array owns the shader list and the sidecar is skipped");
    fs::remove_all(root, ignored);
  }

  // --- sidecar lookup stays inside the pack and prefers the chart directory --
  {
    const auto base = rechigros::test::scratchDirectory("rpe-res-sidecar-scope");
    std::error_code ignored;
    fs::remove_all(base, ignored);
    const auto packA = base / "packA";
    const auto packB = base / "packB";
    const auto chartDir = packA / "song";
    const auto chartPath = chartDir / "chart.json";
    const std::string shared = R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[]})";
    const std::string curveSidecar = R"({"effects":[{"shader":"official_bloom",
      "start":[0,0,1],"end":[4,0,1],"vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],
        "start":0,"end":10,"customEasing":{"curve":{"version":1,
          "nodes":[{"x":0,"y":0},{"x":1,"y":1}]}}}]}}]})";
    const std::string plainSidecar = R"({"bpm":60,"effects":[{"shader":"official_bloom",
      "start":[0,0,1],"end":[4,0,1]}]})";
    writeFile(chartPath, shared);
    writeFile(packA / "extra.json", curveSidecar);
    writeFile(chartDir / "extra.json", plainSidecar);

    // The chart directory's sidecar outranks the pack root's.
    require(fs::weakly_canonical(rechigros::chart::rpeExtraFile(chartPath, packA))
            == fs::weakly_canonical(chartDir / "extra.json"),
        "the chart directory's sidecar outranks the pack root's");
    require(rechigros::chart::RpeChartParser::inspectFile(chartPath, packA).ambiguous,
        "the chart-directory legacy sidecar keeps the shared-format choice");

    // With no chart-directory sidecar the pack root supplies it.
    fs::remove(chartDir / "extra.json", ignored);
    require(fs::weakly_canonical(rechigros::chart::rpeExtraFile(chartPath, packA))
            == fs::weakly_canonical(packA / "extra.json"),
        "the pack root supplies the sidecar when the chart directory has none");
    require(rechigros::chart::RpeChartParser::inspectFile(chartPath, packA).hasNextFeatures,
        "the pack-root curve sidecar selects Next");

    // Without an explicit root only the chart directory is searched; the search never climbs.
    require(rechigros::chart::RpeChartParser::inspectFile(chartPath).ambiguous,
        "without an explicit root the parent pack's sidecar is not searched");

    // A sibling pack is never reached, even when named as the explicit root.
    writeFile(packB / "extra.json", curveSidecar);
    require(rechigros::chart::rpeExtraFile(chartPath, packB).empty(),
        "an explicit root outside the chart cannot reach a sibling pack's sidecar");
    require(rechigros::chart::RpeChartParser::inspectFile(chartPath, packB).ambiguous,
        "a sibling pack's curve sidecar does not reclassify the chart");

    // The capitalized sidecar name is accepted.
    fs::remove(packA / "extra.json", ignored);
    writeFile(packA / "Extra.json", curveSidecar);
    require(fs::weakly_canonical(rechigros::chart::rpeExtraFile(chartPath, packA))
            == fs::weakly_canonical(packA / "Extra.json"),
        "the capitalized sidecar name is accepted");
    require(rechigros::chart::RpeChartParser::inspectFile(chartPath, packA).hasNextFeatures,
        "the capitalized curve sidecar selects Next");
    fs::remove_all(base, ignored);
  }

  // --- the companion key tracks the sidecar file identity --------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-companion");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartPath = root / "chart.json";
    writeFile(chartPath, R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[]})");
    require(rechigros::chart::rpeCompanionKey(chartPath).empty(),
        "no sidecar means an empty companion key");

    writeFile(root / "extra.json", R"({"effects":[]})");
    const auto first = rechigros::chart::rpeCompanionKey(chartPath);
    require(!first.empty(), "a sidecar produces a companion key");
    require(rechigros::chart::rpeCompanionKey(chartPath) == first,
        "an unchanged sidecar keeps its companion key");

    writeFile(root / "extra.json", R"({"effects":[],"videos":[]})");
    const auto grown = rechigros::chart::rpeCompanionKey(chartPath);
    require(grown != first, "a sidecar size change changes the companion key");

    fs::last_write_time(root / "extra.json",
        fs::file_time_type::clock::now() + std::chrono::seconds(2), ignored);
    require(rechigros::chart::rpeCompanionKey(chartPath) != grown,
        "a sidecar mtime change changes the companion key");
    fs::remove_all(root, ignored);
  }

  // --- a Unicode pack path resolves and reads bytes --------------------------
  {
    const auto root = rechigros::test::scratchDirectory("rpe-res-unicode");
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto chartDir = root / "song";
    writeFile(root / fromUtf8("资源/纹理.png"), "unicode-png-bytes");
    writeFile(root / fromUtf8("资源/音效.ogg"), "unicode-ogg-bytes");
    const auto chartPath = chartDir / "chart.json";
    writeFile(chartPath, nextChart("资源/纹理.png", "资源/音效.ogg"));
    const auto chart = ChartLoader::loadFromFile(chartPath, {}, {}, true, RpeDialect::Auto, root);
    const auto& line = *chart->judgeLineList.front();
    const auto texture = fromUtf8(line.texture);
    const auto hitsound = fromUtf8(line.notes.front().hitSound);
    require(fs::exists(texture) && readable(texture),
        "a Unicode texture path resolves and its bytes are readable");
    require(fs::exists(hitsound) && readable(hitsound),
        "a Unicode hitsound path resolves and its bytes are readable");
    fs::remove_all(root, ignored);
  }

  std::printf("ALL PASS\n");
  return 0;
}