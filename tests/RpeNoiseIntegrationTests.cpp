#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "rechigros/render/GameRenderer.hpp"
#include "rechigros/render/scene/LinePass.hpp"
#include "rechigros/render/scene/Transition.hpp"
#include "rechigros/game/Chart.hpp"
#include "rechigros/game/ClickEffectItem.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/fx/BlockCompositePass.hpp"
#include "rechigros/render/gl/Framebuffer.hpp"
#include "rechigros/render/gl/ShaderProgram.hpp"
#include "rechigros/render/gl/Texture.hpp"
#include "../src/render/fx/RpeNoiseMaterial.hpp"
#include "TestScratch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace gl = rechigros::render::gl;
namespace fx = rechigros::render::fx;

void check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

rechigros::game::RpeNoiseArea area() {
  rechigros::game::RpeNoiseArea result;
  result.left = -400; result.right = 100;
  result.bottom = -50; result.top = 300;
  result.appear = 0; result.disappear = 10;
  result.intervals.push_back({0, 10, 0.5});
  return result;
}

void write(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary);
  output << content;
  check(static_cast<bool>(output), "noise fixture writes");
}

std::vector<std::uint8_t> pixels(gl::Texture& texture) {
  GLuint framebuffer{};
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id(), 0);
  check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "noise readback target is complete");
  std::vector<std::uint8_t> result(static_cast<std::size_t>(texture.width()) * texture.height() * 4);
  glReadPixels(0, 0, texture.width(), texture.height(), GL_RGBA, GL_UNSIGNED_BYTE, result.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &framebuffer);
  return result;
}
} // namespace

void rpeNoiseCoverageTests() {
  const auto coverage = fx::buildRpeNoiseCoverage(256, 128, {area()}, "default", 1,
      32, 10, 192, 108, true, nullptr, 1, nullptr, 256, 128);
  double xSum = 0, ySum = 0, count = 0;
  for (int y = 0; y < coverage.height; ++y) for (int x = 0; x < coverage.width; ++x) {
    if ((coverage.skin[(static_cast<std::size_t>(y) * coverage.width + x) * 4] & 1) == 0) continue;
    xSum += x + 0.5; ySum += y + 0.5; ++count;
  }
  check(count > 0 && std::abs(xSum / count - (32 + 96 - 150.0 * 192 / 1350)) < 1,
      "wide-stage coverage retains its framebuffer horizontal origin");
  check(std::abs(ySum / count - (10 + 54 - 125.0 * 108 / 900)) < 1,
      "wide-stage coverage retains its framebuffer vertical origin");
}

