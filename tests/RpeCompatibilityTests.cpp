#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/game/RpeCompatibility.hpp"
#include "rechigros/game/EventUtils.hpp"
#include "rechigros/game/Easing.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

} // namespace

int main() {
  using rechigros::chart::RpeChartParser;
  using rechigros::game::RpeDialect;

  for (const int version : {130, 160, 163, 170, 200}) {
    const auto text = std::string("{\"META\":{\"RPEVersion\":") + std::to_string(version)
        + "},\"BPMList\":[{\"bpm\":120,\"startTime\":[0,0,1]}],\"judgeLineList\":[]}";
    const auto info = RpeChartParser::inspect(text);
    require(info.isRpe && info.ambiguous && !info.hasNextFeatures,
        "shared base-format versions leave a per-chart compatibility choice");
    require(info.resolve() == RpeDialect::Legacy, "automatic shared-format playback preserves the legacy policy");
    require(info.resolve(RpeDialect::Next) == RpeDialect::Next, "a shared-format chart accepts the modern override");
    const auto chart = RpeChartParser::parse(std::string_view(text), {}, RpeDialect::Next);
    require(chart.rpeInfo.ambiguous && chart.rpeDialect == RpeDialect::Next,
        "loading and inspection agree about the requested compatibility policy");
  }

  for (const int version : {210, 220, 230, 240, 250, 251}) {
    const auto text = std::string("{\"META\":{\"RPEVersion\":") + std::to_string(version)
        + "},\"BPMList\":[],\"judgeLineList\":[]}";
    const auto info = RpeChartParser::inspect(text);
    require(info.isRpe && !info.ambiguous && info.hasNextFeatures,
        "extended format versions do not expose the shared-format selector");
    require(info.resolve(RpeDialect::Legacy) == RpeDialect::Next,
        "an obsolete local override cannot disable declared modern features");
  }

  const auto emptyAreas = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},
      "BPMList":[],"blockAreaList":[],"rpeNextEditTime":12,"rpeNextGuideLines":[],"judgeLineList":[]})");
  require(emptyAreas.ambiguous, "editor bookkeeping and an empty noise list are not playback provenance");

  const auto curve = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "judgeLineList":[{"eventLayers":[{"moveXEvents":[{"startTime":[0,0,1],
        "customEasing":{"curve":{"version":1,"nodes":[{"x":0,"y":0},{"x":1,"y":1}]}}}]}]}]})");
  require(curve.hasNextFeatures && !curve.ambiguous, "an event curve is definite modern playback data");

  const auto trajectory = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "judgeLineList":[{"eventLayers":[{"moveXEvents":[{"startTime":[0,0,1],
        "trajectory":{"version":1,"options":{"xExpression":"100*t","yExpression":"0"}}}]}]}]})");
  require(trajectory.hasNextFeatures && !trajectory.ambiguous, "a trajectory suppresses the ambiguous-format selector");

  const auto global = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[],
      "globalEvents":{"version":1,"types":{"spatial-camera/lens":{"settings":{"followChart":true},"columns":{}}}}})");
  require(global.hasNextFeatures && !global.ambiguous, "a settings-only global event is modern playback data");

  const auto noise = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[],
      "blockAreaList":[{"bottomLeft":{"x":-100,"y":-100},"topRight":{"x":100,"y":100}}]})");
  require(noise.hasNextFeatures && !noise.ambiguous, "a populated independent noise area is modern playback data");

  const auto text = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "judgeLineList":[{"attachUI":"score","extended":{"textEvents":[{"startTime":[0,0,1],
        "start":"customEasing trajectory globalEvents","end":"{\"trajectory\":{\"version\":1}}"}]},
        "notes":[{"startTime":[0,0,1],"customEasing":{"curve":{"version":1,"nodes":[{},{}]}}}]}]})");
  require(text.ambiguous && text.hasAttachUi,
      "text strings and unrelated note metadata cannot claim modern event features");

  const auto escaped = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "judgeLineList":[{"attach\u0055I":"pause"}]})");
  require(escaped.isRpe && escaped.ambiguous && escaped.hasAttachUi, "inspection accepts JSON-escaped field names");
  const auto escapedCurve = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "judgeLineList":[{"eventLayers":[{"rotateEvents":[{"startTime":[0,0,1],
        "custom\u0045asing":{"curve":{"version":1,"nodes":[{"x":0,"y":0},{"x":1,"y":1}]}}}]}]}]})");
  require(escapedCurve.hasNextFeatures && !escapedCurve.ambiguous,
      "escaped modern event keys retain the same compatibility classification");

  // --- sidecar effects declare modern playback for a shared-format chart ----
  {
    const std::string shared = R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[]})";
    const std::string curveSidecar = R"({"effects":[{"shader":"official_bloom",
      "start":[0,0,1],"end":[4,0,1],"vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],
        "start":0,"end":10,"customEasing":{"curve":{"version":1,
          "nodes":[{"x":0,"y":0},{"x":1,"y":1}]}}}]}}]})";

    auto info = RpeChartParser::inspect(shared);
    require(info.isRpe && info.ambiguous && !info.hasRootEffects,
        "a shared-format chart without root effects starts ambiguous");
    RpeChartParser::inspectSidecar(info, curveSidecar);
    require(info.hasNextFeatures && !info.ambiguous,
        "a legal sidecar curve is definite modern playback data");
    require(info.resolve() == RpeDialect::Next, "the sidecar curve selects Next automatically");
    require(info.resolve(RpeDialect::Legacy) == RpeDialect::Next,
        "a legacy override cannot disable a declared sidecar curve");

    // A root effects array, even empty, owns the shader list and blocks the sidecar merge.
    auto rooted = RpeChartParser::inspect(R"({"META":{"RPEVersion":170},"BPMList":[],
      "effects":[],"judgeLineList":[]})");
    require(rooted.isRpe && rooted.ambiguous && rooted.hasRootEffects,
        "an empty root effects array is recorded and leaves the chart ambiguous");
    RpeChartParser::inspectSidecar(rooted, curveSidecar);
    require(rooted.ambiguous && !rooted.hasNextFeatures,
        "a root effects array blocks the sidecar from claiming modern features");
    require(rooted.resolve() == RpeDialect::Legacy,
        "a blocked sidecar keeps the legacy compatibility choice");

    // A sidecar without modern event data leaves the shared-format choice in place.
    auto plain = RpeChartParser::inspect(shared);
    RpeChartParser::inspectSidecar(plain, R"({"bpm":60,"effects":[{"shader":"official_bloom",
      "start":[0,0,1],"end":[4,0,1],"vars":{"k":[{"startTime":[0,0,1],"endTime":[2,0,1],
        "start":0,"end":10,"easingType":1}]}}]})");
    require(plain.ambiguous && !plain.hasNextFeatures,
        "a legacy sidecar without a curve keeps the shared-format choice");
    require(plain.resolve() == RpeDialect::Legacy, "a plain sidecar resolves to legacy");

    // A sidecar never reclassifies a non-RPE document.
    auto official = RpeChartParser::inspect(R"({"formatVersion":3,"judgeLineList":[]})");
    RpeChartParser::inspectSidecar(official, curveSidecar);
    require(!official.isRpe && !official.hasNextFeatures,
        "a sidecar cannot turn an official chart into an RPE chart");
  }

  for (const std::string_view other : {
      R"({"formatVersion":3,"META":{"RPEVersion":250},"judgeLineList":[]})",
      R"({"judgeLineList":[],"offset":0})", "0\nbp 0 120\n", "not a chart", "{}"}) {
    const auto info = RpeChartParser::inspect(other);
    require(!info.isRpe && !info.ambiguous, "non-RPE input never exposes the compatibility selector");
  }

  std::string large = R"({"META":{"RPEVersion":170},"BPMList":[],"judgeLineList":[{"notes":[)";
  for (int i = 0; i < 20000; ++i) {
    if (i != 0) large += ',';
    large += R"({"type":1,"startTime":[0,0,1],"positionX":0})";
  }
  large += R"(],"eventLayers":[{"moveXEvents":[{"startTime":[0,0,1],"endTime":[1,0,1],
      "start":0,"end":0,"trajectory":{"version":1,"options":{}}}]}]}]})";
  require(RpeChartParser::inspect(large).hasNextFeatures,
      "large note arrays do not hide event features later in the line document");

  {
    const std::string source = R"({"META":{"RPEVersion":170},
      "BPMList":[{"bpm":60,"startTime":[0,0,1]}],"judgeLineList":[{"eventLayers":[{
        "alphaEvents":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":1,"end":128}],
        "speedEvents":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":0,"end":9,
          "easingType":1,"bezier":1,"bezierPoints":[0,0,1,0]}]
      }],"notes":[{"type":1,"startTime":[4,0,1],"positionX":675,"alpha":1}]}]})";
    auto legacy = RpeChartParser::parse(std::string_view(source), {}, RpeDialect::Legacy);
    auto modern = RpeChartParser::parse(std::string_view(source), {}, RpeDialect::Next);
    auto& oldLine = *legacy.judgeLineList[0];
    auto& newLine = *modern.judgeLineList[0];
    require(std::abs(oldLine.fillState(1.0, 1.5F).alpha - 64.0 / 255.0) < 1e-6,
        "classic alpha truncates the animated layer value to an integer");
    require(std::abs(newLine.fillState(1.0, 1.5F).alpha - 64.5 / 255.0) < 1e-6,
        "modern alpha retains the interpolated layer fraction");
    require(std::abs(oldLine.notes[0].alpha - 1.0 / 255.0) < 1e-6
        && std::abs(newLine.notes[0].alpha - 1.0 / 255.0) < 1e-6,
        "both dialects read note opacity as a byte value");
    const auto& oldSpeed = oldLine.speedEventLayers[0];
    const auto& newSpeed = newLine.speedEventLayers[0];
    require(std::abs(rechigros::game::EventUtils::speedAt(oldSpeed, 32.0) - 1.0) < 1e-6,
        "classic speed uses the ordinary easing even with cubic control points");
    require(std::abs(rechigros::game::EventUtils::speedAt(newSpeed, 32.0) - 0.25) < 1e-5,
        "modern speed evaluates its cubic control points");
    require(std::abs(oldLine.fillState(2.0, 1.5F).floorPosition - 64.0) < 1e-5,
        "classic speed integrates the declared linear ramp");
    require(std::abs(newLine.fillState(2.0, 1.5F).floorPosition - 25.80145141509092) < 0.01,
        "modern speed integrates the cubic ramp");
  }
  for (const auto dialect : {RpeDialect::Legacy, RpeDialect::Next}) {
    const auto chart = RpeChartParser::parse(std::string_view{R"({"META":{"RPEVersion":170},
      "BPMList":[{"bpm":60,"startTime":[0,0,1]}],"judgeLineList":[{"eventLayers":[{
        "alphaEvents":[{"startTime":[0,0,1],"endTime":[2,0,1],"start":-2,"end":-2}]
      }]}]})"}, {}, dialect);
    const auto state = chart.judgeLineList[0]->fillState(0.5, 1.5F);
    require(state.hideLine && state.hideNotes, "negative RPE alpha hides both the line and its notes");
  }
  require(std::abs(rechigros::game::Easing::apply(25, 0.25) - 0.47265625) < 1e-12,
      "RPE out-bounce uses the standard curve");
  require(std::abs(rechigros::game::Easing::apply(26, 0.25) - 0.02734375) < 1e-12,
      "RPE in-bounce uses the standard curve");
  require(std::abs(rechigros::game::Easing::apply(27, 0.25) - 0.1171875) < 1e-12,
      "RPE in-out-bounce agrees with its integral");

  std::cout << "All RPE compatibility tests passed\n";
  return 0;
}
