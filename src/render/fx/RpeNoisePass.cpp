#include "rechigros/render/fx/RpeNoisePass.hpp"

#include "RpeNoiseMaterial.hpp"
#include "rechigros/game/RpeCamera.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/asset/TextureCache.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/fx/PrprChain.hpp"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

namespace rechigros::render::fx {
namespace {

const char* kCopy = R"(
in vec2 uv;
uniform sampler2D sourceTexture;
uniform vec4 sourceRect;
uniform vec4 sourceBounds;
out vec4 fragmentColor;
void main() { fragmentColor = texture(sourceTexture, clamp(sourceRect.xy + uv * sourceRect.zw, sourceBounds.xy, sourceBounds.zw)); }
)";

const char* kMaskVertex = R"(
layout(location=0) in vec4 aPosition;
void main() { gl_Position = aPosition; }
)";
const char* kMaskFragment = R"(
uniform float bitValue;
out vec4 fragmentColor;
void main() { fragmentColor = vec4(bitValue,0,0,1); }
)";
const char* kDownsample = R"(
precision highp float;
varying highp vec2 uv;
uniform sampler2D screenTexture;
uniform vec2 screenSize;
void main() { gl_FragColor = texelFetch(screenTexture,ivec2(floor(uv*screenSize)),0); }
)";

std::string readText(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  std::ostringstream output;
  output << input.rdbuf();
  return output.str();
}

std::vector<float> numberArray(const nlohmann::json& value) {
  if (value.is_number()) return {value.get<float>()};
  if (!value.is_array()) return {};
  std::vector<float> result;
  for (const auto& item : value) {
    if (!item.is_number()) return {};
    result.push_back(item.get<float>());
  }
  return result;
}

UniformDefaults noiseUniformDefaults(const std::string& source) {
  UniformDefaults result;
  static const std::regex declaration(R"(\buniform\s+(?:(?:highp|mediump|lowp)\s+)?(float|vec2|vec4)\s+(\w+)\s*;[^\r\n]*?//\s*%([^%\r\n]+)%)");
  for (std::sregex_iterator it(source.begin(), source.end(), declaration), end; it != end; ++it) {
    std::istringstream components((*it)[3].str());
    std::string token;
    std::vector<float> v;
    while (std::getline(components, token, ',')) {
      std::istringstream number(token);
      float value = 0.0F;
      if (!(number >> value) || !std::isfinite(value)) { v.clear(); break; }
      v.push_back(value);
    }
    const auto type = (*it)[1].str();
    if (v.size() == (type == "float" ? 1U : type == "vec2" ? 2U : 4U)) result[(*it)[2].str()] = std::move(v);
  }
  return result;
}

void values(gl::ShaderProgram& program, const std::string& name, const std::vector<float>& v) {
  if (v.empty() || program.uniform(name.c_str()) < 0) return;
  const int type = program.uniformType(name.c_str());
  if (type == GL_INT || type == GL_BOOL) program.set1i(name.c_str(), static_cast<int>(v[0]));
  else if (type == GL_FLOAT) program.set1f(name.c_str(), v[0]);
  else if (type == GL_FLOAT_VEC2 && v.size() >= 2) program.set2f(name.c_str(), v[0], v[1]);
  else if (type == GL_FLOAT_VEC3 && v.size() >= 3) program.set3f(name.c_str(), v[0], v[1], v[2]);
  else if (type == GL_FLOAT_VEC4 && v.size() >= 4) program.set4f(name.c_str(), v[0], v[1], v[2], v[3]);
}

std::string imageKey(const NoiseTextureBinding& image) {
  return image.path + (image.srgb ? ":s" : ":l") + (image.premultiply ? ":p" : ":a") +
      (image.linear ? ":b" : ":n") + (image.mirror ? ":m" : image.repeat ? ":r" : ":c");
}

struct ShaderToken { std::string text; std::size_t begin{}, end{}; };
struct ShaderEdit { std::size_t begin{}, end{}; std::string text; int priority{}; };

std::vector<ShaderToken> shaderTokens(const std::string& source) {
  std::vector<ShaderToken> result;
  for (std::size_t i = 0; i < source.size();) {
    if (std::isspace(static_cast<unsigned char>(source[i]))) { ++i; continue; }
    if (source.compare(i, 2, "//") == 0 || source[i] == '#') {
      do {
        const auto end = source.find('\n', i);
        if (end == std::string::npos) { i = source.size(); break; }
        const bool continued = end > 0 && (source[end - 1] == '\\' ||
            (end > 1 && source[end - 1] == '\r' && source[end - 2] == '\\'));
        i = end + 1;
        if (!continued) break;
      } while (i < source.size());
      continue;
    }
    if (source.compare(i, 2, "/*") == 0) {
      const auto end = source.find("*/", i + 2);
      i = end == std::string::npos ? source.size() : end + 2;
      continue;
    }
    const auto begin = i++;
    if (std::isalpha(static_cast<unsigned char>(source[begin])) || source[begin] == '_') {
      while (i < source.size() && (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '_')) ++i;
    }
    result.push_back({source.substr(begin, i - begin), begin, i});
  }
  return result;
}

