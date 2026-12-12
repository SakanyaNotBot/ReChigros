#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/game/EventUtils.hpp"
#include "rechigros/game/RpeNoiseArea.hpp"
#include "../src/chart/JsonSlice.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <stdexcept>

namespace {
using nlohmann::json;

void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

bool close(double first, double second, double epsilon = 1e-5) {
  return std::abs(first - second) <= epsilon;
}

json cropped(json from, json to, json shownFrom, json shownTo) {
  return {{"startTime", {2, 0, 1}}, {"endTime", {4, 0, 1}},
      {"start", std::move(shownFrom)}, {"end", std::move(shownTo)}, {"easingType", 1},
      {"customEasing", {{"curve", {{"version", 1}, {"nodes", json::array({
          {{"x", 0}, {"y", 0}, {"mode", "linear"}},
          {{"x", 1}, {"y", 1}, {"mode", "linear"}}})}}},
          {"domain", {0.25, 0.75}}, {"sourceStart", std::move(from)}, {"sourceEnd", std::move(to)}}}};
}

void verify(rechigros::game::Chart& chart) {
  auto& line = *chart.judgeLineList[0];
  const auto before = line.fillState(0.0, 1.5F);
  const auto middle = line.fillState(3.0, 1.5F);
  const auto after = line.fillState(6.0, 1.5F);
  require(close(before.alpha, 0.25), "cropped alpha holds its mapped initial value before the event");
  require(close(middle.alpha, 0.5), "alpha source endpoints are converted after the source override");
  require(close(after.alpha, 0.75), "cropped alpha holds its mapped final value");
  require(close(middle.xNorm, 1.0) && close(middle.yNorm, 0.0),
      "move source endpoints use the RPE width and height units");
  require(close(middle.scaleX, 1.0) && close(middle.scaleY, 2.0),
      "combined scale accepts a vector source pair");
  require(close(middle.colorR, 0.5) && close(middle.colorG, 64.0 / 255.0)
      && close(middle.colorB, 191.5 / 255.0), "color source channels convert from byte units");
  require(middle.text == "49", "cropped numeric text follows the unit-curve sample and integer truncation");
  require(after.text == "100", "numeric text holds its source endpoint after the event");
  require(close(middle.gifPosition, 0.5), "GIF source values retain their authored units");
  require(close(line.fillState(2.0, 1.5F).floorPosition, 32.0),
      "speed coverage uses the cropped curve's initial rate");
  require(close(middle.floorPosition, 56.0), "speed source endpoints are divided by 4.5 once");
  require(close(line.fillState(4.0, 1.5F).floorPosition, 96.0),
      "speed integrates the cropped domain in chart tick units");
  require(close(after.floorPosition, 192.0), "speed tail coverage holds the cropped final rate");
  const auto values = chart.prprEffects[0].variables.at("gain").evaluate(3.0);
  require(values.size() == 2 && close(values[0], 2.0) && close(values[1], 6.0),
      "shader vector source endpoints survive the parser");
  require(close(chart.rpeCamera.sample(1.0).x, 0.0)
      && close(chart.rpeCamera.sample(3.0).x, 100.0)
      && close(chart.rpeCamera.sample(6.0).x, 150.0),
      "camera source units and before-first defaults remain independent");
  const rechigros::game::RpeNoiseRuntime area(chart.rpeNoiseAreas[0]);
  require(close(area.sample(3.0).center.x, 100.0), "noise motion consumes the raw source endpoints");
}

} // namespace

