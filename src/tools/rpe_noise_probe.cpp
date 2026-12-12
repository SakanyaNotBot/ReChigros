#include "rechigros/game/RpeCamera.hpp"
#include "rechigros/chart/RpeChartParser.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "rechigros/render/gl/Framebuffer.hpp"
#include "../render/fx/RpeNoiseMaterial.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace rechigros;
using namespace render;
using namespace render::fx;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
  std::cout << "PASS " << message << '\n';
}

void write(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary);
  file << text;
  if (!file) throw std::runtime_error("fixture write failed");
}

std::vector<std::uint8_t> read(gl::Texture& texture) {
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id(), 0);
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(texture.width()) * texture.height() * 4);
  glReadPixels(0, 0, texture.width(), texture.height(), GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  return pixels;
}

bool color(const std::vector<std::uint8_t>& pixels, int r, int g, int b) {
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    if (std::abs(static_cast<int>(pixels[i]) - r) > 1 ||
        std::abs(static_cast<int>(pixels[i + 1]) - g) > 1 ||
        std::abs(static_cast<int>(pixels[i + 2]) - b) > 1 || pixels[i + 3] != 255) return false;
  }
  return true;
}

int sample(const std::filesystem::path& assets, const std::filesystem::path& path,
    const std::filesystem::path& output, double seconds) {
  auto chart = chart::RpeChartParser::parse(path);
  constexpr int width = 1280, height = 720;
  std::vector<std::uint8_t> pixels(width * height * 4);
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i] = 32; pixels[i + 1] = 64; pixels[i + 2] = 96; pixels[i + 3] = 255;
  }
  gl::Texture scene;
  scene.uploadRgba(width, height, pixels.data());
  RpeNoisePass pass;
  require(pass.prepare(path.parent_path(), chart.rpeNoiseLayers, assets, nullptr, nullptr, nullptr),
      "chart noise layers compile");
  pass.resize(width, height);
  pixels = read(*pass.draw(scene, chart.rpeNoiseAreas, chart.rpeNoiseLayers, seconds,
      0, 0, width, height, true, {}));
  std::ofstream file(output, std::ios::binary);
  file.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
  require(static_cast<bool>(file), "sample RGBA writes");
  return 0;
}