// Sampler aliases carry their logical rectangle through functions and macros. Aliases
// follow lexical scopes so a local variable may safely reuse a global sampler's name.
std::string guardedSource(std::string source) {
  static const std::regex varying(R"(\b(?:varying|in)\s+(?:(?:highp|mediump|lowp)\s+)?vec2\s+uv\s*;)");
  const bool hasUv = std::regex_search(source, varying);
  if (hasUv) {
    source = std::regex_replace(source, varying, "highp vec2 uv;");
    source = std::regex_replace(source, std::regex(R"(void\s+main\s*\(\s*(?:void\s*)?\))"), "void nfMain()");
  }
  const auto tokens = shaderTokens(source);
  std::vector<ShaderEdit> edits;
  std::set<std::string> globals;
  std::unordered_map<std::size_t, std::string> declarations;
  const auto insert = [&](std::size_t at, std::string text, int priority = 0) {
    edits.push_back({at, at, std::move(text), priority});
  };
  const auto define = [](const std::set<std::string>& names) {
    std::string result;
    for (const auto& name : names) result += "#define " + name + " nfSampler_" + name + ", nfRect_" + name + "\n";
    return result;
  };
  const auto undefine = [](const std::set<std::string>& names) {
    std::string result;
    for (const auto& name : names) result += "#undef " + name + "\n";
    return result;
  };
  const auto precision = [](const std::string& word) { return word == "lowp" || word == "mediump" || word == "highp"; };
  const auto type = [](std::string_view word) {
    static constexpr std::string_view types[]{"float", "int", "uint", "bool", "vec2", "vec3", "vec4",
        "bvec2", "bvec3", "bvec4", "ivec2", "ivec3", "ivec4", "uvec2", "uvec3", "uvec4",
        "mat2", "mat3", "mat4", "mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4",
        "mat4x2", "mat4x3", "mat4x4"};
    return std::find(std::begin(types), std::end(types), word) != std::end(types);
  };
  for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
    if (tokens[i].text != "sampler2D") continue;
    const auto& name = tokens[i + 1];
    const bool uniform = i > 0 && (tokens[i - 1].text == "uniform" ||
        (precision(tokens[i - 1].text) && i > 1 && tokens[i - 2].text == "uniform"));
    declarations[i + 1] = name.text;
    edits.push_back({name.begin, name.end, "nfSampler_" + name.text +
        (uniform ? "" : ", highp vec4 nfRect_" + name.text)});
    if (!uniform) continue;
    globals.insert(name.text);
    auto end = i + 2;
    while (end < tokens.size() && tokens[end].text != ";") ++end;
    if (end < tokens.size()) insert(tokens[end].end, "\nuniform highp vec4 nfRect_" + name.text + ";\n");
  }
  std::unordered_map<std::size_t, std::size_t> pairs;
  std::vector<std::size_t> parentheses, braces;
  std::size_t firstGlobal = 0;
  for (const auto& token : tokens) if (token.text == "uniform") { firstGlobal = token.begin; break; }
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto& word = tokens[i].text;
    auto* stack = word == "(" || word == ")" ? &parentheses : word == "{" || word == "}" ? &braces : nullptr;
    if (stack == nullptr) continue;
    if (word == "(" || word == "{") stack->push_back(i);
    else if (!stack->empty()) { const auto start = stack->back(); stack->pop_back(); pairs[start] = i; pairs[i] = start; }
  }
  int depth = 0;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto& word = tokens[i].text;
    if (word == "{" && depth++ == 0 && i > 0 && tokens[i - 1].text == ")") {
      if (!pairs.contains(i - 1) || !pairs.contains(i) || pairs[i - 1] < 2) continue;
      const auto opening = pairs[i - 1], closing = pairs[i];
      auto start = opening - 2;
      while (start > 0 && precision(tokens[start - 1].text)) --start;
      firstGlobal = std::min(firstGlobal, tokens[start].begin);
      auto names = globals;
      std::set<std::string> parameters;
      for (std::size_t j = opening + 1; j < i - 1; ++j) {
        if (declarations.contains(j)) { parameters.insert(declarations[j]); names.insert(declarations[j]); }
        else if (type(tokens[j - 1].text)) names.erase(tokens[j].text);
      }
      insert(tokens[start].begin, "\n" + undefine(globals), 1);
      insert(tokens[i].end, "\n" + define(names), -1);
      auto all = globals; all.insert(parameters.begin(), parameters.end());
      insert(tokens[closing].begin, "\n" + undefine(all), 1);
      insert(tokens[closing].end, "\n" + define(globals), -1);
      struct Scope { std::size_t end; std::set<std::string> names; };
      std::vector<Scope> scopes{{closing, names}};
      for (std::size_t j = i + 1; j < closing; ++j) {
        if (j == scopes.back().end) {
          const auto previous = std::move(scopes.back()); scopes.pop_back();
          if (!scopes.empty()) {
            std::set<std::string> restored;
            for (const auto& name : scopes.back().names) if (!previous.names.contains(name)) restored.insert(name);
            insert(tokens[j].end, "\n" + define(restored), -1);
          }
        }
        if (tokens[j].text == "{" && pairs.contains(j)) scopes.push_back({pairs[j], scopes.back().names});
        if (type(tokens[j - 1].text) && scopes.back().names.erase(tokens[j].text)) {
          insert(tokens[j].begin, "\n#undef " + tokens[j].text + "\n", 1);
        }
      }
    } else if (word == "}") --depth;
    else if (depth == 0 && word == ";" && i > 0 && tokens[i - 1].text == ")" && pairs.contains(i - 1)) {
      const auto opening = pairs[i - 1];
      if (opening < 2 || tokens[opening - 2].text == "=") continue;
      auto start = opening - 2;
      while (start > 0 && precision(tokens[start - 1].text)) --start;
      if (!type(tokens[start].text) && tokens[start].text != "void") continue;
      firstGlobal = std::min(firstGlobal, tokens[start].begin);
      insert(tokens[start].begin, "\n" + undefine(globals), 1);
      insert(tokens[i].end, "\n" + define(globals), -1);
    }
  }
  insert(firstGlobal, "\n" + define(globals), -2);
  std::stable_sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) {
    if (a.begin != b.begin) return a.begin > b.begin;
    if (a.end != b.end) return a.end > b.end;
    return a.priority > b.priority;
  });
  for (const auto& edit : edits) source.replace(edit.begin, edit.end - edit.begin, edit.text);
  static const char* helpers = R"(
