#include "rechigros/render/fx/PrprChain.hpp"

#include "rechigros/render/gl/Framebuffer.hpp"
#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "rechigros/platform/AssetManager.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <stb_image.h>

namespace rechigros::render::fx {
namespace {

// Seconds from a monotonic clock; used for the noise phase, which must not restart when a
// chart restarts.
double monotonicSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string trim(const std::string& text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  return text.substr(begin, end - begin);
}

std::string lowercase(std::string text) {
  for (auto& character : text) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

bool isWordChar(char character) {
  return std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '_';
}

bool portablePrSource(const game::PrprEffect& effect) {
  const std::string source = lowercase(effect.sourceName);
  return source.find("_pr.glsl") != std::string::npos
      || source.find("/pr/") != std::string::npos
      || source.find("\\pr\\") != std::string::npos;
}

std::string effectProgramKey(const game::PrprEffect& effect) {
  const auto& authored = effect.sourceName.empty() ? effect.shader : effect.sourceName;
  const std::string source = lowercase(authored);
  const bool fileBacked = (!source.empty() && source.front() == '/')
      || source.ends_with(".glsl") || source.ends_with(".frag") || source.ends_with(".fs");
  if (fileBacked) return "file:" + authored;
  return effect.shader + (portablePrSource(effect) ? ":pr" : "");
}

void replaceAllText(std::string& text, const std::string& from, const std::string& to) {
  if (from.empty()) return;
  for (std::size_t position = 0; (position = text.find(from, position)) != std::string::npos;) {
    text.replace(position, from.size(), to);
    position += to.size();
  }
}

bool precomputeLightKernel(std::string& source) {
  if (std::getenv("RECHIGROS_ORIGINAL_CHART_SHADERS") != nullptr ||
      rpeNoiseSkinFingerprint(nlohmann::ordered_json::object(), {{"source", source}}) !=
          "2182:e80e8f7b:262ec1e5") return false;
  const auto begin = source.find("        float n=float(i);");
  const auto end = source.find("        glow+=", begin);
  const auto loopBegin = source.find("for(int i=0;i<64;i++) {");
  if (begin == std::string::npos || end == std::string::npos || loopBegin == std::string::npos ||
      source.find('}', loopBegin) == std::string::npos) return false;
  source.replace(begin, end - begin, "        vec2 delta=lightOffsets[i].xy;\n");
  source.insert(source.find("void main()"), "uniform highp vec4 lightOffsets[64];\n");
  const auto loop = source.find("for(int i=0;i<64;i++) {");
  const auto body = source.find('{', loop) + 1;
  const auto close = source.find('}', body);
  const auto iteration = source.substr(body, close - body);
  std::string paired = "for(int i=0;i<64;i+=2) {\n";
  // Pair adjacent taps while retaining each accumulator's authored addition order.
  for (int lane = 0; lane < 2; ++lane) {
    auto step = iteration;
    replaceAllText(step, "lightOffsets[i]", "lightOffsets[i+" + std::to_string(lane) + "]");
    paired += "{\n" + step + "}\n";
  }
  source.replace(loop, close - loop + 1, paired + "}\n");
  return true;
}

void uploadLightOffsets(gl::ShaderProgram& program, int width, int height, float bloom) {
  static const auto kernel = [] {
    std::array<float, 64 * 4> result{};
    for (int i = 0; i < 64; ++i) {
      const float n = static_cast<float>(i);
      const float angle = n * 2.3999632297F;
      result[i * 4] = std::cos(angle);
      result[i * 4 + 1] = std::sin(angle);
      result[i * 4 + 2] = std::pow((n + 0.5F) / 64.0F, 1.35F);
    }
    return result;
  }();
  const float chartWidth = std::max(1.0F, std::floor(std::min(static_cast<float>(width),
      static_cast<float>(height) * (16.0F / 9.0F))));
  const float pixelX = static_cast<float>(height) / chartWidth;
  const float radius = 0.014F + 0.026F * bloom;
  std::array<float, 64 * 4> offsets{};
  for (int i = 0; i < 64; ++i) {
    offsets[i * 4] = kernel[i * 4] * pixelX * kernel[i * 4 + 2] * radius;
    offsets[i * 4 + 1] = kernel[i * 4 + 1] * kernel[i * 4 + 2] * radius;
  }
  program.set4fv("lightOffsets", 64, offsets.data());
}

std::string adaptRpeShader(std::string body) {
  if (body.find("CC_Texture0") == std::string::npos &&
      body.find("v_texCoord") == std::string::npos) return body;
  const bool portable = body.find("uniform sampler2D screenTexture") != std::string::npos;
  const std::string coordinate = portable ? "uv" : "v_texCoord";
  const std::string origin = portable ? "vec2(0.0)" : "vec2(0.0, 0.0333)";
  const std::string size = portable ? "vec2(1.0)" : "vec2(0.7031, 1.0 / 1.2)";
  replaceAllText(body, "CC_Texture0", "u_texture");
  replaceAllText(body, "screenTexture", "u_texture");
  replaceAllText(body, "screenSize", "resolution");
  replaceAllText(body, "uniform sampler2D u_texture;", "");
  for (const std::string declaration : {
      "varying vec2 " + coordinate + ";",
      "varying highp vec2 " + coordinate + ";",
      "varying mediump vec2 " + coordinate + ";",
      "varying lowp vec2 " + coordinate + ";"}) {
    replaceAllText(body, declaration, "");
  }
  replaceAllText(body, coordinate, "rpeCoordinate");
  replaceAllText(body, "texture2DProj", "rpeSampleProj");
  replaceAllText(body, "texture2D", "rpeSample");
  replaceAllText(body, "void main", "void rpeMain");
  return "precision mediump float;\n"
      "uniform sampler2D u_texture;\n"
      "varying vec2 v_texCoord;\n"
      "uniform vec2 rpeRectMin;\n"
      "uniform vec2 rpeRectMax;\n"
      "vec2 rpeCoordinate;\n"
      "vec4 rpeSample(sampler2D source, vec2 coordinate) {\n"
      "  vec2 local = (coordinate - " + origin + ") / " + size + ";\n"
      "  if (local.x < 0.0 || local.x > 1.0 || local.y < 0.0 || local.y > 1.0) return vec4(0.0);\n"
      "  return texture2D(source, mix(rpeRectMin, rpeRectMax, local));\n"
      "}\n"
      "vec4 rpeSampleProj(sampler2D source, vec4 coordinate) { return rpeSample(source, coordinate.xy / coordinate.w); }\n"
      "vec4 rpeSampleProj(sampler2D source, vec3 coordinate) { return rpeSample(source, coordinate.xy / coordinate.z); }\n" +
      body +
      "\nvoid main() {\n"
      "  if (v_texCoord.x < rpeRectMin.x || v_texCoord.x > rpeRectMax.x || "
      "v_texCoord.y < rpeRectMin.y || v_texCoord.y > rpeRectMax.y) gl_FragColor = vec4(0.0);\n"
      "  else {\n"
      "    rpeCoordinate = " + origin + " + (v_texCoord - rpeRectMin) / "
      "(rpeRectMax - rpeRectMin) * " + size + ";\n"
      "    rpeMain();\n"
      "  }\n"
      "}\n";
}

// The effect vertex shader folds UVScale into the sampled coordinate.
const char* kPrprVertex = R"(
in vec2 aPosition;
out vec2 uv;
out vec2 v_texCoord;
out vec4 v_fragmentColor;
uniform vec2 UVScale;
void main() {
  gl_Position = vec4(aPosition, 0.0, 1.0);
  uv = (aPosition * 0.5 + 0.5 - vec2(0.5)) * UVScale + vec2(0.5);
  v_texCoord = uv;
  v_fragmentColor = vec4(1.0);
}
)";

void setUniformArray(gl::ShaderProgram& program, const std::string& name,
    const std::vector<float>& values, bool raw) {
  const int location = program.uniform(name.c_str());
  if (location < 0 || values.empty()) return;
  const std::array<float, 4> adjusted = normaliseRpeUniformVec4(name, values, !raw);
  const int type = program.uniformType(name.c_str());
  if (type == GL_INT || type == GL_BOOL || type == GL_SAMPLER_2D) {
    glUniform1i(location, static_cast<int>(adjusted[0]));
    return;
  }
  if (type == GL_FLOAT) {
    glUniform1f(location, adjusted[0]);
    return;
  }
  if (type == GL_FLOAT_VEC2) {
    if (name == "offset" && values.size() == 1) glUniform2f(location, 0.0F, 0.0F);
    else if (values.size() >= 2) glUniform2f(location, adjusted[0], adjusted[1]);
    return;
  }
  if (type == GL_FLOAT_VEC3) {
    if (values.size() >= 3) glUniform3f(location, adjusted[0], adjusted[1], adjusted[2]);
    return;
  }
  if (type == GL_FLOAT_VEC4 && values.size() >= 4) {
    glUniform4f(location, adjusted[0], adjusted[1], adjusted[2], adjusted[3]);
  }
}

// Evaluates an effect variable at the given time. Constant values return directly;
// animated streams are interpolated between their surrounding keys.
bool isActiveAt(const game::PrprEffect& effect, double chartTimeSec) {
  return chartTimeSec >= effect.startTime && chartTimeSec < effect.endTime;
}

// Converts a stage rectangle given in top-left screen pixels into the scissor box the
// passes need: bottom-left origin, clipped to the target, and rejected when it cannot
// cover a whole pixel.
bool stageViewportRect(const StageRect& rect, int targetWidth, int targetHeight, int& outX,
    int& outY, int& outWidth, int& outHeight) {
  const int safeWidth = std::max(1, targetWidth);
  const int safeHeight = std::max(1, targetHeight);
  int x = static_cast<int>(std::lround(rect.left));
  int y = static_cast<int>(std::lround(static_cast<float>(safeHeight) -
      (rect.top + rect.height)));
  int width = static_cast<int>(std::lround(rect.width));
  int height = static_cast<int>(std::lround(rect.height));
  if (x < 0) {
    width += x;
    x = 0;
  }
  if (y < 0) {
    height += y;
    y = 0;
  }
  if (x + width > safeWidth) width = safeWidth - x;
  if (y + height > safeHeight) height = safeHeight - y;
  if (width <= 0 || height <= 0) return false;
  outX = x;
  outY = y;
  outWidth = width;
  outHeight = height;
  return true;
}
} // namespace

const char* presetFileForKey(const std::string& key) noexcept {
  static const std::unordered_map<std::string, const char*> presets = {
      {"chromatic", "chromatic.glsl"},
      {"circleBlur", "circle_blur.glsl"},
      {"circle_blur", "circle_blur.glsl"},
      {"fisheye", "fisheye.glsl"},
      {"glitch", "glitch.glsl"},
      {"grayscale", "grayscale.glsl"},
      {"noise", "noise.glsl"},
      {"pixel", "pixel.glsl"},
      {"radialBlur", "radial_blur.glsl"},
      {"radial_blur", "radial_blur.glsl"},
      {"shockwave", "shockwave.glsl"},
      {"vignette", "vignette.glsl"},
      {"chromatic_2", "chromatic.glsl"},
      {"circle_blur_2", "circle_blur.glsl"},
      {"fisheye_2", "fisheye.glsl"},
      {"glitch_2", "glitch.glsl"},
      {"grayscale_2", "grayscale.glsl"},
      {"noise_2", "noise.glsl"},
      {"pixel_2", "pixel.glsl"},
      {"radial_blur_2", "radial_blur.glsl"},
      {"shockwave_2", "shockwave.glsl"},
      {"vignette_2", "vignette.glsl"},
      {"official_glitch", "official_glitch.glsl"},
      {"official_glitch_dog", "official_glitch_dog.glsl"},
      {"official_rgb_shift", "official_rgb_shift.glsl"},
      {"official_vignette_plus", "official_vignette_plus.glsl"},
      {"official_lens_distortion", "official_lens_distortion.glsl"},
      {"official_esc", "official_esc.glsl"},
      {"official_light_band", "official_light_band.glsl"},
      {"official_dimension_slash", "official_dimension_slash.glsl"},
      {"official_simple_vignette", "official_simple_vignette.glsl"},
      {"official_kaleido", "official_kaleido.glsl"},
      {"official_ds_grid", "official_ds_grid.glsl"},
      {"official_vignette_noise", "official_vignette_noise.glsl"},
      {"official_bloom_lum", "official_bloom_lum.glsl"},
      {"official_bloom_down", "official_bloom_down.glsl"},
      {"official_bloom_up", "official_bloom_up.glsl"},
      {"official_bloom_composite", "official_bloom_composite.glsl"},
  };
  const auto it = presets.find(key);
  return it == presets.end() ? nullptr : it->second;
}

UniformDefaults parseUniformDefaults(const std::string& source) {
  UniformDefaults defaults;
  // Presets annotate defaults with a trailing comment: uniform float power; // %0.03%
  std::istringstream stream(source);
  std::string line;
  while (std::getline(stream, line)) {
    const auto uniformPos = line.find("uniform ");
    if (uniformPos == std::string::npos) continue;
    const auto marker = line.find("// %");
    if (marker == std::string::npos) continue;
    const auto endMarker = line.find('%', marker + 4);
    if (endMarker == std::string::npos) continue;

    std::istringstream declaration(line.substr(uniformPos + 8, marker - uniformPos - 8));
    std::string type;
    std::string name;
    declaration >> type >> name;
    if (name.empty()) continue;
    const auto bracket = name.find_first_of("[;");
    if (bracket != std::string::npos) name.resize(bracket);

    std::vector<float> values;
    std::istringstream valueStream(line.substr(marker + 4, endMarker - marker - 4));
    std::string token;
    while (std::getline(valueStream, token, ',')) {
      token = trim(token);
      if (token.empty()) continue;
      values.push_back(static_cast<float>(std::strtod(token.c_str(), nullptr)));
    }
    if (values.empty()) continue;
    if (type == "float" && values.size() > 1) values.resize(1);
    if (type == "vec2" && values.size() > 2) values.resize(2);
    if (type == "vec4" && values.size() > 4) values.resize(4);
    defaults.emplace(name, std::move(values));
  }
  return defaults;
}

bool rpeShaderPortable(std::string_view source) {
  return gl::declaresRpeScreenTexture(source);
}

bool rpeShaderBuiltinMarker(std::string_view source) {
  constexpr std::string_view kMarker = "// @rpen-builtin";
  std::size_t lineStart = 0;
  while (lineStart <= source.size()) {
    std::size_t lineEnd = source.find('\n', lineStart);
    if (lineEnd == std::string_view::npos) lineEnd = source.size();
    std::string_view line = source.substr(lineStart, lineEnd - lineStart);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.compare(0, kMarker.size(), kMarker) == 0 &&
        (line.size() == kMarker.size() || !isWordChar(line[kMarker.size()]))) {
      return true;
    }
    if (lineEnd == source.size()) break;
    lineStart = lineEnd + 1;
  }
  return false;
}

