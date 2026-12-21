#include "rechigros/render/fx/RpeNoisePass.hpp"

#include "RpeNoiseMaterial.hpp"
#include "rechigros/game/RpeCamera.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/asset/TextureCache.hpp"
#include "rechigros/render/fx/BlockCompositePass.hpp"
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
const char* kWarningVertex = R"(
layout(location=0) in vec4 aPosition;
layout(location=1) in vec4 aFade;
out vec4 warningFade;
void main() { gl_Position = aPosition; warningFade = aFade; }
)";
const char* kWarningFragment = R"(
in vec4 warningFade;
out vec4 fragmentColor;
void main() { fragmentColor = floor(warningFade * 255.0 + 0.5) / 255.0; }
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

// The shader adapter keeps logical sampling coordinates independent of guard-band storage.
std::string guardedSource(const std::string& source) {
  auto result = paddedRpeNoiseShader(source);
  for (const auto& [from, to] : {std::pair{"rpenGuardSampler_", "nfSampler_"},
      std::pair{"rpenGuardRect_", "nfRect_"}, std::pair{"rpenGuardOrigin", "nfOrigin"},
      std::pair{"rpenGuardLogicalSize", "nfLogicalSize"}}) {
    for (std::size_t at = 0; (at = result.find(from, at)) != std::string::npos;) {
      result.replace(at, std::char_traits<char>::length(from), to);
      at += std::char_traits<char>::length(to);
    }
  }
  return result;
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

struct RpeNoisePass::DefaultMaterial {
  asset::TextureCache maps;
  BlockCompositePass pass;
  std::vector<BlockMaskQuad> hover;
  ~DefaultMaterial() { pass.release(); }
};

struct RpeNoisePass::TouchTimelines {
  std::unordered_map<std::string, RpeNoiseTouchTimeline> entries;
};

RpeNoisePass::Resource::~Resource() { if (stencil) glDeleteRenderbuffers(1, &stencil); }

RpeNoisePass::RpeNoisePass() = default;
RpeNoisePass::~RpeNoisePass() { release(); }
bool RpeNoisePass::hasTouchFeedback() const noexcept {
  return timelines_ && std::any_of(timelines_->entries.begin(), timelines_->entries.end(),
      [](const auto& entry) { return !entry.second.empty(); });
}

bool RpeNoisePass::ready() const noexcept {
  return copy_.valid() && maskProgram_.valid() && downsample_.valid() && warningProgram_.valid() &&
      std::all_of(resources_.begin(), resources_.end(), [](const auto& resource) {
    return resource->skin.empty() || !resource->normal.passes.empty();
  });
}

void RpeNoisePass::release() noexcept {
  material_.reset();
  resources_.clear();
  timelines_.reset();
  runtimes_.clear();
  runtimeSource_ = nullptr;
  copy_.reset(); maskProgram_.reset(); downsample_.reset(); warningProgram_.reset();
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
  const auto padding = parseRpeNoisePadding(&config, nullptr);
  if (!padding.valid) return false;
  result.paddingPixels = padding.pixels;
  result.paddingWidth = padding.screenWidth;
  result.paddingHeight = padding.screenHeight;
  result.paddingScreen = padding.screen;
  result.geometryOnly = padding.geometryOnly;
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
    const auto foundSource = resource.sources.find(shader);
    auto passSource = foundSource == resource.sources.end() ? readText(file) : foundSource->second;
    if (rpeNoiseSkinFingerprint(nlohmann::ordered_json::object(), {{"source", passSource}}) == "1152:62ace5f:ec67a855") {
      const std::string original = "gl_FragColor = vec4(abs(ds.r * ds.g - dn), ds.g, 0.0, 1.0);";
      const auto at = passSource.find(original);
      if (at != std::string::npos) {
        passSource.replace(at, original.size(), "if (!warningFadeEnabled) { " + original + " return; }\n"
            "vec2 fades = texture2D(warningFadeRT, uv).rg;\n"
            "float p = clamp((0.2 - fades.g) * 10.0, 0.0, 1.0);\n"
            "float coverage = ds.r + p * p * (3.0 - 2.0 * p);\n"
            "float weight = clamp(fades.g * coverage * 10.0, 0.0, 1.0);\n"
            "coverage = clamp(coverage, 0.0, 1.0);\n"
            "gl_FragColor = vec4(abs(fades.r - coverage * weight), weight, 0.0, 1.0);");
        passSource.insert(passSource.find("void main()"), "uniform sampler2D warningFadeRT;\nuniform bool warningFadeEnabled;\n");
      }
    }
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
    if (program->uniform("nfSampler_warningFadeRT") >= 0) resource.warningFade = true;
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
    int samplers = (program->uniform("nfSampler_screenTexture") >= 0) + (program->uniform("nfSampler_blockMask") >= 0)
        + (program->uniform("nfSampler_warningFadeRT") >= 0);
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
  const auto useDefault = [&] {
    resource->skin.clear();
    resource->warningFade = true;
    resource->normal.paddingScreen = false;
    resource->normal.blockMaskScaleX = resource->normal.blockMaskScaleY =
        1.0F / BlockCompositePass::MASK_DIVISOR;
    // The diagonal displacement can reach 0.1 / sqrt(2) on either axis.
    resource->normal.paddingWidth = resource->normal.paddingHeight = 0.071F;
    return std::move(resource);
  };
  if (layer.skin.empty()) return useDefault();
  const auto root = packDirectory_ / platform::pathFromUtf8(layer.skin);
  resource->sources["main.glsl"] = readText(root / "main.glsl");
  auto ordered = nlohmann::ordered_json::parse(readText(root / "config.json"), nullptr, false);
  const auto collect = [&](const nlohmann::ordered_json& channel) {
    const auto passes = channel.find("passes");
    if (passes == channel.end() || !passes->is_array()) return;
    for (const auto& pass : *passes) {
      if (!pass.is_object()) continue;
      const auto name = pass.value("shader", "");
      if (!name.empty() && !resource->sources.contains(name)) resource->sources[name] = readText(root / platform::pathFromUtf8(name));
    }
  };
  if (ordered.is_object()) {
    collect(ordered);
    for (const auto* name : {"normal", "lowPerformance"}) {
      if (ordered.contains(name) && ordered[name].is_object()) collect(ordered[name]);
    }
    // An unmodified bundled preset has the same semantics as an empty skin.
    // A custom shader is selected by its contents, never by its directory name.
    auto signature = ordered;
    signature.erase("padding");
    const auto preset = rpeNoiseSkinFingerprint(signature, resource->sources);
    if (preset == "23888:80e02b04:ffa256a8" || preset == "29552:8068e241:baf581ad" ||
        preset == "31318:ec728ea4:72882b72") {
      return useDefault();
    }
    (void)adaptRpeNoiseSkin(ordered, resource->sources);
  }
  const auto& main = resource->sources.at("main.glsl");
  if (ordered.is_object()) {
    nlohmann::json config = ordered;
    const auto channel = [&](nlohmann::json value, Channel& result) {
      if (value.is_object() && !value.contains("padding") && config.contains("padding")) value["padding"] = config["padding"];
      return loadChannel(root, main, &value, *resource, result);
    };
    const auto normal = config.contains("passes") ? config : config.value("normal", nlohmann::json{});
    if (!channel(normal, resource->normal)) resource->normal = {};
    if (config.contains("lowPerformance")) {
      resource->hasLow = channel(config["lowPerformance"], resource->low);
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
    gl::Texture* displace, gl::Texture* spark, gl::Texture* noise) {
  release();
  packDirectory_ = packDirectory;
  assetRoot_ = assetRoot;
  timelines_ = std::make_unique<TouchTimelines>();
  if (!copy_.build(fullscreenVertexSource(), kCopy) ||
      !maskProgram_.build(kMaskVertex, kMaskFragment) ||
      !warningProgram_.build(kWarningVertex, kWarningFragment) ||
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
  for (const auto& layer : layers) {
    std::unique_ptr<Resource> resource;
    try { resource = loadResource(layer); }
    catch (const std::exception& error) { SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise layer %s: %s", layer.id.c_str(), error.what()); }
    if (!resource || (!resource->skin.empty() && resource->normal.passes.empty())) {
      auto fallback = layer;
      fallback.skin.clear();
      resource = loadResource(fallback);
    }
    if (resource->skin.empty() && !material_) {
      material_ = std::make_unique<DefaultMaterial>();
      if (!displace || !spark || !noise) {
        auto& maps = material_->maps;
        maps.setAssetRoot(assetRoot);
        displace = maps.loadAssetFlipped("official_textures/BlockNoise1.png");
        spark = maps.loadAssetFlipped("official_textures/PointNoise.png");
        noise = maps.loadAssetFlipped("official_textures/FD_Noise_00000.png");
      }
      if (!displace || !spark || !noise || !material_->pass.prepare(assetRoot, displace, spark, noise, true)) {
        release();
        return false;
      }
    }
    resources_.push_back(std::move(resource));
  }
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
  // Both versions of the warning material need geometry at the true camera
  // centres. Rounding through a full-size intermediate can shift a whole cell.
  constexpr float cameraScale = 1.0F / BlockCompositePass::MASK_DIVISOR;
  const bool direct = resource.warningFade && !resource.hasLow &&
      resource.normal.blockMaskScaleX == cameraScale && resource.normal.blockMaskScaleY == cameraScale;
  const auto full = direct ? resource.maskFrame :
      noiseTargetFrame(fieldWidth_, fieldHeight_, 1, 1, paddingX, paddingY);
  auto& stencilTarget = direct ? resource.mask : resource.fullMask;
  const bool resized = stencilTarget.width() != full.physicalWidth() || stencilTarget.height() != full.physicalHeight();
  const bool maskResized = resource.mask.width() != resource.maskFrame.physicalWidth() ||
      resource.mask.height() != resource.maskFrame.physicalHeight();
  if (!resource.mask.resize(resource.maskFrame.physicalWidth(), resource.maskFrame.physicalHeight(), 1) ||
      (!direct && !stencilTarget.resize(full.physicalWidth(), full.physicalHeight(), 1))) return false;
  if (resized || !resource.stencil) {
    if (!resource.stencil) glGenRenderbuffers(1, &resource.stencil);
    GLint previous = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &previous);
    glBindRenderbuffer(GL_RENDERBUFFER, resource.stencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, full.physicalWidth(), full.physicalHeight());
    stencilTarget.bind();
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, resource.stencil);
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previous));
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
  }
  if (!direct && resized) stencilTarget.color().setFilter(false);
  if (maskResized) resource.mask.color().setFilter(false);
  struct Geometry {
    std::array<std::array<float, 4>, 4> points;
    game::RpeNoiseState state;
    bool invert;
    float fade;
  };
  std::vector<Geometry> geometry;
  resource.guardSides = 0;
  resource.hitAreas.clear();
  const double scale = std::max(fieldWidth_ / 1350.0, fieldHeight_ / 900.0);
  const double clipScaleX = 2.0 * full.width / (static_cast<double>(fieldWidth_) * full.physicalWidth());
  const double clipScaleY = 2.0 * full.height / (static_cast<double>(fieldHeight_) * full.physicalHeight());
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
    Geometry shape{{}, sample.state, area.invert, static_cast<float>(sample.showProgress)};
    if (sample.state == game::RpeNoiseState::Active) resource.hitAreas.emplace_back(index, display);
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
      shape.points[i] = {static_cast<float>(x * clipScaleX), static_cast<float>(y * clipScaleY),
          static_cast<float>(z), static_cast<float>(w)};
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
  clearTarget(stencilTarget);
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
  if (!direct) {
    resource.mask.bind();
    downsample_.use();
    downsample_.set2f("nfOrigin", static_cast<float>(resource.maskFrame.paddingX), static_cast<float>(resource.maskFrame.paddingY));
    downsample_.set2f("nfLogicalSize", static_cast<float>(resource.maskFrame.width), static_cast<float>(resource.maskFrame.height));
    downsample_.set2f("screenSize", static_cast<float>(fieldWidth_), static_cast<float>(fieldHeight_));
    int unit = 0;
    sampler(downsample_, "screenTexture", stencilTarget.color(), full, unit);
    FullscreenQuad::instance().draw();
  }
  resource.warningFadeActive = std::any_of(geometry.begin(), geometry.end(), [](const auto& shape) {
    return shape.state != game::RpeNoiseState::Active && shape.fade < 1.0F;
  });
  if (resource.warningFade && resource.warningFadeActive) {
    auto& fadeTarget = direct ? resource.warningMask : resource.warning;
    if (!fadeTarget.resize(full.physicalWidth(), full.physicalHeight())) return false;
    fadeTarget.color().setFilter(false);
    clearTarget(fadeTarget);
    std::vector<float> vertices;
    for (const auto& shape : geometry) {
      if (shape.state == game::RpeNoiseState::Active) continue;
      for (const int corner : {0, 1, 2, 0, 2, 3}) {
        vertices.insert(vertices.end(), shape.points[corner].begin(), shape.points[corner].end());
        const float normal = shape.invert ? 0.0F : shape.fade;
        const float subtract = shape.invert ? shape.fade * BlockCompositePass::MASK_WRITE_ALPHA : 0.0F;
        const bool ready = shape.state == game::RpeNoiseState::Ready;
        vertices.insert(vertices.end(), {normal, subtract, ready ? normal : 0.0F, ready ? subtract : 0.0F});
      }
    }
    if (!vertices.empty()) {
      glBindVertexArray(maskVao_); glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
      glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), nullptr);
      glEnableVertexAttribArray(1);
      glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<const void*>(4 * sizeof(float)));
      glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data(), GL_STREAM_DRAW);
      warningProgram_.use();
      glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
      glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / 8));
      glDisable(GL_BLEND); glDisableVertexAttribArray(1);
      glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
      glBindVertexArray(0); glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    if (direct) return true;
    if (!resource.warningMask.resize(resource.maskFrame.physicalWidth(), resource.maskFrame.physicalHeight())) return false;
    resource.warningMask.color().setFilter(false);
    resource.warningMask.bind();
    downsample_.use();
    int unit = 0;
    sampler(downsample_, "screenTexture", resource.warning.color(), full, unit);
    FullscreenQuad::instance().draw();
  } else if (!resource.skin.empty() && resource.warningFade && !resource.warningMask.valid()) {
    if (!resource.warningMask.resize(1, 1)) return false;
  }
  return true;
}