precision highp float;
uniform highp vec2 nfOrigin;
uniform highp vec2 nfLogicalSize;
vec4 nfFragment(){return vec4(gl_FragCoord.xy-nfOrigin,gl_FragCoord.zw);}
vec4 nfSample(sampler2D s,vec4 r,vec2 p){return texture(s,r.xy+p*r.zw);}
vec4 nfSample(sampler2D s,vec4 r,vec2 p,float b){return texture(s,r.xy+p*r.zw,b);}
vec4 nfProj(sampler2D s,vec4 r,vec3 p){return nfSample(s,r,p.xy/p.z);}
vec4 nfProj(sampler2D s,vec4 r,vec4 p){return nfSample(s,r,p.xy/p.w);}
vec4 nfProj(sampler2D s,vec4 r,vec3 p,float b){return nfSample(s,r,p.xy/p.z,b);}
vec4 nfProj(sampler2D s,vec4 r,vec4 p,float b){return nfSample(s,r,p.xy/p.w,b);}
ivec2 nfSize(sampler2D s,vec4 r,int l){return ivec2(round(vec2(textureSize(s,l))*r.zw));}
vec4 nfFetch(sampler2D s,vec4 r,ivec2 p,int l){return texelFetch(s,p+ivec2(round(r.xy*vec2(textureSize(s,l)))),l);}
vec4 nfLod(sampler2D s,vec4 r,vec2 p,float l){return textureLod(s,r.xy+p*r.zw,l);}
vec4 nfGrad(sampler2D s,vec4 r,vec2 p,vec2 x,vec2 y){return textureGrad(s,r.xy+p*r.zw,x*r.zw,y*r.zw);}
#define gl_FragCoord nfFragment()
#define texture nfSample
#define textureProj nfProj
#define textureSize nfSize
#define texelFetch nfFetch
#define textureLod nfLod
#define textureGrad nfGrad
)";
  return helpers + source + (hasUv ? "\nvoid main(){uv=nfFragment().xy/nfLogicalSize;nfMain();}\n" : "");
}

void textureChannels(gl::Texture& texture, int channels) {
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture.id());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, channels == 1 ? GL_ZERO : GL_GREEN);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, channels < 4 ? GL_ZERO : GL_BLUE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, channels < 4 ? GL_ONE : GL_ALPHA);
}

void sampler(gl::ShaderProgram& program, const std::string& name, const gl::Texture& texture,
    const NoiseTargetFrame& frame, int& unit) {
  const auto uniform = "nfSampler_" + name;
  if (program.uniform(uniform.c_str()) < 0) return;
  glActiveTexture(GL_TEXTURE0 + unit);
  glBindTexture(GL_TEXTURE_2D, texture.id());
  program.set1i(uniform.c_str(), unit++);
  program.set2f((name + "Size").c_str(), static_cast<float>(frame.width),
      static_cast<float>(frame.height));
  program.set4f(("nfRect_" + name).c_str(),
      static_cast<float>(frame.paddingX) / frame.physicalWidth(),
      static_cast<float>(frame.paddingY) / frame.physicalHeight(),
      static_cast<float>(frame.width) / frame.physicalWidth(),
      static_cast<float>(frame.height) / frame.physicalHeight());
}

} // namespace

std::vector<NoiseTextureBinding> noiseTextureBindings(const std::string& source) {
  static const std::regex declaration(R"(uniform\s+(?:(?:highp|mediump|lowp)\s+)?sampler2D\s+(\w+)\s*;)");
  std::vector<NoiseTextureBinding> result;
  std::istringstream lines(source);
  std::string line, previous;
  while (std::getline(lines, line)) {
    std::smatch match;
    if (std::regex_search(line, match, declaration)) previous = match[1].str();
    const auto at = line.find("@texture");
    if (at == std::string::npos || previous.empty()) continue;
    NoiseTextureBinding image;
    image.name = previous;
    std::istringstream options(line.substr(at + 8));
    options >> image.path;
    std::string option;
    while (options >> option) {
      const auto separator = option.find('=');
      if (separator == std::string::npos) continue;
      const auto key = option.substr(0, separator), value = option.substr(separator + 1);
      if (key == "wrap") { image.repeat = value == "repeat"; image.mirror = value == "mirror"; }
      else if (key == "filter") image.linear = value == "linear";
      else if (key == "colorspace") image.srgb = value == "srgb";
      else if (key == "alphaMode") image.premultiply = value == "premult";
    }
    if (!image.path.empty()) result.push_back(std::move(image));
    previous.clear();
  }
  return result;
}

NoiseTargetFrame noiseTargetFrame(int width, int height, float scaleX, float scaleY,
    int paddingX, int paddingY) noexcept {
  width = std::max(1, width);
  height = std::max(1, height);
  NoiseTargetFrame frame;
  frame.width = std::max(1, static_cast<int>(std::floor(width * scaleX)));
  frame.height = std::max(1, static_cast<int>(std::floor(height * scaleY)));
  frame.paddingX = static_cast<int>(std::ceil(static_cast<double>(paddingX) * frame.width / width));
  frame.paddingY = static_cast<int>(std::ceil(static_cast<double>(paddingY) * frame.height / height));
  return frame;
}

bool invertedNoiseCoveredForTest(int overlapCount, bool single) noexcept {
  return single ? overlapCount == 1 : (overlapCount & 1) != 0;
}

struct RpeNoisePass::TouchTimelines {
  std::unordered_map<std::string, RpeNoiseTouchTimeline> entries;
};

RpeNoisePass::Resource::~Resource() { if (stencil) glDeleteRenderbuffers(1, &stencil); }

RpeNoisePass::RpeNoisePass() = default;
RpeNoisePass::~RpeNoisePass() { release(); }
bool RpeNoisePass::ready() const noexcept {
  return copy_.valid() && maskProgram_.valid() && downsample_.valid() &&
      std::all_of(resources_.begin(), resources_.end(), [](const auto& resource) {
    return !resource->normal.passes.empty();
  });
}

void RpeNoisePass::release() noexcept {
  resources_.clear();
  timelines_.reset();
  runtimes_.clear();
  runtimeSource_ = nullptr;
  copy_.reset(); maskProgram_.reset(); downsample_.reset();
  if (maskVao_) glDeleteVertexArrays(1, &maskVao_);
  if (maskVbo_) glDeleteBuffers(1, &maskVbo_);
  maskVao_ = maskVbo_ = 0;
  for (auto& target : result_) target.reset();
}

void RpeNoisePass::resize(int width, int height) {
  width_ = std::max(1, width);
  height_ = std::max(1, height);
}

void RpeNoisePass::clearTarget(gl::Framebuffer& target, bool opaqueAlpha) {
  target.bind();
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0F, 0.0F, 0.0F, opaqueAlpha ? 1.0F : 0.0F);
  glClear(GL_COLOR_BUFFER_BIT);
}