std::array<float, 4> normaliseRpeUniformVec4(const std::string& name,
    const std::vector<float>& values, bool builtin) {
  std::array<float, 4> adjusted{!values.empty() ? values[0] : 0.0F,
      values.size() > 1 ? values[1] : 0.0F,
      values.size() > 2 ? values[2] : 0.0F,
      values.size() > 3 ? values[3] : 0.0F};
  if (builtin && values.size() == 4) {
    const bool overOne = std::any_of(values.begin(), values.end(),
        [](float value) { return std::abs(value) > 1.0F; });
    const bool byteColor = name == "color" || name.ends_with("Color") || overOne;
    if (byteColor && overOne) {
      for (float& value : adjusted) value /= 255.0F;
    }
  }
  return adjusted;
}

const UniformDefaults& rpeUniformDefaults() {
  static const UniformDefaults defaults{
      {"sampleCount", {3}}, {"power", {0.03F}}, {"size", {3}}, {"rate", {0.6F}},
      {"speed", {1}}, {"blockCount", {30.5F}}, {"colorRate", {0.01F}}, {"factor", {1}},
      {"seed", {81}}, {"centerX", {0.5F}}, {"centerY", {0.5F}}, {"progress", {0.2F}},
      {"width", {0.1F}}, {"distortion", {0.8F}}, {"expand", {10}}, {"extend", {0.25F}},
      {"radius", {15}}, {"frequency", {10}}, {"amplitude", {0.02F}}, {"speedx", {1}},
      {"speedy", {1}}, {"snowCount", {100}}, {"direction", {1, 0}}, {"threshold", {0.5F}},
      {"intensity", {1}}, {"density", {1}}, {"lightpos", {0.5F, 0.5F}},
      {"fogColor", {0.5F, 0.5F, 0.5F, 1}}, {"fogStart", {0}}, {"fogEnd", {1}},
      {"segments", {8}}, {"center", {0.5F, 0.5F}}, {"angle", {0}},
      {"hologramColor", {0, 1, 1, 1}}, {"burnColor", {1, 0.2F, 0, 1}}, {"zoom", {1}},
      {"offset", {1}}, {"rotation", {0}}, {"numBolts", {5}}, {"flashDuration", {0.1F}},
      {"rainColor", {0.4F, 0.6F, 1, 1}}, {"height", {1}}, {"strength", {1}},
      {"blurRadius", {1}}, {"exposure", {1}}, {"decay", {1}}, {"weight", {0.5F}},
      {"hueShift", {0}}, {"saturationShift", {0}}, {"valueShift", {0}},
      {"color1", {0, 0, 0, 1}}, {"color2", {1, 1, 1, 1}},
  };
  return defaults;
}