gl::Texture* RpeNoisePass::run(Resource& resource, const Channel& channel, gl::Texture& input,
    const game::RpeNoiseLayer& layer, double seconds,
    const std::vector<RpeNoiseTouchSample>& touches, const float* sourceRect, double shaderTimeOffsetSec) {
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
    target->front.resize(target->frame.physicalWidth(), target->frame.physicalHeight(), spec.channels);
    target->back.resize(target->frame.physicalWidth(), target->frame.physicalHeight(), spec.channels);
    if (created || resized) {
      target->front.color().setFilter(spec.linear);
      target->back.color().setFilter(spec.linear);
    }
    if (created || resized || discontinuity || !spec.noClear) {
      clearTarget(target->front, spec.channels < 4);
      clearTarget(target->back, spec.channels < 4);
      if (spec.noClear) resource.history.erase(name);
    }
    if (!spec.noClear) continue;
    auto& history = resource.history[name];
    if (!history) history = std::make_unique<gl::Framebuffer>();
    history->resize(target->frame.physicalWidth(), target->frame.physicalHeight(), spec.channels);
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
  if (resource.skin.empty()) {
    // The stencil resolves layer inversion and camera projection. From here on the
    // same material handles both chart formats, in the unscaled stage domain.
    auto& pass = material_->pass;
    pass.resize(fieldWidth_, fieldHeight_);
    pass.setPackedMask(resource.mask.color(),
        resource.warningFadeActive ? &resource.warningMask.color() : nullptr);
    BlockCompositePass::TouchState state;
    state.realTimeSec = seconds + shaderTimeOffsetSec;
    auto& hover = material_->hover;
    hover.clear();
    float diameter = BlockCompositePass::HOVER_HEIGHT * fieldHeight_;
    if (const auto it = layer.parameters.find("touchRadius");
        it != layer.parameters.end() && !it->second.empty()) {
      diameter = 2.0F * it->second.front() * fieldHeight_;
    }
    for (const auto& touch : touches) {
      if (touch.held && state.count < 10) state.points[state.count++] = {touch.x, touch.y};
      if (touch.scale <= 0.0F) continue;
      BlockMaskQuad quad;
      quad.centerX = touch.x * fieldWidth_;
      quad.centerY = (1.0F - touch.y) * fieldHeight_;
      quad.width = quad.height = diameter * touch.scale;
      quad.alpha = 1.0F;
      hover.push_back(quad);
    }
    pass.rasteriseMasks({}, hover);
    resource.screens[1].bind();
    pass.draw(resource.screens[0].color(), static_cast<float>(state.realTimeSec), state, &layer.parameters);
    return &resource.screens[1].color();
  }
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
    program.set1f("time", static_cast<float>(seconds + shaderTimeOffsetSec));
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
    if (resource.warningFade) {
      program.set1i("warningFadeEnabled", resource.warningFadeActive ? 1 : 0);
      sampler(program, "warningFadeRT", resource.warningMask.color(), resource.maskFrame, unit);
    }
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
        touchReleaseSeconds(*resources_[i], layers[i]), false);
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
  const bool dither = glIsEnabled(GL_DITHER);
  glDisable(GL_DITHER);  // Every R8 bit identifies a distinct mask.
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
    if (!resource.skin.empty() && channel.passes.empty()) continue;
    const bool visible = std::any_of(areas.begin(), areas.end(), [&](const auto& area) {
      return area.layerId == layer.id && seconds >= area.appear && seconds < area.disappear;
    });
    auto& timeline = timelines_->entries[layer.id];
    const auto& raw = timeline.update(touches, seconds, touchReleaseSeconds(resource, layer), false);
    if (!visible && raw.empty() && resource.skin.empty() &&
        std::none_of(channel.targets.begin(), channel.targets.end(), [](const auto& target) { return target.second.noClear; })) continue;
    const int px = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldWidth_ * channel.paddingWidth)));
    const int py = std::max(0, static_cast<int>(std::ceil(channel.paddingPixels + fieldHeight_ * channel.paddingHeight)));
    resource.maskFrame = noiseTargetFrame(fieldWidth_, fieldHeight_, channel.blockMaskScaleX, channel.blockMaskScaleY, px, py);
    const bool single = !resource.skin.empty() || singleInversion;
    if (!geometryMask(resource, areas, layer.id, seconds, px, py, single, camera, cameraViewScale)) continue;
    resource.filteredTouches.clear();
    const double displayScale = std::max(stageWidth / 1350.0, stageHeight / 900.0);
    for (const auto& touch : touches) {
      if (timeline.contains(touch.id)) { resource.filteredTouches.push_back(touch); continue; }
      const double x = stageX + stageWidth * 0.5 + (touch.x - left - outputWidth * 0.5) / scale;
      const double y = stageY + stageHeight * 0.5 + (touch.y - top - outputHeight * 0.5) / scale;
      game::RpeNoisePoint point{(x - stageX - stageWidth * 0.5) / displayScale,
          (stageY + stageHeight * 0.5 - y) / displayScale};
      if (camera != nullptr && camera->active) {
        const auto projected = camera->planeAt(x - stageX, y - stageY, stageWidth, stageHeight, cameraViewScale);
        if (!projected) continue;
        point = {(*projected)[0] * cameraViewScale / displayScale, (*projected)[1] * cameraViewScale / displayScale};
      }
      bool normal = false;
      int inversions = 0;
      for (const auto& [index, sample] : resource.hitAreas) {
        if (!game::rpeNoiseContains(areas[index], sample, point)) continue;
        if (areas[index].invert) ++inversions; else normal = true;
      }
      if (normal != (single ? inversions == 1 : (inversions & 1) != 0)) resource.filteredTouches.push_back(touch);
    }
    auto samples = timeline.update(resource.filteredTouches, seconds, touchReleaseSeconds(resource, layer));
    for (auto& point : samples) {
      point.x = (point.x - left) / outputWidth;
      point.y = 1.0F - (point.y - top) / outputHeight;
    }
    auto* output = run(resource, channel, *current, layer, seconds, samples, sourceRect, shaderTimeOffsetSec);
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
  if (dither) glEnable(GL_DITHER);
  glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
  if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
  if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
  if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  return current;
}

} // namespace rechigros::render::fx