bool RpeNoisePass::loadChannel(const std::filesystem::path& root,
    const std::string& mainSource, const nlohmann::json* source, Resource& resource,
    Channel& result) {
  if (source == nullptr || !source->is_object()) return false;
  const auto& config = *source;
  if (const auto padding = config.find("padding"); padding != config.end()) {
    if (padding->is_number()) result.paddingPixels = std::max(0.0F, padding->get<float>());
    else if (padding->is_object()) {
      result.paddingPixels = padding->value("pixels", 0.0F);
      result.paddingWidth = padding->value("screenWidth", 0.0F);
      result.paddingHeight = padding->value("screenHeight", 0.0F);
      result.paddingScreen = padding->value("screen", true);
      result.geometryOnly = padding->value("geometryOnly", false);
    }
  }
  if (const auto mask = config.find("blockMask"); mask != config.end() && mask->is_object()) {
    result.blockMaskScaleX = std::max(0.001F, mask->value("scaleX", 1.0F));
    result.blockMaskScaleY = std::max(0.001F, mask->value("scaleY", 1.0F));
  }
  if (const auto targets = config.find("targets"); targets != config.end() && targets->is_object()) {
    for (const auto& [name, value] : targets->items()) {
      if (!value.is_object()) continue;
      TargetSpec spec;
      spec.scaleX = std::max(0.001F, value.value("scaleX", 1.0F));
      spec.scaleY = std::max(0.001F, value.value("scaleY", 1.0F));
      const auto format = value.value("format", "rgba8");
      spec.channels = format == "r8" ? 1 : format == "rg8" ? 2 : 4;
      spec.linear = value.value("filter", "nearest") == "linear";
      spec.noClear = value.value("noClear", false);
      result.targets[name] = spec;
    }
  }
  const auto passes = config.find("passes");
  if (passes == config.end() || !passes->is_array()) return false;
  resource.parameterDefaults = noiseUniformDefaults(mainSource);
  for (const auto& item : *passes) {
    if (!item.is_object()) continue;
    const std::string shader = item.value("shader", ""), output = item.value("output", "");
    if (shader.empty() || output.empty()) return false;
    const auto file = root / platform::pathFromUtf8(shader);
    const auto passSource = readText(file);
    if (passSource.empty()) return false;
    Pass pass;
    pass.output = output.substr(0, output.find('.'));
    if (const auto dot = output.find('.'); dot != std::string::npos && dot + 1 < output.size()) {
      pass.component = output[dot + 1];
    }
    if (const auto inputs = item.find("inputs"); inputs != item.end() && inputs->is_object()) {
      for (const auto& [name, value] : inputs->items()) if (value.is_string()) pass.inputs[name] = value.get<std::string>();
    }
    if (const auto constants = item.find("constants"); constants != item.end() && constants->is_object()) {
      for (const auto& [name, value] : constants->items()) pass.constants[name] = numberArray(value);
    }
    auto& program = resource.programs[shader];
    if (!program) {
      const auto code = guardedSource(passSource);
      program = std::make_unique<gl::ShaderProgram>();
      if (!program->build(fullscreenVertexSource(), code)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise material %s: %s",
            platform::pathToUtf8(file).c_str(), program->log().c_str());
        return false;
      }
    }
    pass.program = program.get();
    if (pass.output != "$screen" && !result.targets.contains(pass.output)) return false;
    if (pass.component != '\0' && (pass.output == "$screen" ||
        std::string_view("rgba").substr(0, result.targets.at(pass.output).channels).find(pass.component) == std::string_view::npos)) return false;
    for (const auto& [name, target] : pass.inputs) if (target != "$screen" && !result.targets.contains(target)) return false;
    if (!resource.imageBindings.contains(shader)) resource.imageBindings[shader] = noiseTextureBindings(passSource);
    pass.images = resource.imageBindings.at(shader);
    for (auto& image : pass.images) {
      image.path = platform::pathToUtf8(file.parent_path() / platform::pathFromUtf8(image.path));
      const auto key = imageKey(image);
      if (resource.images.contains(key)) continue;
      auto decoded = asset::decodeImage(platform::pathFromUtf8(image.path));
      if (!decoded.valid()) return false;
      std::vector<std::uint8_t> flipped(decoded.pixels.size());
      for (int y = 0; y < decoded.height; ++y) {
        for (int x = 0; x < decoded.width; ++x) {
          const auto from = (static_cast<std::size_t>(decoded.height - 1 - y) * decoded.width + x) * 4;
          const auto to = (static_cast<std::size_t>(y) * decoded.width + x) * 4;
          flipped[to + 3] = decoded.pixels[from + 3];
          for (int c = 0; c < 3; ++c) {
            double value = decoded.pixels[from + c] / 255.0;
            if (image.srgb) value = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
            if (image.premultiply) value *= flipped[to + 3] / 255.0;
            flipped[to + c] = static_cast<std::uint8_t>(std::clamp(value * 255.0 + 0.5, 0.0, 255.0));
          }
        }
      }
      auto& texture = resource.images[key];
      if (!texture.uploadRgba(decoded.width, decoded.height, flipped.data())) return false;
      texture.setFilter(image.linear);
      texture.setWrapRepeat(image.repeat, image.repeat);
      if (image.mirror) texture.setWrapMirrored(true, true);
    }
    GLint maximumSamplers = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &maximumSamplers);
    int samplers = (program->uniform("nfSampler_screenTexture") >= 0) + (program->uniform("nfSampler_blockMask") >= 0);
    for (const auto& [name, target] : pass.inputs) samplers += program->uniform(("nfSampler_" + name).c_str()) >= 0;
    for (const auto& image : pass.images) samplers += program->uniform(("nfSampler_" + image.name).c_str()) >= 0;
    if (samplers > maximumSamplers) return false;
    result.passes.push_back(std::move(pass));
  }
  return !result.passes.empty();
}

