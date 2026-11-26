#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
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
      32, 10, 192, 108, true, nullptr, 1, 0, 0, true, 256, 128);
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
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
}