int exercise(const std::filesystem::path& assets) {
  const auto root = std::filesystem::temp_directory_path() / ("rechigros-rpe-probe-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directory(root);
  const auto skin = root / "skin";
  std::filesystem::create_directory(skin);
  constexpr int width = 320, height = 180;
  std::vector<std::uint8_t> scenePixels(width * height * 4);
  for (std::size_t i = 0; i < scenePixels.size(); i += 4) {
    scenePixels[i] = 32; scenePixels[i + 1] = 64; scenePixels[i + 2] = 96; scenePixels[i + 3] = 255;
  }
  gl::Texture scene;
  require(scene.uploadRgba(width, height, scenePixels.data()), "synthetic scene uploads");
  game::RpeNoiseArea area;
  area.left = -400; area.right = 300; area.bottom = -180; area.top = 220;
  area.appear = -1; area.disappear = 100;
  area.intervals.push_back({0, 100, 0.5});
  std::vector<game::RpeNoiseArea> areas{area};
  std::vector<game::RpeNoiseLayer> layers(1);
  layers[0].skin = "skin";
  RpeNoisePass pass;
  auto prepare = [&] {
    const bool result = pass.prepare(root, layers, assets, nullptr, nullptr, nullptr);
    pass.resize(width, height);
    return result;
  };
  auto draw = [&](double seconds, float scale = 1.0F,
                  const std::vector<RpeNoiseTouch>& touches = std::vector<RpeNoiseTouch>{}) {
    return read(*pass.draw(scene, areas, layers, seconds, 0, 0, width, height, false, touches,
        nullptr, 1.0F, 2, scale));
  };

  write(skin / "main.glsl", R"(
precision highp float;
varying vec2 uv;
uniform float amount; //%0.25%
uniform sampler2D pair;
uniform vec2 pairSize;
uniform vec2 screenSize;
uniform vec2 targetSize;
#define READ(s,p) texture2D(s,p)
vec4 sampleFrom(sampler2D s, vec2 p);
vec4 sampleFrom(sampler2D s, vec2 p) { return READ(s,p); }
float shadow(float pair) { return pair; }
void main() {
  vec4 c = (sampleFrom(pair, uv) + texelFetch(pair, ivec2(uv * pairSize), 0)
      + textureLod(pair, uv, 0.0) + textureGrad(pair, uv, dFdx(uv), dFdy(uv))
      + textureProj(pair, vec3(uv, 1.0))) / 5.0;
  float error = length(vec2(textureSize(pair, 0)) - pairSize)
      + length(gl_FragCoord.xy - uv * targetSize);
  { float pair = 0.0; error += shadow(pair); }
  c += texture(pair, uv) * error;
  gl_FragColor = vec4(c.r, c.g, c.b + abs(c.a - 1.0) + abs(pairSize.x - floor(screenSize.x / 4.0)) + error, 1.0);
}
)");
  write(skin / "red.glsl", R"(
precision highp float;
varying vec2 uv;
uniform float amount;
void main() { gl_FragColor = vec4(amount, 0.0, 0.0, 1.0); }
)");
  write(skin / "green.glsl", R"(
precision highp float;
varying vec2 uv;
void main() { gl_FragColor = vec4(0.0, 0.75, 0.0, 1.0); }
)");
  write(skin / "config.json", R"({
"padding":{"pixels":23,"screenWidth":0.071,"screenHeight":0.071,"screen":false,"geometryOnly":true},
"targets":{"pair":{"scaleX":0.25,"scaleY":0.25,"format":"rg8"}},
"passes":[{"shader":"red.glsl","output":"pair.r"},
{"shader":"green.glsl","output":"pair.g"},
{"shader":"main.glsl","output":"$screen","inputs":{"pair":"pair"}}],
"lowPerformance":{"targets":{"pair":{"scaleX":0.25,"scaleY":0.25,"format":"rg8"}},
"passes":[{"shader":"red.glsl","output":"pair.r","constants":{"amount":0.75}},
{"shader":"green.glsl","output":"pair.g"},
{"shader":"main.glsl","output":"$screen","inputs":{"pair":"pair"}}]}})");
  require(prepare(), "component-output skin compiles");
  require(color(draw(1), 64, 191, 0), "component writes preserve other channels and logical sampler sizes");
  layers[0].parameters["amount"] = {0.5F};
  require(color(draw(2), 128, 191, 0), "layer parameters override shader defaults");
  layers[0].parameters.clear();
  layers[0].channel = "low";
  require(color(draw(2.1), 191, 191, 0), "low channel inherits root padding and applies pass constants");
  layers[0].channel = "normal";

  write(skin / "accumulate.glsl", R"(
precision highp float;
varying vec2 uv;
uniform sampler2D previous;
void main() { gl_FragColor = vec4(texture2D(previous, uv).r + 0.125, 0.0, 0.0, 1.0); }
)");
  write(skin / "show.glsl", R"(
precision highp float;
varying vec2 uv;
uniform sampler2D previous;
void main() { gl_FragColor = vec4(texture2D(previous, uv).rrr, 1.0); }
)");
  write(skin / "config.json", R"({"padding":0,
"targets":{"history":{"format":"r8","noClear":true}},
"passes":[{"shader":"accumulate.glsl","output":"history","inputs":{"previous":"history"}},
{"shader":"show.glsl","output":"$screen","inputs":{"previous":"history"}}]})");
  require(prepare(), "history skin compiles");
  require(color(draw(1), 32, 32, 32), "history starts clear");
  const auto shifted = read(*pass.draw(scene, areas, layers, 1.1, 0, 0, width, height,
      false, {}, nullptr, 1, 2, 1, 100));
  require(color(shifted, 64, 64, 64), "shader clock offsets do not reset chart-time history");
  require(color(draw(1.1), 64, 64, 64), "same-time redraw restores the frame input history");
  areas.clear();
  require(color(draw(1.2), 96, 96, 96), "history continues through empty geometry");
  areas.push_back(area);
  require(color(draw(0.5), 32, 32, 32), "backward seeking clears history");
  pass.resize(width * 2, height * 2);
  auto resized = read(*pass.draw(scene, areas, layers, 0.6, 0, 0, width * 2, height * 2,
      false, {}, nullptr, 1, 2));
  require(color(resized, 32, 32, 32), "viewport resizing clears history");

  write(skin / "add.glsl", R"(
precision highp float;
varying vec2 uv;
uniform sampler2D screenTexture;
void main() { gl_FragColor = texture2D(screenTexture, uv) + vec4(0.125, 0.0, 0.0, 0.0); }
)");
  write(skin / "config.json", R"({"padding":{"pixels":32,"screen":true},
"targets":{},"passes":[{"shader":"add.glsl","output":"$screen"}]})");
  layers.push_back(layers[0]); layers[1].id = "second";
  require(prepare(), "multiple padded layers compile");
  require(color(draw(1), 96, 64, 96), "layers sample the preceding layer in declared order");
  layers.resize(1);
  layers[0].skin.clear();
  require(prepare(), "complete default noise pipeline compiles");
  const auto normal = draw(1);
  require(normal != scenePixels, "default material changes the active rectangle");
  game::RpeCameraFrame camera;
  camera.active = true;
  const auto projected = read(*pass.draw(scene, areas, layers, 1, 0, 0, width, height,
      false, {}, &camera, height / 900.0F));
  require(projected == normal, "neutral spatial camera preserves the rasterized geometry");
  const auto reveal = draw(1, 0.5F);
  gl::Framebuffer expected;
  expected.resize(width, height);
  expected.bind();
  glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
  BlitPass::instance().draw(scene, 1, 1, 1, 1, false);
  glViewport(width / 4, height / 4, width / 2, height / 2);
  gl::Texture normalTexture;
  normalTexture.uploadRgba(width, height, normal.data());
  BlitPass::instance().draw(normalTexture, 1, 1, 1, 1, false);
  const auto scaled = read(expected.color());
  require(reveal == scaled, "reveal scales the complete canonical material pixel-for-pixel");
  const auto mouse = draw(1.1F, 1.0F, {{-1, width * 0.5F, height * 0.5F}});
  const auto heldMouse = draw(1.2F, 1.0F, {{-1, width * 0.5F, height * 0.5F}});
  require(mouse != heldMouse, "default material accepts the desktop pointer timeline");
  require(prepare(), "touch control pipeline reloads");
  require(heldMouse != draw(1.2F), "a held desktop pointer changes the same-time material pixels");
  areas.assign(3, area);
  for (auto& inverse : areas) inverse.invert = true;
  require(prepare(), "overlapping inversion pipeline reloads");
  require(draw(1) == normal, "default odd-inversion mode preserves three overlapping inversions");
  const auto single = read(*pass.draw(scene, areas, layers, 1, 0, 0, width, height, true, {}));
  require(single == scenePixels, "single-inversion mode cancels three overlapping inversions");
  areas.assign(256, area);
  for (auto& inverse : areas) inverse.invert = true;
  require(prepare(), "dense inversion pipeline reloads");
  require(draw(1) == scenePixels, "even inversion coverage remains clear beyond eight-bit overlap counts");
  areas.push_back(areas.front());
  require(prepare(), "dense odd inversion pipeline reloads");
  require(draw(1) == normal, "odd inversion coverage remains active beyond eight-bit overlap counts");
  areas.assign(1, area);
  game::RpeNoiseEvent mirrored;
  mirrored.start = mirrored.end = -1;
  areas[0].scaleX.events.push_back(mirrored);
  require(prepare(), "negative-scale pipeline reloads");
  require(draw(1) == normal, "negative scale preserves coverage with reversed triangle winding");

  gl::Framebuffer sentinel;
  sentinel.resize(47, 31); sentinel.bind();
  glViewport(3, 4, 19, 17);
  glEnable(GL_BLEND); glEnable(GL_SCISSOR_TEST); glEnable(GL_DEPTH_TEST);
  glEnable(GL_STENCIL_TEST); glEnable(GL_CULL_FACE);
  glStencilFunc(GL_NOTEQUAL, 7, 31); glStencilMask(63);
  glStencilOp(GL_REPLACE, GL_INCR, GL_DECR);
  glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_SUBTRACT);
  glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
  pass.draw(scene, areas, layers, 1.3, 0, 0, width, height, false, {});
  GLint bound = 0, viewport[4]{}, mask[4]{};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetIntegerv(GL_COLOR_WRITEMASK, mask);
  require(bound == static_cast<GLint>(sentinel.fbo()) && viewport[0] == 3 && viewport[1] == 4
      && viewport[2] == 19 && viewport[3] == 17 && glIsEnabled(GL_BLEND)
      && glIsEnabled(GL_SCISSOR_TEST) && glIsEnabled(GL_DEPTH_TEST)
      && mask[0] && !mask[1] && mask[2] && !mask[3], "draw restores framebuffer, viewport and raster state");
  GLint stencilFunc = 0, stencilRef = 0, stencilMask = 0, equation = 0;
  glGetIntegerv(GL_STENCIL_FUNC, &stencilFunc); glGetIntegerv(GL_STENCIL_REF, &stencilRef);
  glGetIntegerv(GL_STENCIL_WRITEMASK, &stencilMask); glGetIntegerv(GL_BLEND_EQUATION_RGB, &equation);
  require(glIsEnabled(GL_STENCIL_TEST) && glIsEnabled(GL_CULL_FACE) && stencilFunc == GL_NOTEQUAL
      && stencilRef == 7 && stencilMask == 63 && equation == GL_FUNC_REVERSE_SUBTRACT,
      "stencil, winding and blend equations survive mask rendering");
  require(glGetError() == GL_NO_ERROR, "pipeline produces no GL errors");
  glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  pass.release();
  std::filesystem::remove_all(root);
  return 0;
}
} // namespace

int main(int argc, char** argv) {
  const auto assets = platform::pathFromUtf8(argc > 1 ? argv[1] : "assets");
  if (!SDL_Init(SDL_INIT_VIDEO)) return 1;
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  auto* window = SDL_CreateWindow("noise-probe", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  auto context = window ? SDL_GL_CreateContext(window) : nullptr;
  if (!context || !gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress))) {
    std::cerr << SDL_GetError() << '\n';
    return 1;
  }
  int result = 1;
  try {
    result = argc >= 5 ? sample(assets, platform::pathFromUtf8(argv[2]),
        platform::pathFromUtf8(argv[3]), std::stod(argv[4])) : exercise(assets);
  }
  catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; }
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return result;
}