std::unique_ptr<RpeNoisePass::Resource> RpeNoisePass::loadResource(const game::RpeNoiseLayer& layer) {
  auto resource = std::make_unique<Resource>();
  resource->layerId = layer.id;
  resource->skin = layer.skin;
  std::filesystem::path root;
  if (layer.skin.empty()) {
    static constexpr const char* files[] = {"config.json", "main.glsl", "composeActive.glsl",
        "composeDisabled.glsl", "copy.glsl", "disabled.glsl", "edge.glsl", "glow.glsl",
        "glowExtract.glsl", "ready.glsl", "touchMask.glsl", "tex/BlockNoise1.png",
        "tex/FD_Noise.png", "tex/PointNoise.png"};
    for (const auto* file : files) {
      const auto path = platform::AssetManager::materialize(assetRoot_, std::string("noise_skins/NoiseField/") + file);
      if (path.empty()) return resource;
      if (std::string_view(file) == "main.glsl") root = path.parent_path();
    }
  } else root = packDirectory_ / platform::pathFromUtf8(layer.skin);
  const auto main = readText(root / "main.glsl");
  auto config = nlohmann::json::parse(readText(root / "config.json"), nullptr, false);
  if (config.is_object()) {
    const auto* normal = config.contains("passes") ? &config : config.contains("normal") ? &config["normal"] : nullptr;
    if (!loadChannel(root, main, normal, *resource, resource->normal)) resource->normal = {};
    if (config.contains("lowPerformance")) {
      auto low = config["lowPerformance"];
      if (low.is_object() && !low.contains("padding") && config.contains("padding")) low["padding"] = config["padding"];
      resource->hasLow = loadChannel(root, main, &low, *resource, resource->low);
      if (!resource->hasLow) { resource->low = {}; resource->normal = {}; }
    }
  } else if (!main.empty()) {
    nlohmann::json single = {{"passes", {{{"shader", "main.glsl"}, {"output", "$screen"}}}}};
    if (!loadChannel(root, main, &single, *resource, resource->normal)) resource->normal = {};
  }
  if (resource->normal.passes.empty()) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
      "[render] noise layer %s could not load %s", layer.id.c_str(), platform::pathToUtf8(root).c_str());
  return resource;
}

bool RpeNoisePass::prepare(const std::filesystem::path& packDirectory,
    const std::vector<game::RpeNoiseLayer>& layers, const std::filesystem::path& assetRoot,
    gl::Texture*, gl::Texture*, gl::Texture*) {
  release();
  packDirectory_ = packDirectory;
  assetRoot_ = assetRoot;
  timelines_ = std::make_unique<TouchTimelines>();
  if (!copy_.build(fullscreenVertexSource(), kCopy) ||
      !maskProgram_.build(kMaskVertex, kMaskFragment) ||
      !downsample_.build(fullscreenVertexSource(), guardedSource(kDownsample)) ||
      !FullscreenQuad::instance().ensure()) return false;
  glGenVertexArrays(1, &maskVao_);
  glGenBuffers(1, &maskVbo_);
  glBindVertexArray(maskVao_);
  glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  for (const auto& layer : layers) resources_.push_back(loadResource(layer));
  return ready();
}

void RpeNoisePass::copyRegion(gl::Texture& source, const float* rect, const float* bounds) {
  copy_.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, source.id());
  copy_.set1i("sourceTexture", 0);
  copy_.set4f("sourceRect", rect[0], rect[1], rect[2], rect[3]);
  copy_.set4f("sourceBounds", bounds ? bounds[0] + 0.5F / source.width() : 0.0F,
      bounds ? bounds[1] + 0.5F / source.height() : 0.0F,
      bounds ? bounds[0] + bounds[2] - 0.5F / source.width() : 1.0F,
      bounds ? bounds[1] + bounds[3] - 0.5F / source.height() : 1.0F);
  FullscreenQuad::instance().draw();
}