std::string preparePresetSource(const std::string& source) {
  // Drop any version directive: the context version is decided at build time.
  std::string body;
  std::istringstream stream(source);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto trimmed = trim(line);
    if (trimmed.rfind("#version", 0) == 0) continue;
    body += line;
    body.push_back('\n');
  }

  // Presets may seed globals with non-constant expressions; those initialisers are
  // hoisted into main so the shader compiles on strict drivers.
  const auto mainPos = body.find("void main");
  if (mainPos == std::string::npos) return body;
  std::string prefix = body.substr(0, mainPos);
  std::string suffix = body.substr(mainPos);

  static const char* kTypes[] = {"mat2", "mat3", "mat4", "vec2", "vec3", "vec4", "float", "int",
      "bool"};
  std::string newPrefix;
  std::string initialisers;
  int braceDepth = 0;
  std::istringstream prefixStream(prefix);
  std::string prefixLine;
  while (std::getline(prefixStream, prefixLine)) {
    bool hoisted = false;
    if (braceDepth == 0) {
      const auto trimmed = trim(prefixLine);
      // Only a plain declaration can be hoisted. A line carrying a parenthesis, a brace or
      // a block close is a function signature or a one-line definition, and treating it as
      // an initialiser would splice the surrounding code into a bogus statement.
      const bool isPlainDeclaration = !trimmed.empty() && trimmed.rfind("const ", 0) != 0 &&
          trimmed.find('(') == std::string::npos && trimmed.find('{') == std::string::npos &&
          trimmed.find('}') == std::string::npos;
      if (isPlainDeclaration) {
        for (const char* type : kTypes) {
          const std::string prefixToken = std::string(type) + " ";
          if (trimmed.rfind(prefixToken, 0) != 0) continue;
          const auto equal = trimmed.find('=');
          const auto semicolon = trimmed.rfind(';');
          if (equal == std::string::npos || semicolon == std::string::npos || semicolon < equal) {
            continue;
          }
          std::string declaration = trimmed.substr(0, equal);
          std::string expression = trimmed.substr(equal + 1, semicolon - equal - 1);
          newPrefix += declaration + ";\n";
          declaration.erase(0, declaration.find(' ') + 1);
          const auto identifierEnd = declaration.find_first_of(" \t[");
          std::string identifier = declaration.substr(0, identifierEnd);
          initialisers += identifier + " = " + expression + ";\n";
          hoisted = true;
          break;
        }
      }
    }
    if (!hoisted) newPrefix += prefixLine + "\n";
    for (const char character : prefixLine) {
      if (character == '{') ++braceDepth;
      else if (character == '}') braceDepth = std::max(0, braceDepth - 1);
    }
  }

  if (initialisers.empty()) return body;
  const auto mainBrace = suffix.find('{');
  if (mainBrace == std::string::npos) return body;
  suffix.insert(mainBrace + 1, "\n" + initialisers);
  return newPrefix + suffix;
}

