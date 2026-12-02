#include "rechigros/game/BpmTimeline.hpp"
#include "rechigros/game/Event.hpp"
#include "rechigros/game/EventUtils.hpp"
#include "rechigros/game/RpeAnimationCurve.hpp"
#include "rechigros/game/RpeCamera.hpp"
#include "rechigros/game/RpeEventEasing.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Golden values below are precomputed by evaluating the reference animation-curve,
// event-easing, events and shader modules in memory; they are not derived from the
// formulas under test.

namespace {

void require(bool condition, const char* message) {
  if (!condition) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

bool close(double a, double b, double epsilon = 1e-6) { return std::abs(a - b) <= epsilon; }

// Relative tolerance that stays tight enough to reject a coarse parameter solve even
// when |y| reaches the legal handle limit of 10000.
bool closeRel(double a, double b, double rel = 1e-8) {
  return std::abs(a - b) <= rel * std::max(1.0, std::abs(b));
}

const double kXs[] = {0, 1e-9, 0.001, 0.02, 0.05, 0.1, 0.2, 0.299999, 0.3, 0.300001,
    0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95, 0.999, 1 - 1e-9, 1};
const double kRanges[][2] = {{0, 1}, {0, 0.5}, {0.25, 0.75}, {0.1, 0.9}, {0.4, 0.6}, {0, 0.4}};

const char* kLinear = R"({"version":1,"nodes":[{"x":0,"y":0,"mode":"linear"},{"x":1,"y":1,"mode":"linear"}]})";
const char* kHold = R"({"version":1,"nodes":[{"x":0,"y":0,"mode":"hold"},{"x":0.4,"y":0.7,"mode":"corner"},{"x":1,"y":1,"mode":"linear"}]})";
const char* kOver = R"({"version":1,"nodes":[{"x":0,"y":0,"mode":"corner","out":[0.02,9000]},{"x":0.3,"y":9500,"mode":"corner","in":[0.28,9500],"out":[0.32,9500]},{"x":0.6,"y":-8000,"mode":"corner","in":[0.58,-8000],"out":[0.62,-8000]},{"x":1,"y":1,"mode":"corner","in":[0.98,-3000]}]})";
const char* kAuto = R"({"version":1,"nodes":[{"x":0,"y":0,"mode":"auto"},{"x":0.35,"y":0.9,"mode":"smooth"},{"x":0.7,"y":0.2,"mode":"auto"},{"x":1,"y":1,"mode":"auto"}]})";
const char* kCorner = R"({"version":1,"nodes":[{"x":0,"y":0,"mode":"corner","out":[0.1,0.8]},{"x":0.5,"y":0.3,"mode":"corner","in":[0.3,0.1],"out":[0.7,0.9]},{"x":1,"y":1,"mode":"corner","in":[0.9,0.2]}]})";

const double linearValue[] = {0, 9.9998942459933460e-10, 0.00099999999974897925, 0.019999999999981807, 0.049999999999727152, 0.099999999999909051, 0.20000000000027282, 0.29999900000029817, 0.29999999999972715, 0.30000100000006569, 0.40000000000009095, 0.49999999999954525, 0.59999999999990905, 0.70000000000027285, 0.79999999999972715, 0.90000000000009095, 0.95000000000027285, 0.99900000000025102, 0.99999999900001058, 1};
const double linearIntegral[] = {0.50000000000000033, 0.12499999999977267, 0.24999999999977279, 0.40000000000009117, 0.099999999999909106, 0.080000000000036403};
const double holdValue[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.69999999999999996, 0.78472222222215759, 0.84444444444448985, 0.88749999999989759, 0.92222222222219186, 0.95694444444447857, 0.97690972222218342, 0.99950083194447892, 0.99999999950000529, 1};
const double holdIntegral[] = {0.52499999999999958, 0.074479166666595278, 0.28764105902786002, 0.42725694444453127, 0.15611111111118789, 0};
const double overValue[] = {0, 0.00045000751216460455, 379.65530506543587, 3196.2481469312593, 5159.7768841200696, 7004.8280112566408, 8849.3677144925459, 9499.9999995834623, 9500, 9499.9999854226571, 3866.1254758020855, -2366.1254758020850, -8000, -6713.5141697443851, -5124.8750000044338, -3235.6702376685048, -2054.9713685858628, -122.22305514518389, 0.99984994749108258, 1};
const double overIntegral[] = {482.08300000000190, 2969.0465413802285, -361.03906319451016, 201.13802537119545, -461.04654138028877, 2894.0465413802904};
const double autoValue[] = {0, 2.5714598515884598e-9, 0.0025779405246614644, 0.053891545189133770, 0.14256559766784890, 0.30379008746348141, 0.62623906705572829, 0.85539213410033055, 0.85539358600573190, 0.85539503789060856, 0.87077820139035333, 0.63283247364914508, 0.33675712043053241, 0.20000000000000001, 0.35498575498587620, 0.67749287749271814, 0.84921652421667404, 0.99732498518500456, 0.99999999733299771, 1};
const double autoIntegral[] = {0.53583333333333338, 0.30201745533370994, 0.28937700125835036, 0.43669314245842472, 0.12462884054715614, 0.22544647529347350};
const double cornerValue[] = {0, 8.0010067404242194e-9, 0.0079239570141522581, 0.13357607949583872, 0.26232524201874458, 0.36616352559503729, 0.38164245845897959, 0.31374141934888289, 0.31374070541606652, 0.31373999148519971, 0.26396805869980816, 0.29999999999999999, 0.50520195136742008, 0.57119652875459215, 0.57521105339701994, 0.62614131981820365, 0.73642207738635390, 0.99207602831755393, 0.99999999199899325, 1};
const double cornerIntegral[] = {0.44200000000000006, 0.15300000000000025, 0.19737264610468741, 0.34221353982767949, 0.068952740015352371, 0.12577801672422675};

const double scalarTrackTimes[] = {0.1, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0};
const double scalarTrack[] = {13.503778229786812, 13.503778229786812, 12.708163549190402, 13, 15.318737095438681, 15.755096736865886, 15.755096736865886};
const double scalarProgress[] = {0, 0.25, 0.5, 0.75, 1};
const double scalarNumeric[] = {13.503778229786812, 12.708163549190402, 13, 15.318737095438681, 15.755096736865886};
const double scalarIntegral[] = {0, 3.2672097825445547, 6.445141982810261, 10.03936425501125, 13.947452922093749};
const double scalarEasing[] = {0.35037782297868125, 0.27081635491904027, 0.3, 0.531873709543868, 0.5755096736865886};
const double noSourceTimes[] = {0.1, 0.5, 1.0, 1.5, 2.0};
const double noSourceTrack[] = {0.4102266937872088, 0.4102266937872088, 0.38, 0.5453058042119532, 0.5453058042119532};
const double fullTimes[] = {-0.5, 0, 0.5, 1.0, 1.5, 2.0, 3.0};
const double fullTrack[] = {5, 5, 7.53132989459658, 9, 9, 9, 9};
const double colorTimes[] = {0, 0.4, 1.0, 1.6, 2.0, 2.5};
const double colorTrack[][3] = {{10, 20, 30}, {36.123346041710604, 46.123346041710604, 56.123346041710604}, {40, 50, 60}, {40, 50, 60}, {40, 50, 60}, {40, 50, 60}};
const double textTimes[] = {0, 0.4, 1.0, 1.6, 2.0};
const char* textTrack[] = {"10", "31", "90", "90", "90"};
const double holdTimes[] = {0, 0.4, 0.79999, 0.8, 0.80001, 1.2, 2.0};
const double holdTrack[] = {0, 0.7, 0.9222188888888201, 0.9222222222221919, 0.9222255555555636, 1, 1};
const double speedDistTimes[] = {0, 0.5, 1, 1.5, 2, 2.5, 3, 3.5, 4, 4.5, 5, 6};
const double speedDist[] = {0, 0.5, 1, 1.8020169960954817, 2.814936449873913, 4.314936449873914, 5.814936449873914, 7.314936449873914, 8.814936449873914, 10.314936449873914, 11.814936449873914, 14.814936449873914};
const double speedValueTimes[] = {0, 1, 2, 2.5, 3, 3.5, 4, 5, 6};
const double speedValue[] = {1, 1.7632849169179592, 3, 3, 3, 3, 3, 3, 3};

std::shared_ptr<const rechigros::game::RpeAnimationCurve> compile(const char* text) {
  return rechigros::game::RpeAnimationCurve::compile(nlohmann::json::parse(text));
}

void checkCurve(const char* name, const char* text, const double* value, const double* integral) {
  const auto curve = compile(text);
  require(curve != nullptr, name);
  for (std::size_t i = 0; i < std::size(kXs); ++i) {
    require(closeRel(curve->value(kXs[i]), value[i]), "curve value mismatch");
  }
  for (std::size_t i = 0; i < std::size(kRanges); ++i) {
    require(closeRel(curve->integral(kRanges[i][0], kRanges[i][1]), integral[i]), "curve integral mismatch");
  }
}

bool throwsInvalid(const std::function<void()>& body) {
  try { body(); } catch (const std::invalid_argument&) { return true; } catch (...) { return false; }
  return false;
}

} // namespace

int main() {
  using namespace rechigros::game;

  // Curve sampling and exact integration across every node mode, including a legal
  // curve whose handles reach |y| = 9500 (the coarse-solve worst case).
  checkCurve("linear", kLinear, linearValue, linearIntegral);
  checkCurve("hold", kHold, holdValue, holdIntegral);
  checkCurve("over", kOver, overValue, overIntegral);
  checkCurve("auto", kAuto, autoValue, autoIntegral);
  checkCurve("corner", kCorner, cornerValue, cornerIntegral);
  require(closeRel(compile(kOver)->value(0.00024), 102.89942448185600), "overshoot worst-case precision");
  require(closeRel(compile(kOver)->value(0.0001), 44.067100907047788), "overshoot steep precision");

  // The shared cache returns one compiled object per distinct node payload.
  require(compile(kCorner).get() == compile(kCorner).get(), "cache identity");
  require(compile(kCorner).get() != compile(kAuto).get(), "cache distinct");
  require(RpeAnimationCurve::compile(nlohmann::json::parse(R"({"version":2,"nodes":[]})")) == nullptr, "invalid version rejected");
  require(RpeAnimationCurve::compile(nlohmann::json::parse(R"({"version":1,"nodes":[{"x":0,"y":0},{"x":0.5,"y":0.5}]})")) == nullptr, "bad endpoints rejected");

  // Typed source readers: borrowed, optional-safe, and strict about malformed pairs.
  const auto scalarEvent = nlohmann::json::parse(std::string(R"({"customEasing":{"curve":)") + kCorner
      + R"(,"sourceStart":10,"sourceEnd":20}})");
  double s = 0, e = 0;
  require(rpeCustomScalar(scalarEvent, s, e) && close(s, 10) && close(e, 20), "scalar source read");
  require(!rpeCustomScalar(nlohmann::json::parse("{}"), s, e), "absent source");
  require(!rpeCustomScalar(nlohmann::json::parse(R"({"customEasing":null})"), s, e), "null custom easing");
  require(throwsInvalid([&] { rpeCustomScalar(nlohmann::json::parse(R"({"customEasing":{"sourceStart":1}})"), s, e); }), "unpaired source rejected");
  require(throwsInvalid([&] { rpeCustomScalar(nlohmann::json::parse(R"({"customEasing":{"sourceStart":1,"sourceEnd":"x"}})"), s, e); }), "mixed source types rejected");
  require(throwsInvalid([&] { rpeCustomScalar(nlohmann::json::parse(R"({"customEasing":{"sourceStart":[1,2],"sourceEnd":[3,4]}})"), s, e); }), "vector source on scalar track rejected");
  std::array<double, 4> vs{}, ve{};
  const auto vecEvent = nlohmann::json::parse(R"({"customEasing":{"sourceStart":[10,20,30],"sourceEnd":[40,50,60]}})");
  require(rpeCustomVector(vecEvent, 3, vs, ve) && close(vs[0], 10) && close(ve[2], 60), "vector source read");
  require(throwsInvalid([&] { rpeCustomVector(vecEvent, 2, vs, ve); }), "vector length mismatch rejected");
  std::string ts, te;
  require(rpeCustomString(nlohmann::json::parse(R"({"customEasing":{"sourceStart":"a","sourceEnd":"b"}})"), ts, te) && ts == "a" && te == "b", "string source read");
  // Readers validate the source pair only; curve/domain validity belongs to parseRpeCustomCurve.
  const auto badCurveGoodSource = nlohmann::json::parse(R"({"customEasing":{"curve":{"version":9},"sourceStart":1,"sourceEnd":2}})");
  require(rpeCustomScalar(badCurveGoodSource, s, e), "reader does not compile curve");
  EasingSpec spec;
  require(throwsInvalid([&] { parseRpeCustomCurve(spec, badCurveGoodSource); }), "invalid curve throws");
  const auto badDomain = nlohmann::json::parse(std::string(R"({"customEasing":{"curve":)") + kCorner
      + R"(,"domain":[0.8,0.2]}})");
  require(throwsInvalid([&] { parseRpeCustomCurve(spec, badDomain); }), "invalid domain throws");
  parseRpeCustomCurve(spec, scalarEvent);
  require(spec.customCurve != nullptr && close(spec.customDomainLeft, 0) && close(spec.customDomainRight, 1), "curve compiled into spec");

  // Cropped-domain scalar track: interpolation uses the raw source endpoints while the
  // value held before/after the event uses the curve at the domain edges.
  const auto corner = compile(kCorner);
  LineEvent cropped;
  cropped.startTime = 0.5; cropped.endTime = 1.5;
  cropped.start = 10; cropped.end = 20;
  cropped.customCurve = corner; cropped.customDomainLeft = 0.25; cropped.customDomainRight = 0.75;
  const std::vector<LineEvent> croppedEvents{cropped};
  for (std::size_t i = 0; i < std::size(scalarTrackTimes); ++i) {
    require(close(EventUtils::getEventVal(scalarTrackTimes[i], croppedEvents), scalarTrack[i]), "cropped scalar track");
  }
  LineEvent noSource;
  noSource.startTime = 0.5; noSource.endTime = 1.5;
  noSource.start = 0.2; noSource.end = 0.8;
  noSource.customCurve = corner; noSource.customDomainLeft = 0.25; noSource.customDomainRight = 0.75;
  const std::vector<LineEvent> noSourceEvents{noSource};
  for (std::size_t i = 0; i < std::size(noSourceTimes); ++i) {
    require(close(EventUtils::getEventVal(noSourceTimes[i], noSourceEvents), noSourceTrack[i]), "cropped track without source");
  }
  LineEvent full;
  full.startTime = 0; full.endTime = 1;
  full.start = 5; full.end = 9;
  full.customCurve = compile(kAuto);
  const std::vector<LineEvent> fullEvents{full};
  for (std::size_t i = 0; i < std::size(fullTimes); ++i) {
    require(close(EventUtils::getEventVal(fullTimes[i], fullEvents), fullTrack[i]), "full-domain track");
  }

  // Instantaneous easing, numeric value and floor integral of one cropped speed event.
  SpeedEvent speed;
  speed.startTime = 0; speed.endTime = 1;
  speed.value = 10; speed.endValue = 20; speed.type = 1;
  speed.customCurve = corner; speed.customDomainLeft = 0.25; speed.customDomainRight = 0.75;
  std::vector<SpeedEvent> speedEvents{speed};
  EventUtils::initSpeedEvents(speedEvents);
  for (std::size_t i = 0; i < std::size(scalarProgress); ++i) {
    const double p = scalarProgress[i];
    require(close(EventUtils::applyEasing(p, speedEvents[0]), scalarEasing[i]), "custom easing value");
    require(close(EventUtils::speedAt(speedEvents, p), scalarNumeric[i]), "custom instantaneous speed");
    require(close(EventUtils::getFloorPosition(p, speedEvents), scalarIntegral[i]), "custom floor integral");
  }

  // Multi-event speed track: constant head, cropped custom ramp, constant tail.
  std::vector<SpeedEvent> multi(3);
  multi[0].startTime = 0; multi[0].endTime = 1; multi[0].value = 1; multi[0].endValue = 1; multi[0].type = 1;
  multi[1].startTime = 1; multi[1].endTime = 2; multi[1].value = 1; multi[1].endValue = 3; multi[1].type = 1;
  multi[1].customCurve = corner; multi[1].customDomainLeft = 0.2; multi[1].customDomainRight = 0.8;
  multi[2].startTime = 2; multi[2].endTime = 3; multi[2].value = 3; multi[2].endValue = 3; multi[2].type = 1;
  EventUtils::initSpeedEvents(multi);
  for (std::size_t i = 0; i < std::size(speedDistTimes); ++i) {
    require(close(EventUtils::getFloorPosition(speedDistTimes[i], multi), speedDist[i], 1e-5), "speed distance");
  }
  for (std::size_t i = 0; i < std::size(speedValueTimes); ++i) {
    require(close(EventUtils::speedAt(multi, speedValueTimes[i]), speedValue[i], 1e-5), "speed instantaneous");
  }

  // Color vector source interpolates per channel and holds the effective end afterwards.
  ColorEvent color;
  color.startTime = 0; color.endTime = 1;
  color.startR = 10; color.startG = 20; color.startB = 30;
  color.endR = 40; color.endG = 50; color.endB = 60;
  color.customCurve = compile(kAuto);
  const std::vector<ColorEvent> colorEvents{color};
  for (std::size_t i = 0; i < std::size(colorTimes); ++i) {
    std::array<float, 3> out{};
    require(EventUtils::getColorVal(colorTimes[i], colorEvents, out), "color sampled");
    for (std::size_t c = 0; c < 3; ++c) {
      require(close(out[c], colorTrack[i][c], 1e-3), "color channel");
    }
  }

  // Text string source drives the numeric marker interpolation and holds the end text.
  TextEvent text;
  text.startTime = 0; text.endTime = 1;
  text.text = "%P%10"; text.endText = "%P%90"; text.hasEndText = true;
  text.customCurve = corner;
  const std::vector<TextEvent> textEvents{text};
  for (std::size_t i = 0; i < std::size(textTimes); ++i) {
    std::string out;
    require(EventUtils::getTextVal(textTimes[i], textEvents, out), "text sampled");
    require(out == textTrack[i], "text value");
  }

  // Hold mode jumps at the segment boundary and integrates the flat span exactly.
  LineEvent holdEvent;
  holdEvent.startTime = 0; holdEvent.endTime = 1;
  holdEvent.start = 0; holdEvent.end = 1;
  holdEvent.customCurve = compile(kHold);
  const std::vector<LineEvent> holdEvents{holdEvent};
  for (std::size_t i = 0; i < std::size(holdTimes); ++i) {
    require(close(EventUtils::getEventVal(holdTimes[i], holdEvents), holdTrack[i], 1e-5), "hold jump track");
  }

  // Camera: defaults without events, custom source curve on the position axis.
  const auto timeline = std::make_shared<BpmTimeline>(
      std::vector<double>{0}, std::vector<double>{60}, std::vector<double>{0});
  const auto defaultCamera = RpeCamera::parse("", timeline);
  const auto defaultFrame = defaultCamera.sample(0);
  require(!defaultFrame.active && close(defaultFrame.z, 1000), "camera default");
  const std::string cameraJson =
      std::string(R"({"version":1,"types":{"spatial-camera/position":{"columns":{"x":{"events":[)")
      + R"({"startTime":0.5,"endTime":1.5,"start":0.2,"end":0.8,"easingType":1,"customEasing":{"curve":)"
      + kCorner
      + R"(,"domain":[0.25,0.75],"sourceStart":10,"sourceEnd":20}}]}}}}})";
  const auto camera = RpeCamera::parse(cameraJson, timeline);
  require(camera.available(), "camera available");
  require(close(camera.sample(0.1).x, 0), "camera before first event holds fallback");
  for (std::size_t i = 1; i < std::size(scalarTrackTimes); ++i) {
    require(close(camera.sample(scalarTrackTimes[i]).x, scalarTrack[i], 1e-5), "camera custom curve");
  }

  // Ordinary events without a custom payload keep their authored endpoints exactly.
  LineEvent ordinary;
  ordinary.startTime = 0; ordinary.endTime = 1; ordinary.start = 3; ordinary.end = 7;
  const std::vector<LineEvent> ordinaryTrack{ordinary};
  require(close(EventUtils::getEventVal(-1, ordinaryTrack), 0), "ordinary before head");
  require(close(EventUtils::getEventVal(2, ordinaryTrack), 7), "ordinary after tail");
  require(close(EventUtils::getEventVal(0.5, ordinaryTrack), 5), "ordinary linear midpoint");
  std::vector<SpeedEvent> constant(1);
  constant[0].startTime = 0; constant[0].endTime = 1; constant[0].value = 2; constant[0].endValue = 2; constant[0].type = 1;
  EventUtils::initSpeedEvents(constant);
  require(close(EventUtils::speedAt(constant, 5), 2), "ordinary constant speed");
  require(close(EventUtils::getFloorPosition(5, constant), 10), "ordinary constant distance");

  std::cout << "RpeCurveTests PASS\n";
  return 0;
}