bool RpeNoisePass::geometryMask(Resource& resource, const std::vector<game::RpeNoiseArea>& areas,
    const std::string& layerId, double seconds, int paddingX, int paddingY,
    bool singleInversion, const game::RpeCameraFrame* camera, float cameraViewScale) {
  const auto full = noiseTargetFrame(fieldWidth_, fieldHeight_, 1, 1, paddingX, paddingY);
  const bool resized = resource.fullMask.width() != full.physicalWidth() || resource.fullMask.height() != full.physicalHeight();
  if (!resource.fullMask.resize(full.physicalWidth(), full.physicalHeight()) ||
      !resource.mask.resize(resource.maskFrame.physicalWidth(), resource.maskFrame.physicalHeight())) return false;
  if (resized || !resource.stencil) {
    if (!resource.stencil) glGenRenderbuffers(1, &resource.stencil);
    GLint previous = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &previous);
    glBindRenderbuffer(GL_RENDERBUFFER, resource.stencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, full.physicalWidth(), full.physicalHeight());
    resource.fullMask.bind();
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, resource.stencil);
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previous));
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
  }
  resource.fullMask.color().setFilter(false);
  resource.mask.color().setFilter(false);
  textureChannels(resource.fullMask.color(), 1);
  textureChannels(resource.mask.color(), 1);
  struct Geometry {
    std::array<std::array<float, 4>, 4> points;
    game::RpeNoiseState state;
    bool invert;
  };
  std::vector<Geometry> geometry;
  resource.guardSides = 0;
  const double scale = std::max(fieldWidth_ / 1350.0, fieldHeight_ / 900.0);
  const bool perspective = camera != nullptr && camera->active;
  const auto basis = perspective ? camera->basis() : std::array<std::array<double, 3>, 3>{};
  constexpr double pi = 3.14159265358979323846;
  const double focal = perspective ? 450.0 / std::tan(camera->fov * pi / 360.0) : 0.0;
  for (std::size_t index = 0; index < areas.size(); ++index) {
    const auto& area = areas[index];
    if (area.layerId != layerId || seconds < area.appear || seconds >= area.disappear) continue;
    const auto sample = runtimes_[index].sample(seconds);
    if (sample.state == game::RpeNoiseState::HiddenBefore || sample.state == game::RpeNoiseState::HiddenAfter ||
        sample.scaleX == 0 || sample.scaleY == 0 || area.left == area.right || area.top == area.bottom) continue;
    const auto display = game::rpeNoiseDisplaySample(sample, static_cast<double>(fieldWidth_) / fieldHeight_);
    Geometry shape{{}, sample.state, area.invert};
    for (std::size_t i = 0; i < display.points.size(); ++i) {
      const auto& p = display.points[i];
      double x = p.x * scale, y = p.y * scale, w = 1.0, z = 0.0;
      if (perspective) {
        const std::array<double, 3> relative{x / cameraViewScale - camera->x,
            y / cameraViewScale - camera->y, -camera->z};
        const auto dot = [&](const auto& axis) { return axis[0] * relative[0] + axis[1] * relative[1] + axis[2] * relative[2]; };
        w = dot(basis[2]);
        x = focal * cameraViewScale * dot(basis[0]);
        y = focal * cameraViewScale * dot(basis[1]);
        z = (game::RPE_CAMERA_FAR + game::RPE_CAMERA_NEAR) / (game::RPE_CAMERA_FAR - game::RPE_CAMERA_NEAR) * w
            - 2.0 * game::RPE_CAMERA_FAR * game::RPE_CAMERA_NEAR / (game::RPE_CAMERA_FAR - game::RPE_CAMERA_NEAR);
      }
      shape.points[i] = perspective ? std::array<float, 4>{static_cast<float>(2.0 * x / full.physicalWidth()),
          static_cast<float>(2.0 * y / full.physicalHeight()), static_cast<float>(z), static_cast<float>(w)} :
          std::array<float, 4>{static_cast<float>(2.0 * ((fieldWidth_ * 0.5 + x + paddingX) / full.physicalWidth()) - 1.0),
          static_cast<float>(1.0 - 2.0 * ((fieldHeight_ * 0.5 - y + paddingY) / full.physicalHeight())), 0.0F, 1.0F};
      if (w <= 0) resource.guardSides = 15;
      else {
        const double px = fieldWidth_ * 0.5 + x / w, py = fieldHeight_ * 0.5 + y / w;
        if (px < paddingX) resource.guardSides |= 1;
        if (px > fieldWidth_ - paddingX) resource.guardSides |= 2;
        if (py < paddingY) resource.guardSides |= 4;
        if (py > fieldHeight_ - paddingY) resource.guardSides |= 8;
      }
    }
    geometry.push_back(std::move(shape));
  }
  clearTarget(resource.fullMask);
  glDisable(GL_STENCIL_TEST);
  glBlendEquation(GL_FUNC_ADD);
  maskProgram_.use();
  for (int bit = 0; bit < 6; ++bit) {
    const int group = bit / 2;
    const bool invert = bit % 2 != 0;
    std::vector<float> vertices;
    for (const auto& shape : geometry) {
      if (shape.invert != invert || !(group == 0 ? shape.state == game::RpeNoiseState::Active :
          group == 1 ? shape.state != game::RpeNoiseState::Active : shape.state == game::RpeNoiseState::Ready)) continue;
      for (const int corner : {0, 1, 2, 0, 2, 3}) vertices.insert(vertices.end(), shape.points[corner].begin(), shape.points[corner].end());
    }
    if (vertices.empty()) continue;
    glEnable(GL_STENCIL_TEST);
    glStencilMask(255); glClearStencil(0); glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_ALWAYS, 0, 255);
    glStencilOp(GL_KEEP, GL_KEEP, invert && !singleInversion ? GL_INVERT : GL_INCR);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glBindVertexArray(maskVao_); glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / 4));
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(invert ? GL_EQUAL : GL_LEQUAL, 1, invert && !singleInversion ? 1 : 255);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
    maskProgram_.set1f("bitValue", static_cast<float>(1 << bit) / 255.0F);
    FullscreenQuad::instance().draw();
    glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST);
  }
  glBindBuffer(GL_ARRAY_BUFFER, 0); glBindVertexArray(0);
  resource.mask.bind();
  downsample_.use();
  downsample_.set2f("nfOrigin", static_cast<float>(resource.maskFrame.paddingX), static_cast<float>(resource.maskFrame.paddingY));
  downsample_.set2f("nfLogicalSize", static_cast<float>(resource.maskFrame.width), static_cast<float>(resource.maskFrame.height));
  downsample_.set2f("screenSize", static_cast<float>(fieldWidth_), static_cast<float>(fieldHeight_));
  int unit = 0;
  sampler(downsample_, "screenTexture", resource.fullMask.color(), full, unit);
  FullscreenQuad::instance().draw();
  return true;
}