PrprChain::~PrprChain() { release(); }

void PrprChain::release() noexcept {
  programs_.clear();
  bloom_.release();
  bloomTarget_.reset();
  vignetteNoise_.release();
  vignetteNoiseReady_ = false;
  noiseTarget_.reset();
  noiseClockBaseSec_ = 0.0;
  frozenNoiseClock_ = false;
  if (wireNoiseArray_ != 0) glDeleteTextures(1, &wireNoiseArray_);
  wireNoiseArray_ = 0;
  wireNoiseSize_ = 0;
  if (wireNoiseLoad_.valid()) wireNoiseLoad_.wait();
  wireNoiseLoad_ = {};
  wireNoiseSource_.clear();
}

gl::Texture* PrprChain::prepareVignetteNoise(const game::PrprEffect& effect, int screenWidth,
    int screenHeight, double chartTimeSec) {
  if (!vignetteNoiseReady_) return nullptr;

  // Noise is only generated while the pass asks for a non-zero brightness.
  float brightness = 0.0F;
  if (const auto it = effect.variables.find("vignetteNoiseBrightness");
      it != effect.variables.end()) {
    const auto values = it->second.evaluate(chartTimeSec);
    if (!values.empty()) brightness = values.front();
  }
  if (!(brightness > 0.0F)) return nullptr;

  float sampleRate = 0.5F;
  if (const auto it = effect.variables.find("vignetteNoiseSampleRate");
      it != effect.variables.end()) {
    const auto values = it->second.evaluate(chartTimeSec);
    if (!values.empty() && values.front() > 0.0F) sampleRate = values.front();
  }

  const int noiseWidth = std::max(1, static_cast<int>(sampleRate * static_cast<float>(screenWidth)));
  const int noiseHeight = std::max(1, static_cast<int>(sampleRate * static_cast<float>(screenHeight)));
  if (!noiseTarget_) noiseTarget_ = std::make_unique<gl::Framebuffer>();
  if (!noiseTarget_->valid() || noiseTarget_->width() != noiseWidth ||
      noiseTarget_->height() != noiseHeight) {
    if (!noiseTarget_->resize(noiseWidth, noiseHeight)) {
      noiseTarget_.reset();
      return nullptr;
    }
  }

  float saturation = 0.0F;
  if (const auto it = effect.variables.find("vignetteNoiseSaturation");
      it != effect.variables.end()) {
    const auto values = it->second.evaluate(chartTimeSec);
    if (!values.empty()) saturation = values.front();
  }

  noiseTarget_->bind();
  glViewport(0, 0, noiseWidth, noiseHeight);
  glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
  glClear(GL_COLOR_BUFFER_BIT);
  glDisable(GL_BLEND);
  auto& shader = vignetteNoise_.program();
  shader.use();
  shader.set1i("screenTexture", 0);
  shader.set1i("u_texture", 0);
  shader.set1i("u_texture_legacy", 0);
  shader.set2f("rpeRectMin", 0.0F, 0.0F);
  shader.set2f("rpeRectMax", 1.0F, 1.0F);
  shader.set2f("UVScale", 1.0F, 1.0F);
  const double noiseTimeSec = frozenNoiseClock_
      ? chartTimeSec + 3.0
      : monotonicSeconds() - noiseClockBaseSec_;
  shader.set1f("time", static_cast<float>(noiseTimeSec));
  shader.set1f("noiseBrightness", brightness);
  shader.set1f("noiseSaturation", saturation);
  (void)FullscreenQuad::instance().ensure();
  FullscreenQuad::instance().draw();
  return &noiseTarget_->color();
}