void rpeNoiseIntegrationTests() {
  const auto root = rechigros::test::scratchDirectory("rpe-noise-integration");
  const auto skin = root / "skin";
  write(skin / "config.json", R"({"padding":8,"targets":{"trail":{"format":"rgba8","noClear":true}},
    "passes":[{"shader":"add.glsl","output":"trail","inputs":{"previous":"trail"}},
      {"shader":"main.glsl","output":"$screen","inputs":{"trailTexture":"trail"}}]})");
  write(skin / "add.glsl", R"(precision highp float;
varying vec2 uv;
uniform sampler2D previous;
void main(){gl_FragColor=vec4(texture2D(previous,uv).r+0.125,0.,0.,1.);})");
  write(skin / "main.glsl", R"(precision highp float;
varying vec2 uv;
uniform sampler2D screenTexture;
uniform sampler2D blockMask;
uniform sampler2D trailTexture;
void main(){float bit=mod(floor(texture2D(blockMask,uv).r*255.+0.5),2.);
 gl_FragColor=mix(texture2D(screenTexture,uv),vec4(texture2D(trailTexture,uv).r,0.,0.,1.),bit);})");
  const auto assets = std::filesystem::u8path(RECHIGROS_TEST_ASSET_ROOT);
  std::array<std::uint8_t, 4> texel{127, 127, 127, 255};
  gl::Texture map;
  check(map.uploadRgba(1, 1, texel.data()), "noise material map uploads");
  fx::RpeNoisePass pass;
  std::vector<rechigros::game::RpeNoiseLayer> layers(1);
  layers[0].skin = "skin";
  check(pass.prepare(root, layers, assets, &map, &map, &map), "noise pass prepares its material and skin");
  int width = 256, height = 128;
  pass.resize(width, height);
  gl::Framebuffer scene;
  const auto resetScene = [&]() {
    check(scene.resize(width, height), "noise scene allocates");
    scene.bind();
    glDisable(GL_SCISSOR_TEST); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.25F, 0.5F, 0.75F, 1); glClear(GL_COLOR_BUFFER_BIT);
  };
  const std::vector<rechigros::game::RpeNoiseArea> areas{area()};
  const auto render = [&](double time) {
    resetScene();
    auto* underlay = pass.draw(scene.color(), areas, layers, time, 32, 10, 192, 108, true, {}, nullptr, 1, 1);
    check(underlay != nullptr, "noise underlay returns an image");
    auto* result = pass.draw(*underlay, areas, layers, time, 32, 10, 192, 108, true, {}, nullptr, 1, 2);
    check(result != nullptr && result->width() == width && result->height() == height,
        "stage-local skin returns a full-frame composite");
    return pixels(*result);
  };
  resetScene();
  const auto original = pixels(scene.color());
  const auto first = render(1);
  const auto repeated = render(1);
  check(first == repeated, "a padded noClear skin freezes its history during same-time underlay/composite redraws");
  const auto inside = static_cast<std::size_t>((height - 49) * width + 106) * 4;
  check(first[inside] >= 30 && first[inside] <= 34 && first[inside + 1] == 0,
      "an asymmetric stage-local mask colors the expected framebuffer pixel");
  check(std::equal(first.begin(), first.begin() + 4, original.begin()),
      "stage-local capture preserves the sidebars");
  const auto advanced = render(1.1);
  check(advanced[inside] > first[inside] + 25, "advancing time accumulates a noClear target once");
  check(render(1) == first, "seeking backwards resets the target history");
  width = 320; height = 160; pass.resize(width, height);
  const auto resized = render(1.2);
  check(resized.size() == static_cast<std::size_t>(width) * height * 4,
      "noise output follows framebuffer resizing");

  write(root / "invalid" / "main.glsl", "void main(){not valid GLSL;}\n");
  layers[0].skin = "invalid";
  check(pass.prepare(root, layers, assets, &map, &map, &map), "an invalid skin keeps the fallback material available");
  resetScene();
  glViewport(3, 4, 17, 19); glEnable(GL_SCISSOR_TEST); glScissor(5, 6, 11, 13);
  glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
  auto* fallback = pass.draw(scene.color(), areas, layers, 1, 32, 10, 192, 108, true, {});
  check(fallback != nullptr, "an invalid shader falls back without losing the frame");
  GLint viewport[4]{}, scissor[4]{}; GLboolean colorMask[4]{};
  glGetIntegerv(GL_VIEWPORT, viewport); glGetIntegerv(GL_SCISSOR_BOX, scissor);
  glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  check(viewport[0] == 3 && viewport[1] == 4 && viewport[2] == 17 && viewport[3] == 19,
      "noise fallback restores the viewport");
  check(glIsEnabled(GL_SCISSOR_TEST) && scissor[0] == 5 && scissor[1] == 6 && scissor[2] == 11 && scissor[3] == 13,
      "noise fallback restores scissoring");
  check(colorMask[0] && !colorMask[1] && colorMask[2] && !colorMask[3],
      "noise fallback restores the color write mask");
  check(glGetError() == GL_NO_ERROR, "noise capture, history and fallback leave no GL error");
  glDisable(GL_SCISSOR_TEST); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  pass.release();

  write(root / "touch" / "main.glsl", R"(precision highp float;
    uniform int touchCount;
    void main(){gl_FragColor=vec4(float(touchCount)/4.,0.,0.,1.);})");
  layers[0].skin = "touch";
  width = 256; height = 128;
  const auto prepareTouches = [&]() {
    check(pass.prepare(root, layers, assets, &map, &map, &map), "touch admission shader prepares");
    pass.resize(width, height);
  };
  const auto touchFrame = [&](const std::vector<rechigros::game::RpeNoiseArea>& shapes,
      double time, const std::vector<fx::RpeNoiseTouch>& touches, float reveal = 1.0F) {
    resetScene();
    pass.updateTouches(touches, time, layers);
    auto* result = pass.draw(scene.color(), shapes, layers, time, 32, 10, 192, 108, true,
        touches, nullptr, 1, 3, reveal);
    check(result != nullptr, "touch admission draws");
    return pixels(*result)[static_cast<std::size_t>((height - 64) * width + 128) * 4];
  };
  prepareTouches();
  check(touchFrame(areas, 1.0, {{-1, 220, 100}}) == 0 && !pass.hasTouchFeedback(),
      "a new pointer outside every active area has no red noise feedback");
  check(touchFrame(areas, 1.1, {{-1, 106, 49}}) >= 63 && pass.hasTouchFeedback(),
      "a negative mouse id entering an active area receives noise feedback");
  check(touchFrame(areas, 1.15, {{-1, 220, 100}}) >= 63,
      "an admitted held pointer retains its feedback when it moves outside");
  check(touchFrame(areas, 1.2, {}) >= 63 && touchFrame(areas, 1.31, {}) == 0 && !pass.hasTouchFeedback(),
      "released feedback fades and retires during area gaps");
  auto inverse = area();
  inverse.invert = true;
  inverse.left = -220; inverse.right = -80; inverse.bottom = 80; inverse.top = 170;
  const std::vector<rechigros::game::RpeNoiseArea> hole{area(), inverse};
  prepareTouches();
  check(touchFrame(hole, 1.0, {{7, 106, 49}}) == 0,
      "a subtract hole cannot admit a new noise pointer");
  auto warning = area();
  warning.intervals.front().start = 5;
  prepareTouches();
  check(touchFrame({warning}, 1.0, {{7, 106, 49}}) == 0,
      "an inactive warning does not swallow or admit a new pointer");
  prepareTouches();
  check(touchFrame(areas, 1.0, {{-1, 117, 56.5F}}, 0.5F) >= 63,
      "revealed noise admission inversely maps the scaled authored area");
  pass.release();
  check(glGetError() == GL_NO_ERROR, "touch filtering leaves no GL error");

  {
    // Remove sparks from the measurement so the red channel isolates the
    // appearance ramp and the single, additive ready pulse.
    gl::Texture black;
    const std::array<std::uint8_t, 4> zero{0, 0, 0, 255};
    check(black.uploadRgba(1, 1, zero.data()), "blank spark map uploads");
    layers[0].skin.clear();
    layers[0].parameters["shineSpeed"] = {0.0F};
    auto ready = warning;
    ready.intervals.front().start = 1.0;
    ready.intervals.front().readyFlash = 1.0;
    const auto red = [&](const std::vector<rechigros::game::RpeNoiseArea>& shapes, double time) {
      check(pass.prepare(root, layers, assets, &map, &black, &map), "default warning material prepares");
      pass.resize(width, height);
      return touchFrame(shapes, time, {});
    };
    const int base = red({ready}, 0.0);
    check(base == 64 && std::abs(red({warning}, 0.25) - (base + 25)) <= 1,
        "packed warnings start transparent and fade over half a second");
    check(std::abs(red({ready}, 0.25) - (base + 27)) <= 1 &&
        std::abs(red({ready}, 0.5) - (base + 81)) <= 1,
        "ready multiplies the two fading camera masks and adds one squared pulse");
    auto inverted = ready;
    inverted.invert = true;
    check(red({inverted}, 0.5) == red({ready}, 0.5) && red({ready, inverted}, 0.5) == base &&
        red({inverted, inverted}, 0.5) == base, "fully shown packed subtracts respect the stencil result");
    check(red({inverted}, 0.125) > base && red({inverted}, 0.125) < red({inverted}, 0.5),
        "a fading subtract uses the ready-specific green weight");
    layers[0].parameters.clear();
    pass.release();

    fx::BlockCompositePass blocks;
    check(blocks.prepare(assets, &map, &black, &map), "zone material prepares");
    blocks.resize(327, 181);
    check(blocks.mask(1).width() == 40 && blocks.mask(1).height() == 22 &&
        blocks.effectTarget().width() == 80 && blocks.effectTarget().height() == 44,
        "odd drawable sizes double the integer camera grid for the outline");
    blocks.release();
  }

  {
    std::ifstream source(assets / "noise_skins/NoiseField/composeDisabled.glsl", std::ios::binary);
    const std::string compose((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>());
    check(!compose.empty(), "warning compositor source loads");
    write(root / "warning" / "composeDisabled.glsl", compose);
    write(root / "warning" / "config.json", R"({"padding":0,"blockMask":{"scaleX":0.125,"scaleY":0.125},
      "passes":[{"shader":"composeDisabled.glsl","output":"$screen"}]})");
    layers[0].skin = "warning";
    prepareTouches();
    const std::vector<rechigros::game::RpeNoiseArea> shapes{warning};
    const int transparent = touchFrame(shapes, 0.0, {});
    const int quarter = touchFrame(shapes, 0.125, {});
    const int half = touchFrame(shapes, 0.25, {});
    const int opaque = touchFrame(shapes, 0.5, {});
    check(transparent == 0 && std::abs(quarter - 64) <= 1 && std::abs(half - 128) <= 1 && opaque == 255,
        "the GPU warning compositor consumes the full half-second appearance weight");
    check(touchFrame(shapes, 0.125, {}) == quarter,
        "seeking restores the GPU warning fade without retaining a later opacity");
    auto subtract = warning;
    subtract.invert = true;
    for (int count : {1, 2, 3}) {
      const std::vector<rechigros::game::RpeNoiseArea> subtracts(static_cast<std::size_t>(count), subtract);
      prepareTouches();
      for (double time : {0.0, 0.125, 0.25, 0.5}) {
        const int actual = touchFrame(subtracts, time, {});
        const float green = std::min(1.0, std::round(time / 0.5 * 0.1 * 255.0) * count / 255.0);
        const auto post = fx::BlockCompositePass::disabledSubtract(count == 1 ? 0.1F : 0.2F, green);
        const int expected = static_cast<int>(std::lround(post[0] * post[1] * 255.0F));
        check(std::abs(actual - expected) <= 1,
            "subtract appearance computes its green weight before the normalized target clamps coverage");
      }
    }
    pass.release();
  }

  {
    rechigros::render::GameRenderer renderer;
    check(renderer.initialize(assets), "practice regression renderer initializes");
    renderer.resize(321, 181);
    rechigros::game::Chart chart;
    std::mt19937 random(7);
    for (double time : {1.0, 2.0, 3.0}) chart.clickEffectsSorted.emplace_back(nullptr, time, random);
    renderer.resetJudgementEffects(&chart, 2.0);
    rechigros::render::RenderFrameInput input;
    input.chartTimeSec = 2.0;
    input.playheadSec = 2.0;
    input.visualTimeSec = 10.0;
    input.lowResolutionMode = true;
    input.practice.autoPlay = true;
    input.hud.visible = false;
    input.pause.mode = rechigros::render::PauseMode::Menu;
    input.pause.elapsedSec = 1;
    renderer.prepareGameplayFrame(input);
    check(renderer.beginCapture(input, &chart, 321, 181), "practice capture begins at an odd low-resolution size");
    std::vector<std::uint8_t> frame;
    check(renderer.captureFrame(input, &chart, nullptr, frame), "practice frozen frame captures");
    check(std::none_of(chart.clickEffectsSorted.begin(), chart.clickEffectsSorted.end(),
        [](const auto& item) { return item.animStartCached; }),
        "the actual pause backdrop recursion cannot activate seek-boundary feedback");
    input.pause.mode = rechigros::render::PauseMode::None;
    check(renderer.captureFrame(input, &chart, nullptr, frame), "practice resume frame captures");
    check(!chart.clickEffectsSorted[0].animStartCached && chart.clickEffectsSorted[1].animStartCached &&
        !chart.clickEffectsSorted[2].animStartCached,
        "a target reset made before chart preparation survives the first actual render");
    check(frame.size() == 321U * 181U * 4U, "low-resolution capture retains the requested presentation size");
    renderer.endCapture();
    renderer.render(input, &chart);
    check(glGetError() == GL_NO_ERROR, "low-resolution pause, capture and restore leave no GL error");
    renderer.shutdown();
  }
  {
    std::string image = "P6\n2 2\n255\n";
    for (int i = 0; i < 4; ++i) image.append({char(80), char(120), char(160)});
    write(root / "outro.ppm", image);
    rechigros::render::GameRenderer renderer;
    check(renderer.initialize(assets), "outro regression renderer initializes");
    renderer.setBackgroundImage(root / "outro.ppm");
    rechigros::game::Chart chart;
    chart.rpeFormat = true;
    chart.rpeDialect = rechigros::game::RpeDialect::Next;
    rechigros::game::PrprEffect effect;
    effect.shader = "outro-test";
    effect.startTime = 0; effect.endTime = 100; effect.global = true;
    chart.prprEffects.push_back(effect);
    chart.prprShaderSources[effect.shader] = R"(precision highp float;
      uniform sampler2D screenTexture;
      uniform float coverage;
      void main(){gl_FragColor=vec4(0.,0.,0.,coverage);})";
    rechigros::render::RenderFrameInput input;
    input.chartTimeSec = input.playheadSec = input.visualTimeSec = 2;
    input.backgroundDim = 0.6F;
    input.hud.visible = false;
    input.transition.inOutro = true;
    check(renderer.beginCapture(input, &chart, 321, 181), "outro regression capture begins");
    const auto capture = [&](bool disableShader) {
      input.disableChartShader = disableShader;
      std::vector<std::uint8_t> frame;
      for (int i = 0; i < 3; ++i) {
        check(renderer.captureFrame(input, &chart, nullptr, frame), "outro frame captures");
      }
      return frame;
    };
    for (bool low : {false, true}) {
      input.lowResolutionMode = low;
      for (float coverage : {0.0F, 0.25F, 1.0F}) {
        chart.prprEffects.front().variables["coverage"].values = {coverage};
        input.transition.outroElapsedSec = rechigros::render::scene::OUTRO_DURATION_SEC;
        const auto background = capture(true);
        const auto view = renderer.backdropView(root / "outro.ppm");
        check(view.texture != 0 && view.width > 0 && view.height > 0 &&
            renderer.backdropView(root / "different.ppm").texture == 0,
            "the result page can borrow only its matching prepared gameplay backdrop");
        for (float elapsed : {0.0F, 0.3F, rechigros::render::scene::OUTRO_SCENERY_START_SEC,
            1.0F, 1.2F, rechigros::render::scene::OUTRO_DURATION_SEC}) {
          input.transition.outroElapsedSec = elapsed;
          check(background[static_cast<std::size_t>(90 * 321 + 160) * 4] > 20,
              "outro regression uses a visible illustration rather than a black fallback");
          glBlendColor(0.2F, 0.3F, 0.4F, 0.6F);
          const auto faded = capture(false);
          const float weight = 1.0F - rechigros::render::scene::outroBackdropAlpha(true, elapsed);
          int maximum = 0;
          for (std::size_t i = 0; i < faded.size(); ++i) {
            if (i % 4 == 3) continue;
            maximum = std::max(maximum, std::abs(static_cast<int>(faded[i]) -
                static_cast<int>(std::lround(background[i] * weight))));
          }
          check(maximum <= 2, "the finished shader fades to the original backdrop independently of its alpha and resolution");
          GLfloat blendColor[4]{};
          glGetFloatv(GL_BLEND_COLOR, blendColor);
          check(std::abs(blendColor[0] - 0.2F) < 1e-6F && std::abs(blendColor[3] - 0.6F) < 1e-6F,
              "outro composition restores the constant blend color");
        }
      }
    }
    renderer.endCapture();
    renderer.shutdown();
    glBlendColor(0, 0, 0, 0);
    check(glGetError() == GL_NO_ERROR, "outro composition leaves no GL error");
  }
  {
    using namespace rechigros::render::scene;
    rechigros::render::GameRenderer renderer;
    check(renderer.initialize(assets), "official line outro renderer initializes");
    renderer.setBackgroundImage(root / "outro.ppm");
    rechigros::game::Chart chart;
    chart.formatVersion = 1;
    auto line = std::make_unique<rechigros::game::JudgeLine>();
    line->isCover = true;
    auto& alpha = line->judgeLineDisappearEvents.emplace_back();
    alpha.endTime = 10000;
    alpha.start = alpha.end = 0.75;
    chart.judgeLineList.push_back(std::move(line));
    chart.prepareRuntime();

    constexpr int width = 320, height = 180;
    rechigros::render::RenderFrameInput input;
    input.chartTimeSec = input.playheadSec = input.visualTimeSec = 2;
    input.backgroundDim = 0.6F;
    input.judgeLineWidth = 2.0F;
    input.hud.visible = false;
    input.transition.inOutro = true;
    for (bool low : {false, true}) {
      for (bool antialias : {false, true}) {
        input.lowResolutionMode = low;
        input.antialias = antialias;
        check(renderer.beginCapture(input, &chart, width, height), "official outro capture begins");
        const auto measureLine = [&](float progress) {
          input.transition.outroElapsedSec = OUTRO_LINE_COLLAPSE_START_SEC +
              OUTRO_LINE_COLLAPSE_DURATION_SEC * progress;
          std::vector<std::uint8_t> frame;
          for (int i = 0; i < 3; ++i) {
            check(renderer.captureFrame(input, &chart, nullptr, frame), "official outro frame captures");
          }
          const auto red = [&](int x) { return frame[(height / 2 * width + x) * 4]; };
          int left = width, right = -1;
          for (int x = 0; x < width; ++x) {
            if (red(x) < 150) continue;
            left = std::min(left, x);
            right = x;
          }
          if (progress < 1.0F) {
            const auto expected = std::lround(255.0 * 0.75 + red(0) * 0.25);
            check(std::abs(red(width / 2) - expected) <= 4,
                "the contracting line keeps the authored alpha over the fading backdrop");
            check(std::abs(left + right - (width - 1)) <= 2,
                "both official line endpoints approach the field centre");
          }
          return std::max(0, right - left + 1);
        };
        for (float progress : {0.75F, 0.875F, 0.975F, 1.0F}) {
          const auto expected = std::lround(2.0F * LINE_LENGTH_OFFICIAL * height * (1.0F - progress));
          check(std::abs(measureLine(progress) - expected) <= (progress < 1.0F ? 4 : 0),
              "note clipping does not fade or remove the official line before its contraction ends");
        }
        renderer.endCapture();
      }
    }
    renderer.shutdown();
    check(glGetError() == GL_NO_ERROR, "official line outro composition leaves no GL error");
  }
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
}