gl::Texture* RpeNoisePass::run(Resource& resource, const Channel& channel, gl::Texture& input,
    const game::RpeNoiseLayer& layer, double seconds,
    const std::vector<RpeNoiseTouchSample>& touches, const float* sourceRect) {
  const bool resized = resource.width != fieldWidth_ || resource.height != fieldHeight_ || resource.channel != layer.channel;
  const bool discontinuity = seconds < resource.lastSeconds || seconds - resource.lastSeconds > 1.0 ||
      resource.lastParameters != layer.parameters;
  const bool repeated = !resized && !discontinuity && resource.lastSeconds == seconds;
  resource.width = fieldWidth_; resource.height = fieldHeight_; resource.channel = layer.channel;
  const int px = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldWidth_ * channel.paddingWidth)));
  const int py = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldHeight_ * channel.paddingHeight)));
  resource.screenFrame = noiseTargetFrame(fieldWidth_, fieldHeight_, 1, 1,
      channel.paddingScreen ? px : 0, channel.paddingScreen ? py : 0);
  for (auto& screen : resource.screens) screen.resize(resource.screenFrame.physicalWidth(), resource.screenFrame.physicalHeight());
  const float identity[4]{0, 0, 1, 1};
  for (const auto& [name, spec] : channel.targets) {
    auto& target = resource.targets[name];
    const bool created = !target;
    if (!target) target = std::make_unique<Target>();
    target->spec = spec;
    target->frame = noiseTargetFrame(fieldWidth_, fieldHeight_, spec.scaleX, spec.scaleY, px, py);
    target->front.resize(target->frame.physicalWidth(), target->frame.physicalHeight());
    target->back.resize(target->frame.physicalWidth(), target->frame.physicalHeight());
    target->front.color().setFilter(spec.linear); target->back.color().setFilter(spec.linear);
    textureChannels(target->front.color(), spec.channels);
    textureChannels(target->back.color(), spec.channels);
    if (created || resized || discontinuity || !spec.noClear) {
      clearTarget(target->front, spec.channels < 4);
      clearTarget(target->back, spec.channels < 4);
      if (spec.noClear) resource.history.erase(name);
    }
    if (!spec.noClear) continue;
    auto& history = resource.history[name];
    if (!history) history = std::make_unique<gl::Framebuffer>();
    history->resize(target->frame.physicalWidth(), target->frame.physicalHeight());
    auto& from = repeated ? *history : target->front;
    auto& to = repeated ? target->front : *history;
    to.bind();
    copyRegion(from.color(), identity);
  }
  const bool clipGuard = channel.geometryOnly && !channel.paddingScreen &&
      std::none_of(channel.targets.begin(), channel.targets.end(), [](const auto& target) { return target.second.noClear; });
  const auto& sf = resource.screenFrame;
  const float screenRead[4]{sourceRect[0] - sourceRect[2] * sf.paddingX / sf.width,
      sourceRect[1] - sourceRect[3] * sf.paddingY / sf.height,
      sourceRect[2] * sf.physicalWidth() / sf.width,
      sourceRect[3] * sf.physicalHeight() / sf.height};
  resource.screens[0].bind();
  copyRegion(input, screenRead, sourceRect);
  int screenIndex = 0;
  for (const auto& pass : channel.passes) {
    auto named = resource.targets.find(pass.output);
    const bool screen = pass.output == "$screen" || named == resource.targets.end();
    auto& destination = screen ? resource.screens[1 - screenIndex] : named->second->back;
    const auto& frame = screen ? resource.screenFrame : named->second->frame;
    destination.bind();
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (!screen && pass.component != '\0') copyRegion(named->second->front.color(), identity);
    auto& program = *pass.program;
    program.use();
    program.set2f("nfOrigin", static_cast<float>(frame.paddingX), static_cast<float>(frame.paddingY));
    program.set2f("nfLogicalSize", static_cast<float>(frame.width), static_cast<float>(frame.height));
    program.set2f("screenSize", static_cast<float>(fieldWidth_), static_cast<float>(fieldHeight_));
    program.set2f("targetSize", static_cast<float>(frame.width), static_cast<float>(frame.height));
    program.set2f("targetTexelSize", 1.0F / frame.width, 1.0F / frame.height);
    program.set1f("time", static_cast<float>(seconds));
    program.set1i("touchCount", std::min(32, static_cast<int>(touches.size())));
    float points[128]{};
    for (std::size_t i = 0; i < touches.size() && i < 32; ++i) {
      points[i * 4] = touches[i].x; points[i * 4 + 1] = touches[i].y;
      points[i * 4 + 2] = touches[i].age; points[i * 4 + 3] = touches[i].held ? 1.0F : 0.0F;
    }
    program.set4fv("touchPoints", std::min(32, static_cast<int>(touches.size())), points);
    int unit = 0;
    sampler(program, "screenTexture", resource.screens[screenIndex].color(), sf, unit);
    sampler(program, "blockMask", resource.mask.color(), resource.maskFrame, unit);
    for (const auto& [name, target] : pass.inputs) {
      if (target == "$screen") sampler(program, name, resource.screens[screenIndex].color(), sf, unit);
      else if (const auto found = resource.targets.find(target); found != resource.targets.end()) {
        sampler(program, name, found->second->front.color(), found->second->frame, unit);
      }
    }
    for (const auto& image : pass.images) {
      const auto found = resource.images.find(imageKey(image));
      if (found == resource.images.end()) continue;
      sampler(program, image.name, found->second,
          {found->second.width(), found->second.height(), 0, 0}, unit);
    }
    for (const auto& [name, v] : resource.parameterDefaults) values(program, name, v);
    for (const auto& [name, v] : layer.parameters) if (resource.parameterDefaults.contains(name)) values(program, name, v);
    for (const auto& [name, v] : pass.constants) values(program, name, v);
    if (clipGuard && (frame.paddingX || frame.paddingY)) {
      const unsigned sides = resource.guardSides;
      glEnable(GL_SCISSOR_TEST);
      glScissor(sides & 1 ? 0 : frame.paddingX, sides & 4 ? 0 : frame.paddingY,
          frame.width + (sides & 1 ? frame.paddingX : 0) + (sides & 2 ? frame.paddingX : 0),
          frame.height + (sides & 4 ? frame.paddingY : 0) + (sides & 8 ? frame.paddingY : 0));
    }
    if (pass.component != '\0') glColorMask(pass.component == 'r', pass.component == 'g',
        pass.component == 'b', pass.component == 'a');
    FullscreenQuad::instance().draw();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (screen) screenIndex = 1 - screenIndex;
    else std::swap(named->second->front, named->second->back);
  }
  glDisable(GL_SCISSOR_TEST);
  resource.lastSeconds = seconds; resource.lastParameters = layer.parameters;
  return &resource.screens[screenIndex].color();
}

double RpeNoisePass::touchReleaseSeconds(const Resource& resource, const game::RpeNoiseLayer& layer) const {
  double release = 0.1;
  if (const auto it = resource.parameterDefaults.find("touchReleaseDuration"); it != resource.parameterDefaults.end() && !it->second.empty()) release = std::max(0.0F, it->second[0]);
  if (const auto it = layer.parameters.find("touchReleaseDuration"); it != layer.parameters.end() && !it->second.empty()) release = std::max(0.0F, it->second[0]);
  return release;
}

void RpeNoisePass::updateTouches(const std::vector<RpeNoiseTouch>& touches, double seconds,
    const std::vector<game::RpeNoiseLayer>& layers) {
  if (!timelines_) return;
  for (std::size_t i = 0; i < layers.size() && i < resources_.size(); ++i) {
    // Store raw screen positions. Each draw resolves them into that frame's stage domain.
    timelines_->entries[layers[i].id].update(touches, seconds,
        touchReleaseSeconds(*resources_[i], layers[i]));
  }
}