gl::Texture* PrprChain::applyBloom(const game::PrprEffect& effect, gl::Texture* input,
    gl::Framebuffer& output, double chartTimeSec) {
  if (input == nullptr || !output.valid()) return nullptr;
  if (!bloom_.prepare(assetRoot_)) return nullptr;
  if (!bloomTarget_ || bloomTarget_->width() != output.width() ||
      bloomTarget_->height() != output.height()) {
    bloomTarget_ = std::make_unique<gl::Framebuffer>();
    if (!bloomTarget_->resize(output.width(), output.height())) {
      bloomTarget_.reset();
      return nullptr;
    }
  }

  // Each value falls back to the preset default when the effect does not carry it.
  const auto scalar = [&](const char* name, float fallback) {
    const auto it = effect.variables.find(name);
    if (it == effect.variables.end()) return fallback;
    const auto values = it->second.evaluate(chartTimeSec);
    return values.empty() ? fallback : values.front();
  };

  fx::BloomSettings settings;
  settings.brightness = scalar("bloomBrightness", 0.0F);
  settings.threshold = scalar("bloomThreshold", 0.308F);
  settings.radius = scalar("bloomRadius", 1.1F);
  settings.intensity = scalar("bloomIntensity", 1.85F);
  settings.sampleRate = scalar("bloomSampleRate", 0.45F);
  settings.iterations = static_cast<int>(scalar("bloomIteration", 3.0F));
  bloom_.apply(settings, *input, *bloomTarget_, chartTimeSec);
  return &bloomTarget_->color();
}

void PrprChain::setAuxTextures(gl::Texture* glitchMap, gl::Texture* glitchDogMap,
    gl::Texture* displaceMap) noexcept {
  glitchMap_ = glitchMap;
  glitchDogMap_ = glitchDogMap;
  displaceMap_ = displaceMap;
}

void PrprChain::prefetchAuxTextures(const std::filesystem::path& assetRoot,
    const std::vector<game::PrprEffect>& effects) {
  if (std::none_of(effects.begin(), effects.end(), [](const game::PrprEffect& effect) {
        return effect.shader == "official_glitch_dog";
      })) return;
  if (wireNoiseSource_ == assetRoot && (wireNoiseArray_ != 0 || wireNoiseLoad_.valid())) return;
  wireNoiseSource_ = assetRoot;
  wireNoiseLoad_ = std::async(std::launch::async, [assetRoot] {
    return decodeWireNoise(assetRoot);
  });
}

PrprChain::WireNoiseData PrprChain::decodeWireNoise(const std::filesystem::path& assetRoot) {
  WireNoiseData result;
  const auto bytes = platform::AssetManager::readBinary(assetRoot,
      "official_textures/WireNoise.png");
  int width = 0;
  int height = 0;
  int channels = 0;
  unsigned char* pixels = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(),
      static_cast<int>(bytes.size()), &width, &height, &channels, 1);
  constexpr int kLayers = 11;
  if (pixels == nullptr) return result;
  if (width <= 0 || height != width * kLayers) {
    stbi_image_free(pixels);
    return result;
  }
  // Each image is flipped independently: array layer zero must remain layer zero.
  const auto layerBytes = static_cast<std::size_t>(width) * width;
  result.size = width;
  result.pixels.resize(layerBytes * kLayers);
  for (int layer = 0; layer < kLayers; ++layer) {
    for (int row = 0; row < width; ++row) {
      std::copy_n(pixels + layerBytes * layer + static_cast<std::size_t>(width - 1 - row) * width,
          width, result.pixels.data() + layerBytes * layer + static_cast<std::size_t>(row) * width);
    }
  }
  stbi_image_free(pixels);
  return result;
}

void PrprChain::prepareWireNoise() {
  if (wireNoiseArray_ != 0) return;
  auto data = wireNoiseSource_ == assetRoot_ && wireNoiseLoad_.valid()
      ? wireNoiseLoad_.get() : decodeWireNoise(assetRoot_);
  if (data.pixels.empty()) return;
  const int width = data.size;
  constexpr int kLayers = 11;
  glGenTextures(1, &wireNoiseArray_);
  if (wireNoiseArray_ == 0) return;
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D_ARRAY, wireNoiseArray_);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R8, width, width, kLayers, 0,
      GL_RED, GL_UNSIGNED_BYTE, data.pixels.data());
  glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
  wireNoiseSize_ = width;
  wireNoiseSource_ = assetRoot_;
}