int main() try {
  for (int prefix = 0; prefix < 64; ++prefix) {
    for (char symbol : std::string("{}[]\"")) {
      const std::string value = std::string(prefix, ' ') + symbol + std::string(64, 'x');
      require(rechigros::chart::json_slice::nextStructural(value, 0) == static_cast<std::size_t>(prefix),
          "structural scans locate each delimiter at every SIMD lane and alignment");
    }
    require(rechigros::chart::json_slice::nextStructural(std::string(prefix, ' '), 0) == static_cast<std::size_t>(prefix),
        "structural scans stop safely at short and full-width input boundaries");
  }
  for (int count = 0; count < 32; ++count) {
    const json value = std::string(count, '\\') + "\"[{}]text" + std::string(count, '\\');
    const auto text = value.dump();
    std::size_t closing = 0;
    require(rechigros::chart::json_slice::skipString(text, closing) && closing == text.size() - 1,
        "JSON string slices preserve escaped quotes and even or odd backslash runs");
    const auto document = json{{"notes", json::array({value})}, {"later", 3}}.dump();
    int members = 0;
    require(rechigros::chart::json_slice::forEachMember(document,
        [&](std::string_view key, std::size_t first, std::size_t last) {
          ++members;
          const auto child = json::parse(std::string_view(document).substr(first, last - first));
          require(key == "notes" ? child[0] == value : child == 3,
              "single-pass member ranges retain nested strings and following siblings");
        }) && members == 2, "single-pass object slicing visits every member once");
  }
  auto ordinary = rechigros::chart::RpeChartParser::parse(std::string_view(R"({
      "META":{"RPEVersion":170},"BPMList":[{"bpm":120,"startTime":[0,0,1]}],
      "judgeLineList":[{"eventLayers":[{"rotateEvents":[{"startTime":[0,0,1],"endTime":[2,0,1],
        "start":0,"end":90,"bezier":0,"bezierPoints":[0,0,1,0]}]}]}]})"));
  const auto& ordinaryEvent = ordinary.judgeLineList[0]->eventLayers[0].judgeLineRotateEvents[0];
  require(ordinaryEvent.bezierPoints.empty() && ordinaryEvent.bezierLut.empty()
      && close(ordinary.judgeLineList[0]->fillState(0.5, 1.5F).rotateDeg, 45),
      "disabled Bezier events keep linear playback without allocating control points");
  json layer = {{"alphaEvents", json::array({cropped(0, 255, 63.75, 191.25)})},
      {"moveXEvents", json::array({cropped(0, 1350, 337.5, 1012.5)})},
      {"moveYEvents", json::array({cropped(0, 900, 225, 675)})},
      {"speedEvents", json::array({cropped(0, 9, 2.25, 6.75)})}};
  json extended = {{"scaleEvents", json::array({cropped(json::array({0, 0}),
      json::array({2, 4}), json::array({0.5, 1}), json::array({1.5, 3}))})},
      {"colorEvents", json::array({cropped(json::array({0, 128, 255}), json::array({255, 0, 128}),
          json::array({63.75, 96, 223.25}), json::array({191.25, 32, 159.75}))})},
      {"textEvents", json::array({cropped("0%P%", "100%P%", "25%P%", "75%P%")})},
      {"gifEvents", json::array({cropped(0, 1, 0.25, 0.75)})}};
  json root = {{"META", {{"RPEVersion", 250}}},
      {"BPMList", json::array({{{"bpm", 60}, {"startTime", {0, 0, 1}}}})},
      {"judgeLineList", json::array({{{"eventLayers", json::array({layer})},
          {"extended", extended}, {"notes", json::array()}}})},
      {"effects", json::array({{{"shader", "/unit.glsl"}, {"line", 0}, {"start", {0, 0, 1}},
          {"end", {8, 0, 1}}, {"vars", {{"gain", json::array({cropped(json::array({0, 4}),
              json::array({4, 8}), json::array({1, 5}), json::array({3, 7}))})}}}}})},
      {"blockAreaList", json::array({{{"bottomLeft", {{"x", -50}, {"y", -50}}},
          {"topRight", {{"x", 50}, {"y", 50}}}, {"appearTime", {0, 0, 1}},
          {"disappearTime", {8, 0, 1}}, {"moveXEvents", json::array({cropped(0, 200, 50, 150)})}}})}};
  root["globalEvents"]["version"] = 1;
  auto& camera = root["globalEvents"]["types"]["spatial-camera/position"];
  camera["name"] = "Position";
  camera["source"] = {{"kind", "mod"}, {"id", "spatial-camera"},
      {"name", "Spatial Camera"}, {"author", "local"}, {"version", "1"}};
  camera["columns"]["x"] = {{"name", "x"}, {"valueType", "number"},
      {"events", json::array({cropped(0, 200, 50, 150)})}};
  auto text = root.dump();
  auto chart = rechigros::chart::RpeChartParser::parse(std::string_view(text));
  verify(chart);
  root["padding"] = std::string(1U << 20, 'x');
  text = root.dump();
  auto streamed = rechigros::chart::RpeChartParser::parse(std::string_view(text));
  verify(streamed);
  root.erase("padding");
  root["judgeLineList"][0]["padding"] = std::string(600000, 'x');
  root["judgeLineList"][0]["attachUI"] = "score";
  root["judgeLineList"][0]["extended"]["paintEvents"] = json::array({
      {{"shader", "/paint.glsl"}, {"order", 1}, {"startTime", {2, 0, 1}}, {"endTime", {4, 0, 1}}}});
  root["judgeLineList"].push_back(root["judgeLineList"][0]);
  text = root.dump();
  auto eventStreamed = rechigros::chart::RpeChartParser::parse(std::string_view(text));
  verify(eventStreamed);
  require(eventStreamed.judgeLineList.size() == 2 && eventStreamed.attachUiLineIndex[4] == 1,
      "parallel event lines preserve authored order and the last UI binding");
  require(eventStreamed.prprEffects.size() == 3 && eventStreamed.prprEffects[1].lineIndex == 0
      && eventStreamed.prprEffects[2].lineIndex == 1,
      "parallel event lines retain extended paint tracks and their owning line indices");
  require(eventStreamed.judgeLineList[0]->rotateWithFather && eventStreamed.judgeLineList[1]->rotateWithFather,
      "parallel event lines retain the declared version's parent rotation default");
  root["judgeLineList"][1]["eventLayers"][0]["alphaEvents"][0]["customEasing"]["curve"]["nodes"][1]["x"] = 0;
  bool invalidCurve = false;
  try {
    text = root.dump();
    (void)rechigros::chart::RpeChartParser::parse(std::string_view(text));
  } catch (const std::invalid_argument&) {
    invalidCurve = true;
  }
  require(invalidCurve, "parallel event-line failures propagate to the caller after workers finish");
  std::cout << "All RPE parser-unit tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