gl::Texture* RpeNoisePass::draw(gl::Texture& scene, const std::vector<game::RpeNoiseArea>& areas,
    const std::vector<game::RpeNoiseLayer>& layers, double seconds, float stageX, float stageY,
    float stageWidth, float stageHeight, bool singleInversion, const std::vector<RpeNoiseTouch>& touches,
    const game::RpeCameraFrame* camera, float cameraViewScale, int layerMask, float revealScale,
    double shaderTimeOffsetSec) {
  if (!ready() || width_ <= 0 || height_ <= 0 || !(layerMask & 2)) return &scene;
  if (runtimeSource_ != areas.data() || runtimes_.size() != areas.size()) {
    runtimes_.clear(); runtimes_.reserve(areas.size());
    for (const auto& area : areas) runtimes_.emplace_back(area);
    runtimeSource_ = areas.data();
  }
  GLint oldFbo = 0, viewport[4]{}, factors[4]{}, equations[2]{}, colorMask[4]{}, scissorBox[4]{}, stencilClear = 0;
  const GLenum stencilNames[2][7] = {
      {GL_STENCIL_FUNC, GL_STENCIL_REF, GL_STENCIL_VALUE_MASK, GL_STENCIL_WRITEMASK,
       GL_STENCIL_FAIL, GL_STENCIL_PASS_DEPTH_FAIL, GL_STENCIL_PASS_DEPTH_PASS},
      {GL_STENCIL_BACK_FUNC, GL_STENCIL_BACK_REF, GL_STENCIL_BACK_VALUE_MASK, GL_STENCIL_BACK_WRITEMASK,
       GL_STENCIL_BACK_FAIL, GL_STENCIL_BACK_PASS_DEPTH_FAIL, GL_STENCIL_BACK_PASS_DEPTH_PASS}};
  GLint stencilState[2][7]{};
  for (int face = 0; face < 2; ++face) for (int i = 0; i < 7; ++i) glGetIntegerv(stencilNames[face][i], &stencilState[face][i]);
  glGetIntegerv(GL_STENCIL_CLEAR_VALUE, &stencilClear);
  glGetIntegerv(GL_BLEND_EQUATION_RGB, &equations[0]);
  glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equations[1]);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo); glGetIntegerv(GL_VIEWPORT, viewport);
  glGetIntegerv(GL_BLEND_SRC_RGB, &factors[0]); glGetIntegerv(GL_BLEND_DST_RGB, &factors[1]);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &factors[2]); glGetIntegerv(GL_BLEND_DST_ALPHA, &factors[3]);
  glGetIntegerv(GL_COLOR_WRITEMASK, colorMask);
  glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
  const bool blend = glIsEnabled(GL_BLEND), scissor = glIsEnabled(GL_SCISSOR_TEST), depth = glIsEnabled(GL_DEPTH_TEST);
  const bool stencil = glIsEnabled(GL_STENCIL_TEST), cull = glIsEnabled(GL_CULL_FACE), alphaCoverage = glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
  glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  fieldWidth_ = std::max(1, static_cast<int>(std::lround(stageWidth)));
  fieldHeight_ = std::max(1, static_cast<int>(std::lround(stageHeight)));
  const float scale = std::clamp(revealScale, 0.05F, 1.0F);
  const float outputWidth = stageWidth * scale, outputHeight = stageHeight * scale;
  const float left = stageX + (stageWidth - outputWidth) * 0.5F;
  const float top = stageY + (stageHeight - outputHeight) * 0.5F;
  const float sourceRect[4]{left / width_, 1.0F - (top + outputHeight) / height_, outputWidth / width_, outputHeight / height_};
  const float identity[4]{0, 0, 1, 1};
  gl::Texture* current = &scene;
  int resultIndex = 0;
  for (std::size_t i = 0; i < layers.size() && i < resources_.size(); ++i) {
    auto& resource = *resources_[i];
    const auto& layer = layers[i];
    const Channel& channel = layer.channel == "low" && resource.hasLow ? resource.low : resource.normal;
    if (channel.passes.empty()) continue;
    const bool visible = std::any_of(areas.begin(), areas.end(), [&](const auto& area) {
      return area.layerId == layer.id && seconds >= area.appear && seconds < area.disappear;
    });
    auto& raw = timelines_->entries[layer.id].update(touches, seconds, touchReleaseSeconds(resource, layer));
    if (!visible && raw.empty() && layer.skin.empty() &&
        std::none_of(channel.targets.begin(), channel.targets.end(), [](const auto& target) { return target.second.noClear; })) continue;
    const int px = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldWidth_ * channel.paddingWidth)));
    const int py = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldHeight_ * channel.paddingHeight)));
    resource.maskFrame = noiseTargetFrame(fieldWidth_, fieldHeight_, channel.blockMaskScaleX, channel.blockMaskScaleY, px, py);
    if (!geometryMask(resource, areas, layer.id, seconds, px, py,
            !layer.skin.empty() || singleInversion, camera, cameraViewScale)) continue;
    auto samples = raw;
    for (auto& point : samples) {
      point.x = (point.x - left) / outputWidth;
      point.y = 1.0F - (point.y - top) / outputHeight;
    }
    auto* output = run(resource, channel, *current, layer, seconds + shaderTimeOffsetSec, samples, sourceRect);
    auto& target = result_[resultIndex];
    target.resize(width_, height_); target.bind();
    copyRegion(*current, identity);
    glViewport(static_cast<int>(std::lround(left)), static_cast<int>(std::lround(height_ - top - outputHeight)),
        std::max(1, static_cast<int>(std::lround(outputWidth))), std::max(1, static_cast<int>(std::lround(outputHeight))));
    const auto& sf = resource.screenFrame;
    const float crop[4]{static_cast<float>(sf.paddingX) / sf.physicalWidth(),
        static_cast<float>(sf.paddingY) / sf.physicalHeight(),
        static_cast<float>(sf.width) / sf.physicalWidth(), static_cast<float>(sf.height) / sf.physicalHeight()};
    copyRegion(*output, crop);
    current = &target.color(); resultIndex = 1 - resultIndex;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glBlendFuncSeparate(factors[0], factors[1], factors[2], factors[3]);
  glBlendEquationSeparate(equations[0], equations[1]);
  glClearStencil(stencilClear);
  for (int face = 0; face < 2; ++face) {
    const auto side = face == 0 ? GL_FRONT : GL_BACK;
    const auto* state = stencilState[face];
    glStencilFuncSeparate(side, state[0], state[1], state[2]);
    glStencilMaskSeparate(side, state[3]);
    glStencilOpSeparate(side, state[4], state[5], state[6]);
  }
  if (stencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
  if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
  if (alphaCoverage) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
  glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
  if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
  if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
  if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  return current;
}

} // namespace rechigros::render::fx