void PrprChain::prepare(const std::filesystem::path& assetRoot,
    const std::unordered_map<std::string, std::string>& chartSources,
    const std::vector<game::PrprEffect>& effects, game::RpeDialect dialect) {
  if (assetRoot_ != assetRoot) {
    if (wireNoiseArray_ != 0) glDeleteTextures(1, &wireNoiseArray_);
    wireNoiseArray_ = 0;
    wireNoiseSize_ = 0;
    if (wireNoiseSource_ != assetRoot) {
      if (wireNoiseLoad_.valid()) wireNoiseLoad_.wait();
      wireNoiseLoad_ = {};
      wireNoiseSource_.clear();
    }
  }
  assetRoot_ = assetRoot;
  programs_.clear();

  std::vector<std::string> keys;
  std::unordered_map<std::string, std::string> authoredNames;
  std::unordered_map<std::string, std::string> presetNames;
  std::unordered_map<std::string, bool> portableNames;
  for (const auto& effect : effects) {
    const std::string key = effectProgramKey(effect);
    if (key.empty()) continue;
    authoredNames[key] = effect.sourceName.empty() ? effect.shader : effect.sourceName;
    presetNames[key] = effect.shader;
    portableNames[key] = portablePrSource(effect);
    if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
  }

  if (std::find(keys.begin(), keys.end(), "official_glitch_dog") != keys.end()) {
    prepareWireNoise();
  }

  // Live playback starts the noise phase here; offscreen capture derives it from chart time.
  noiseClockBaseSec_ = monotonicSeconds();
  if (const auto bytes = platform::AssetManager::readBinary(assetRoot_,
          "prpr_shaders/official_vignette_noise.glsl"); !bytes.empty()) {
    std::string source(bytes.begin(), bytes.end());
    vignetteNoiseReady_ = vignetteNoise_.build(preparePresetSource(source).c_str());
    if (!vignetteNoiseReady_) {
      std::fprintf(stderr, "[chain] vignette noise compile failed: %s\n",
          vignetteNoise_.program().log().c_str());
    }
    if (vignetteNoiseReady_) {
      vignetteNoise_.program().use();
      vignetteNoise_.program().set2f("UVScale", 1.0F, 1.0F);
    }
  }

  // The bloom chain has its own four programs; compile them up front when requested.
  if (std::find(keys.begin(), keys.end(), std::string("official_bloom")) != keys.end()) {
    bloom_.prepare(assetRoot_);
  }

  for (const auto& key : keys) {
    const bool portable = (key.size() > 3 && key.compare(key.size() - 3, 3, ":pr") == 0)
        || portableNames.at(key);
    const auto& authoredName = authoredNames.at(key);
    const std::string shaderKey = key.starts_with("file:") ? presetNames.at(key)
        : key.size() > 3 && key.compare(key.size() - 3, 3, ":pr") == 0
            ? key.substr(0, key.size() - 3) : key;
    std::string source;
    // A pack may reference its own shader with or without the leading slash the format
    // allows, so both spellings are tried before falling back to the bundled presets.
    // A chart-provided source is user code even when its name matches a bundled preset.
    bool userSource = false;
    if (const auto it = chartSources.find(authoredName); it != chartSources.end()) {
      source = it->second;
      userSource = true;
    } else if (authoredName.size() > 1 && authoredName.front() == '/') {
      if (const auto it = chartSources.find(authoredName.substr(1)); it != chartSources.end()) {
        source = it->second;
        userSource = true;
      }
    }
    if (source.empty() && portable) {
      const auto bytes = platform::AssetManager::readBinary(assetRoot_,
          "prpr_shaders/pr/" + shaderKey + "_pr.glsl");
      if (!bytes.empty()) source.assign(bytes.begin(), bytes.end());
    }
    if (source.empty()) {
      if (const char* fileName = presetFileForKey(shaderKey); fileName != nullptr) {
        const auto bytes = platform::AssetManager::readBinary(assetRoot_, "prpr_shaders/" +
            std::string(fileName));
        if (!bytes.empty()) source.assign(bytes.begin(), bytes.end());
      }
    }
    if (source.empty() && shaderKey.front() != '/') {
      const auto bytes = platform::AssetManager::readBinary(assetRoot_, "prpr_shaders/" + shaderKey + ".glsl");
      if (!bytes.empty()) source.assign(bytes.begin(), bytes.end());
    }
    // A key that is itself a shader file name is also tried directly against the presets,
    // which is how a chart can name "vignette.glsl" rather than the preset key "vignette".
    if (source.empty() && !shaderKey.empty() && shaderKey.front() != '/' &&
        shaderKey.find(".glsl") != std::string::npos) {
      const auto bytes = platform::AssetManager::readBinary(assetRoot_, "prpr_shaders/" + shaderKey);
      if (!bytes.empty()) source.assign(bytes.begin(), bytes.end());
    }
    if (source.empty()) {
      if (std::getenv("RECHIGROS_SHADER_REPORT") != nullptr) {
        std::fprintf(stderr, "[chain] %s source missing\n", key.c_str());
      }
      continue;
    }

    auto program = std::make_unique<Program>();
    program->defaults = parseUniformDefaults(source);
    program->rawUniforms = dialect == game::RpeDialect::Next && userSource
        && rpeShaderPortable(source) && !rpeShaderBuiltinMarker(source);
    if (!key.starts_with("official_")) {
      for (const auto& [name, values] : rpeUniformDefaults()) {
        program->defaults.emplace(name, values);
      }
    }
    auto compiledSource = source;
    const bool precomputed = program->rawUniforms && precomputeLightKernel(compiledSource);
    program->valid = program->pass.build(preparePresetSource(compiledSource).c_str(),
        !key.starts_with("official_"), program->rawUniforms);
    if (!program->valid && precomputed) {
      program->valid = program->pass.build(preparePresetSource(source).c_str(),
          !key.starts_with("official_"), program->rawUniforms);
    }
    if (program->valid) {
      program->precomputedLight = precomputed && program->pass.program().uniform("lightOffsets") >= 0;
      if (program->precomputedLight) {
        // Every tap is clamped inside this image. A full-canvas pass can sample it
        // directly while stage-scoped passes keep the viewport remapping.
        (void)program->fullCanvasPass.build(preparePresetSource(compiledSource).c_str());
      }
      // The effect vertex shader declares UVScale; every pass must set it to (1,1)
      // or the sample collapses into the centre texel.
      program->pass.program().use();
      program->pass.program().set2f("UVScale", 1.0F, 1.0F);
    }
    if (!program->valid) std::fprintf(stderr, "[chain] %s compile failed: %s\n", key.c_str(), program->pass.program().log().c_str());
    if (program->valid && std::getenv("RECHIGROS_SHADER_REPORT") != nullptr) {
      std::fprintf(stderr, "[chain] %s ready\n", key.c_str());
    }
    programs_.emplace(key, std::move(program));
  }
  if (std::getenv("RECHIGROS_SHADER_REPORT") != nullptr) {
    for (const auto& [key, program] : programs_) {
      std::fprintf(stderr, "[chain] cached %s valid=%d\n", key.c_str(), program->valid ? 1 : 0);
    }
  }
}

PrprChain::Program* PrprChain::resolve(const game::PrprEffect& effect) {
  auto it = programs_.find(effectProgramKey(effect));
  if (it != programs_.end() && it->second->valid) return it->second.get();
  // Preset names may be spelled with or without their file extension.
  std::string normalized = trim(effect.shader);
  const auto dot = normalized.find_last_of('.');
  if (dot != std::string::npos) normalized.resize(dot);
  if (portablePrSource(effect)) normalized += ":pr";
  it = programs_.find(normalized);
  if (it != programs_.end() && it->second->valid) return it->second.get();
  return nullptr;
}

void PrprChain::applyUniforms(const game::PrprEffect& effect, Program& program,
    gl::ShaderProgram& shader, double chartTimeSec, int width, int height) {
  float bloom = 0.0F;
  for (const auto& [name, values] : program.defaults) {
    setUniformArray(shader, name, values, program.rawUniforms);
    if (name == "bloom" && !values.empty()) bloom = values.front();
  }
  for (const auto& [name, variable] : effect.variables) {
    const auto values = variable.evaluate(chartTimeSec);
    setUniformArray(shader, name, values, program.rawUniforms);
    if (name == "bloom" && !values.empty()) bloom = values.front();
  }
  if (!program.precomputedLight || (program.offsetsProgram == shader.id() &&
      program.offsetsWidth == width && program.offsetsHeight == height && program.offsetsBloom == bloom)) return;
  uploadLightOffsets(shader, width, height, bloom);
  program.offsetsProgram = shader.id();
  program.offsetsWidth = width;
  program.offsetsHeight = height;
  program.offsetsBloom = bloom;
}

void PrprChain::applyPass(const game::PrprEffect& effect, Program& program, gl::Texture* input,
    gl::Framebuffer& output, double chartTimeSec) {
  if (input == nullptr || !output.valid()) return;

  // The noise target is rendered before the output is bound: rendering it changes the bound
  // framebuffer and the viewport, so it cannot run between binding the output and drawing.
  gl::Texture* noise = prepareVignetteNoise(effect, output.width(), output.height(),
      chartTimeSec);

  output.bind();
  glViewport(0, 0, output.width(), output.height());
  glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
  glClear(GL_COLOR_BUFFER_BIT);
  // Shader output replaces the target content; blending would double-composite it.
  glDisable(GL_BLEND);

  auto& shader = program.fullCanvasPass.valid() ? program.fullCanvasPass.program() : program.pass.program();
  shader.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, input->id());
  shader.set1i("screenTexture", 0);
  shader.set1i("u_texture", 0);
  shader.set1i("u_texture_legacy", 0);
  shader.set2f("rpeRectMin", 0.0F, 0.0F);
  shader.set2f("rpeRectMax", 1.0F, 1.0F);
  shader.set2f("UVScale", 1.0F, 1.0F);
  shader.set1f("time", static_cast<float>(chartTimeSec));
  shader.set1f("u_time", static_cast<float>(chartTimeSec));
  shader.set2f("screenSize", static_cast<float>(input->width()), static_cast<float>(input->height()));
  shader.set2f("effectSurfaceSize", static_cast<float>(output.width()), static_cast<float>(output.height()));
  shader.set2f("resolution", stageLogicalWidth_, 900.0F);

  // Auxiliary samplers used by the chapter-9 presets.
  if (glitchMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, glitchMap_->id());
    shader.set1i("glitchMap", 1);
  }
  if (glitchDogMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, glitchDogMap_->id());
    shader.set1i("glitchDogMap", 5);
  }
  if (wireNoiseArray_ != 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, wireNoiseArray_);
    shader.set1i("wireNoise", 2);
    shader.set2f("wireNoiseTexelSize", 1.0F / wireNoiseSize_, 1.0F / wireNoiseSize_);
  }
  if (displaceMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, displaceMap_->id());
    shader.set1i("displaceMap", 3);
  }
  // The vignette presets sample a procedural noise target regenerated each frame.
  if (noise != nullptr) {
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, noise->id());
    shader.set1i("noiseCol", 4);
  }
  glActiveTexture(GL_TEXTURE0);

  applyUniforms(effect, program, shader, chartTimeSec, input->width(), input->height());

  FullscreenQuad::instance().draw();
  glEnable(GL_BLEND);
}

void PrprChain::applyPassScissored(const game::PrprEffect& effect, Program& program,
    gl::Texture* input, gl::Framebuffer& output, double chartTimeSec, int x, int y, int width,
    int height) {
  if (input == nullptr || !output.valid()) return;

  // Copy the surround before arming the scissor. A full-target stage is cleared and
  // overwritten immediately below, so none of the copied pixels would survive.
  output.bind();
  glViewport(0, 0, output.width(), output.height());
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  if (x != 0 || y != 0 || width != output.width() || height != output.height()) {
    BlitPass::instance().ensure();
    BlitPass::instance().draw(*input, 1.0F, 1.0F, 1.0F, 1.0F, false);
  }

  const GLboolean scissorWasOn = glIsEnabled(GL_SCISSOR_TEST);
  const bool blendWasOn = glIsEnabled(GL_BLEND) != GL_FALSE;
  // Clear only the stage region: the copied surround has to survive.
  glEnable(GL_SCISSOR_TEST);
  glScissor(x, y, width, height);
  glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
  glClear(GL_COLOR_BUFFER_BIT);

  gl::Texture* noise = prepareVignetteNoise(effect, output.width(), output.height(),
      chartTimeSec);
  // The noise target is rendered into its own framebuffer, which would drop the scissor.
  output.bind();
  glViewport(0, 0, output.width(), output.height());
  glEnable(GL_SCISSOR_TEST);
  glScissor(x, y, width, height);
  glDisable(GL_BLEND);

  auto& shader = program.pass.program();
  shader.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, input->id());
  shader.set1i("screenTexture", 0);
  shader.set1i("u_texture", 0);
  shader.set1i("u_texture_legacy", 0);
  shader.set2f("rpeRectMin", static_cast<float>(x) / output.width(),
      static_cast<float>(y) / output.height());
  shader.set2f("rpeRectMax", static_cast<float>(x + width) / output.width(),
      static_cast<float>(y + height) / output.height());
  // The scissor clips writes, while these uniforms keep shader coordinates local to the stage.
  shader.set2f("UVScale", 1.0F, 1.0F);
  shader.set1f("time", static_cast<float>(chartTimeSec));
  shader.set1f("u_time", static_cast<float>(chartTimeSec));
  shader.set2f("screenSize", static_cast<float>(width), static_cast<float>(height));
  shader.set2f("effectSurfaceSize", static_cast<float>(output.width()), static_cast<float>(output.height()));
  shader.set2f("resolution", stageLogicalWidth_, 900.0F);

  if (glitchMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, glitchMap_->id());
    shader.set1i("glitchMap", 1);
  }
  if (glitchDogMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, glitchDogMap_->id());
    shader.set1i("glitchDogMap", 5);
  }
  if (wireNoiseArray_ != 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, wireNoiseArray_);
    shader.set1i("wireNoise", 2);
    shader.set2f("wireNoiseTexelSize", 1.0F / wireNoiseSize_, 1.0F / wireNoiseSize_);
  }
  if (displaceMap_ != nullptr) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, displaceMap_->id());
    shader.set1i("displaceMap", 3);
  }
  if (noise != nullptr) {
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, noise->id());
    shader.set1i("noiseCol", 4);
  }
  glActiveTexture(GL_TEXTURE0);

  applyUniforms(effect, program, shader, chartTimeSec, width, height);

  FullscreenQuad::instance().draw();

  if (!scissorWasOn) glDisable(GL_SCISSOR_TEST);
  if (blendWasOn) glEnable(GL_BLEND);
}

gl::Texture* PrprChain::apply(const std::vector<game::PrprEffect>& effects, gl::Texture* input,
    gl::Framebuffer& ping, gl::Framebuffer& pong, double chartTimeSec, bool globalOnly) {
  gl::Texture* current = input;
  bool usePing = true;
  for (const auto& effect : effects) {
    if ((globalOnly && !effect.global) || !isActiveAt(effect, chartTimeSec)) continue;
    gl::Framebuffer& target = usePing ? ping : pong;
    if (!target.valid()) continue;

    // Bloom is a multi-stage chain, not a single fullscreen pass.
    if (trim(effect.shader) == "official_bloom") {
      if (gl::Texture* result = applyBloom(effect, current, target, chartTimeSec)) {
        current = result;
        usePing = !usePing;
      }
      continue;
    }

    Program* program = resolve(effect);
    if (program == nullptr) continue;
    applyPass(effect, *program, current, target, chartTimeSec);
    current = &target.color();
    usePing = !usePing;
  }
  return current;
}

gl::Texture* PrprChain::applyStageViewport(const std::vector<game::PrprEffect>& effects,
    gl::Texture* input, gl::Framebuffer& ping, gl::Framebuffer& pong, const StageRect& rect,
    double chartTimeSec) {
  if (input == nullptr) return input;

  // Stage-scoped effects cover the play field only; everything outside it has to keep the
  // unprocessed scene. Each pass therefore copies its input into the target in full and
  // then draws the shader with the scissor restricted to the stage rectangle.
  int viewportX = 0;
  int viewportY = 0;
  int viewportWidth = 0;
  int viewportHeight = 0;
  if (!stageViewportRect(rect, ping.width(), ping.height(), viewportX, viewportY,
          viewportWidth, viewportHeight)) {
    // A stage that cannot cover a pixel means there is nothing to process.
    return input;
  }

  gl::Texture* current = input;
  bool usePing = true;
  for (const auto& effect : effects) {
    if (effect.global || !isActiveAt(effect, chartTimeSec)) continue;
    gl::Framebuffer& target = usePing ? ping : pong;
    if (!target.valid()) continue;

    if (trim(effect.shader) == "official_bloom") {
      // Bloom is a multi-stage chain that always runs full-screen; scoping it would need a
      // second copy of the whole chain, and no shipped stage-scoped effect is a bloom.
      if (gl::Texture* result = applyBloom(effect, current, target, chartTimeSec)) {
        current = result;
        usePing = !usePing;
      }
      continue;
    }

    Program* program = resolve(effect);
    if (program == nullptr) continue;
    applyPassScissored(effect, *program, current, target, chartTimeSec, viewportX, viewportY,
        viewportWidth, viewportHeight);
    current = &target.color();
    usePing = !usePing;
  }
  return current;
}

} // namespace rechigros::render::fx
