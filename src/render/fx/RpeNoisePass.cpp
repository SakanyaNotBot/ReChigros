#include "rechigros/render/fx/RpeNoisePass.hpp"

#include "RpeNoiseMaterial.hpp"

#include "rechigros/game/RpeCamera.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/asset/TextureCache.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/gl/Gl.hpp"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace rechigros::render::fx {
namespace {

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

bool parseUniformDefault(const std::string& line, std::string& name, std::vector<float>& values) {
  const auto uniformAt = line.find("uniform");
  const auto marker = line.find("// %");
  if (uniformAt == std::string::npos || marker == std::string::npos) return false;
  std::istringstream declaration(line.substr(uniformAt + 7, marker - uniformAt - 7));
  std::string type;
  declaration >> type >> name;
  if (name.empty()) return false;
  name.resize(name.find_first_of("[;"));
  const auto end = line.find('%', marker + 4);
  if (end == std::string::npos) return false;
  std::istringstream valuesText(line.substr(marker + 4, end - marker - 4));
  std::string item;
  while (std::getline(valuesText, item, ',')) {
    char* tail = nullptr;
    const double value = std::strtod(item.c_str(), &tail);
    if (tail == item.c_str()) return false;
    values.push_back(static_cast<float>(value));
  }
  return !values.empty();
}

template<typename Channel>
std::string packedTextureReads(std::string source,
    const std::unordered_map<std::string, std::string>& inputs, const Channel& channel) {
  std::string helpers;
  for (const auto& [name, target] : inputs) {
    const auto spec = channel.targets.find(target);
    if (spec == channel.targets.end() || spec->second.channels == 4) continue;
    const std::string function = "rpenPacked_" + name;
    for (std::size_t at = 0; (at = source.find("texture2D", at)) != std::string::npos;) {
      std::size_t cursor = at + 9;
      while (cursor < source.size() && std::isspace(static_cast<unsigned char>(source[cursor]))) ++cursor;
      if (cursor >= source.size() || source[cursor++] != '(') { at += 9; continue; }
      while (cursor < source.size() && std::isspace(static_cast<unsigned char>(source[cursor]))) ++cursor;
      if (source.compare(cursor, name.size(), name) != 0) { at += 9; continue; }
      cursor += name.size();
      while (cursor < source.size() && std::isspace(static_cast<unsigned char>(source[cursor]))) ++cursor;
      if (cursor >= source.size() || source[cursor] != ',') { at += 9; continue; }
      source.replace(at, cursor - at + 1, function + "(");
      at += function.size() + 1;
    }
    helpers += "vec4 " + function + "(vec2 p) { vec4 c = texture2D(" + name +
        ", p); return " + (spec->second.channels == 1 ? "vec4(c.r, 0.0, 0.0, 1.0);" :
            "vec4(c.rg, 0.0, 1.0);") + " }\n";
  }
  if (helpers.empty()) return source;
  std::size_t insertAt = 0;
  int depth = 0;
  bool uniform = false;
  for (std::size_t at = 0; at < source.size();) {
    if (source.compare(at, 2, "//") == 0) {
      const auto end = source.find('\n', at + 2);
      at = end == std::string::npos ? source.size() : end + 1;
      continue;
    }
    if (source.compare(at, 2, "/*") == 0) {
      const auto end = source.find("*/", at + 2);
      at = end == std::string::npos ? source.size() : end + 2;
      continue;
    }
    const char character = source[at];
    if (character == '{') ++depth;
    else if (character == '}') --depth;
    else if (depth == 0 && (std::isalpha(static_cast<unsigned char>(character)) || character == '_')) {
      const auto begin = at++;
      while (at < source.size() && (std::isalnum(static_cast<unsigned char>(source[at])) || source[at] == '_')) ++at;
      if (source.compare(begin, at - begin, "uniform") == 0) uniform = true;
      continue;
    } else if (depth == 0 && character == ';' && uniform) {
      insertAt = at + 1;
      uniform = false;
    }
    ++at;
  }
  source.insert(insertAt, "\n" + helpers);
  return source;
}

} // namespace

bool invertedNoiseCoveredForTest(int overlapCount, bool single) noexcept {
  return single ? overlapCount == 1 : (overlapCount & 1) != 0;
}

RpeNoisePadding parseRpeNoisePadding(const nlohmann::json* channel, const nlohmann::json* config) {
  RpeNoisePadding result;
  const nlohmann::json* spec = nullptr;
  if (channel != nullptr) {
    if (const auto it = channel->find("padding"); it != channel->end()) spec = &*it;
  }
  if (spec == nullptr && config != nullptr) {
    if (const auto it = config->find("padding"); it != config->end()) spec = &*it;
  }
  if (spec == nullptr) {
    result.pixels = 32.0F;
    return result;
  }
  if (spec->is_number()) {
    const double value = spec->get<double>();
    if (!std::isfinite(value) || value < 0.0 || value > 2048.0) result.valid = false;
    else result.pixels = static_cast<float>(value);
    return result;
  }
  if (!spec->is_object()) {
    result.valid = false;
    return result;
  }
  for (const auto& [key, amount] : spec->items()) {
    if (key == "screen" || key == "geometryOnly") {
      if (!amount.is_boolean()) { result.valid = false; return result; }
      if (key == "screen") result.screen = amount.get<bool>();
      else result.geometryOnly = amount.get<bool>();
    } else if (key == "pixels" || key == "screenWidth" || key == "screenHeight") {
      if (!amount.is_number()) { result.valid = false; return result; }
      const double value = amount.get<double>();
      const double limit = key == "pixels" ? 2048.0 : 1.0;
      if (!std::isfinite(value) || value < 0.0 || value > limit) { result.valid = false; return result; }
      if (key == "pixels") result.pixels = static_cast<float>(value);
      else if (key == "screenWidth") result.screenWidth = static_cast<float>(value);
      else result.screenHeight = static_cast<float>(value);
    } else {
      result.valid = false;
      return result;
    }
  }
  return result;
}

std::array<int, 2> rpeNoisePaddingPixels(const RpeNoisePadding& padding, int width, int height) {
  const auto axis = [](float pixels, float fraction, int size) {
    return static_cast<int>(std::ceil(static_cast<double>(pixels) + static_cast<double>(size) * fraction));
  };
  return {axis(padding.pixels, padding.screenWidth, width),
      axis(padding.pixels, padding.screenHeight, height)};
}

RpeNoiseTargetFrame rpeNoiseTargetFrame(int screenWidth, int screenHeight, int logicalWidth,
    int logicalHeight, int padX, int padY) {
  RpeNoiseTargetFrame frame;
  frame.logicalWidth = std::max(1, logicalWidth);
  frame.logicalHeight = std::max(1, logicalHeight);
  const int x = static_cast<int>(std::ceil(static_cast<double>(padX) * frame.logicalWidth /
      std::max(1, screenWidth)));
  const int y = static_cast<int>(std::ceil(static_cast<double>(padY) * frame.logicalHeight /
      std::max(1, screenHeight)));
  frame.padX = x;
  frame.padY = y;
  frame.width = frame.logicalWidth + 2 * x;
  frame.height = frame.logicalHeight + 2 * y;
  if (x != 0 || y != 0) {
    frame.sampleRect[0] = static_cast<float>(x) / frame.width;
    frame.sampleRect[1] = static_cast<float>(y) / frame.height;
    frame.sampleRect[2] = static_cast<float>(frame.logicalWidth) / frame.width;
    frame.sampleRect[3] = static_cast<float>(frame.logicalHeight) / frame.height;
    frame.outputRect[0] = -static_cast<float>(x) / frame.logicalWidth;
    frame.outputRect[1] = -static_cast<float>(y) / frame.logicalHeight;
    frame.outputRect[2] = static_cast<float>(frame.width) / frame.logicalWidth;
    frame.outputRect[3] = static_cast<float>(frame.height) / frame.logicalHeight;
  }
  return frame;
}

struct RpeNoisePass::TouchTimelines {
  std::unordered_map<std::string, RpeNoiseTouchTimeline> entries;
};

RpeNoisePass::RpeNoisePass() = default;

RpeNoisePass::~RpeNoisePass() { release(); }

bool RpeNoisePass::ready() const noexcept {
  return material_ != nullptr && material_->valid();
}

void RpeNoisePass::release() noexcept {
  resources_.clear();
  if (timelines_) timelines_->entries.clear();
  material_.reset();
  maskPixels_.reset();
  maskData_.clear();
  copyProgram_.reset();
}

void RpeNoisePass::resize(int width, int height) {
  width_ = std::max(1, width);
  height_ = std::max(1, height);
  if (material_) material_->setViewport(width_, height_);
  for (auto& resource : resources_) {
    if (resource && resource->material) resource->material->setViewport(width_, height_);
  }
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
    const std::string& mainSource, const nlohmann::json* source, Channel& result,
    const std::map<std::string, std::string>& sources,
    std::unordered_map<std::string, std::unique_ptr<gl::ShaderProgram>>& programs,
    std::unordered_map<std::string, gl::Texture>& images) {
  if (source == nullptr) return false;
  const auto& config = *source;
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
  for (const auto& passValue : *passes) {
    if (!passValue.is_object()) continue;
    const std::string shader = passValue.value("shader", "");
    const std::string output = passValue.value("output", "");
    if (shader.empty() || output.empty()) return false;
    const auto sourceFile = root / platform::pathFromUtf8(shader);
    auto& program = programs[shader + (result.guarded ? ":guarded" : ":plain")];
    if (!program) program = std::make_unique<gl::ShaderProgram>();
    const auto preparedSource = sources.find(shader);
    const std::string passSource = preparedSource == sources.end() ? readText(sourceFile) : preparedSource->second;
    Pass pass;
    pass.program = program.get();
    pass.output = output.substr(0, output.find('.'));
    if (output.find('.') != std::string::npos && output.size() > output.find('.') + 1) {
      pass.component = output[output.find('.') + 1];
    }
    if (const auto inputs = passValue.find("inputs"); inputs != passValue.end() && inputs->is_object()) {
      for (const auto& [name, value] : inputs->items()) {
        if (value.is_string()) pass.inputs[name] = value.get<std::string>();
      }
    }
    if (const auto constants = passValue.find("constants");
        constants != passValue.end() && constants->is_object()) {
      for (const auto& [name, value] : constants->items()) {
        auto values = numberArray(value);
        if (!values.empty()) pass.constants[name] = std::move(values);
      }
    }
    std::string compiledSource;
    try {
      compiledSource = packedTextureReads(passSource, pass.inputs, result);
      if (result.guarded) compiledSource = paddedRpeNoiseShader(compiledSource);
    } catch (const std::exception& error) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise skin %s: %s", shader.c_str(), error.what());
      return false;
    }
    if (!program->build(fullscreenVertexSource(), compiledSource)) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise skin %s: %s",
          sourceFile.string().c_str(), program->log().c_str());
      return false;
    }
    std::istringstream lines(passSource);
    std::string line;
    std::string pendingTexture;
    while (std::getline(lines, line)) {
      if (const auto uniformAt = line.find("uniform"); uniformAt != std::string::npos) {
        std::istringstream declaration(line.substr(uniformAt));
        std::string qualifier, type, name;
        declaration >> qualifier >> type;
        if (type == "lowp" || type == "mediump" || type == "highp") declaration >> type;
        declaration >> name;
        if (qualifier == "uniform" && type == "sampler2D" && !name.empty()) {
          name.resize(name.find_first_of("[;"));
          pendingTexture = std::move(name);
        } else pendingTexture.clear();
      }
      const auto textureAt = line.find("@texture");
      if (textureAt == std::string::npos || pendingTexture.empty()) continue;
      const auto name = std::exchange(pendingTexture, {});
      std::istringstream options(line.substr(textureAt + 8));
      std::string path;
      options >> path;
      ImageSpec image;
      image.name = name;
      image.path = sourceFile.parent_path() / platform::pathFromUtf8(path);
      std::string option;
      while (options >> option) {
        const auto separator = option.find('=');
        if (separator == std::string::npos) continue;
        const auto key = option.substr(0, separator);
        const auto value = option.substr(separator + 1);
        if (key == "wrap") {
          image.repeat = value == "repeat";
          image.mirror = value == "mirror";
        } else if (key == "filter") {
          image.linear = value == "linear";
        } else if (key == "colorspace") {
          image.srgb = value == "srgb";
        } else if (key == "alphaMode") {
          image.premultiply = value == "premult";
        }
      }
      auto decoded = asset::decodeImage(image.path);
      if (!decoded.valid()) return false;
      for (std::size_t index = 0; index + 3 < decoded.pixels.size(); index += 4) {
        if (image.srgb) {
          for (int channel = 0; channel < 3; ++channel) {
            double value = decoded.pixels[index + channel] / 255.0;
            value = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
            decoded.pixels[index + channel] = static_cast<std::uint8_t>(std::clamp(value * 255.0, 0.0, 255.0));
          }
        }
        if (image.premultiply) {
          const auto alpha = decoded.pixels[index + 3];
          for (int channel = 0; channel < 3; ++channel) {
            decoded.pixels[index + channel] = static_cast<std::uint8_t>(
                (static_cast<unsigned int>(decoded.pixels[index + channel]) * alpha + 127U) / 255U);
          }
        }
      }
      std::vector<std::uint8_t> flipped(decoded.pixels.size());
      const auto rowBytes = static_cast<std::size_t>(decoded.width) * 4U;
      for (int row = 0; row < decoded.height; ++row) {
        std::copy_n(decoded.pixels.data() + static_cast<std::size_t>(decoded.height - 1 - row) * rowBytes,
            rowBytes, flipped.data() + static_cast<std::size_t>(row) * rowBytes);
      }
      gl::Texture texture;
      if (!texture.uploadRgba(decoded.width, decoded.height, flipped.data())) return false;
      texture.setFilter(image.linear);
      texture.setWrapRepeat(image.repeat, image.repeat);
      if (image.mirror) texture.setWrapMirrored(true, true);
      image.key = platform::pathToUtf8(image.path) + (image.linear ? "|linear" : "|nearest")
          + (image.repeat ? "|repeat" : "") + (image.mirror ? "|mirror" : "")
          + (image.srgb ? "|srgb" : "") + (image.premultiply ? "|premult" : "");
      images[image.key] = std::move(texture);
      pass.images.push_back(image);
    }
    std::istringstream uniformLines(mainSource);
    while (std::getline(uniformLines, line)) {
      std::string name;
      std::vector<float> values;
      if (parseUniformDefault(line, name, values)) pass.parameters.push_back(name);
    }
    result.passes.push_back(std::move(pass));
  }
  return !result.passes.empty();
}

std::unique_ptr<RpeNoisePass::Resource> RpeNoisePass::loadResource(
    const game::RpeNoiseLayer& layer) {
  auto resource = std::make_unique<Resource>();
  resource->layerId = layer.id;
  resource->skin = layer.skin;
  if (!layer.skin.empty()) {
    const auto root = packDirectory_ / platform::pathFromUtf8(layer.skin);
    auto mainSource = readText(root / "main.glsl");
    const auto configPath = root / "config.json";
    nlohmann::ordered_json ordered;
    if (std::filesystem::exists(configPath)) {
      ordered = nlohmann::ordered_json::parse(readText(configPath), nullptr, false);
      if (!ordered.is_object()) return resource;
    }
    std::map<std::string, std::string> sources{{"main.glsl", mainSource}};
    const auto collect = [&](const nlohmann::ordered_json& channel) {
      const auto passes = channel.find("passes");
      if (passes == channel.end() || !passes->is_array()) return;
      for (const auto& pass : *passes) {
        if (!pass.is_object()) continue;
        const auto shader = pass.find("shader");
        if (shader == pass.end() || !shader->is_string()) continue;
        const auto name = shader->get<std::string>();
        if (!sources.contains(name)) sources.emplace(name, readText(root / platform::pathFromUtf8(name)));
      }
    };
    if (ordered.is_object()) {
      collect(ordered);
      if (const auto low = ordered.find("lowPerformance"); low != ordered.end() && low->is_object()) collect(*low);
      if (const auto normal = ordered.find("normal"); normal != ordered.end() && normal->is_object()) collect(*normal);
      (void)adaptRpeNoiseSkin(ordered, sources);
      mainSource = sources.at("main.glsl");
    }
    nlohmann::json config = ordered;
    if (!mainSource.empty()) {
      std::istringstream lines(mainSource);
      std::string line;
      while (std::getline(lines, line)) {
        std::string name;
        std::vector<float> values;
        if (parseUniformDefault(line, name, values)) resource->parameterDefaults[name] = std::move(values);
      }
    }
    const nlohmann::json* configObject = config.is_object() ? &config : nullptr;
    const nlohmann::json* normalChannel = nullptr;
    const nlohmann::json* lowChannel = nullptr;
    if (configObject != nullptr) {
      if (config.contains("passes")) normalChannel = configObject;
      else if (const auto normal = config.find("normal"); normal != config.end()) normalChannel = &*normal;
      if (const auto low = config.find("lowPerformance"); low != config.end()) lowChannel = &*low;
    }
    const auto normalPadding = parseRpeNoisePadding(normalChannel, configObject);
    const auto lowPadding = parseRpeNoisePadding(lowChannel, configObject);
    // A malformed padding value rejects the skin (falling back to the official material)
    // rather than coercing it into a different allocation.
    if (!normalPadding.valid || (lowChannel != nullptr && !lowPadding.valid)) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise skin %s: invalid padding",
          layer.skin.c_str());
      return resource;
    }
    const auto applyPadding = [](Channel& channel, const RpeNoisePadding& padding) {
      channel.padding = padding;
      channel.guarded = padding.pixels > 0.0F || padding.screenWidth > 0.0F ||
          padding.screenHeight > 0.0F;
    };
    if (normalChannel != nullptr) {
      applyPadding(resource->normal, normalPadding);
      if (!loadChannel(root, mainSource, normalChannel, resource->normal, sources, resource->programs,
              resource->images)) {
        resource->normal.passes.clear();
        return resource;
      }
    }
    if (lowChannel != nullptr) {
      applyPadding(resource->low, lowPadding);
      resource->hasLow = loadChannel(root, mainSource, lowChannel, resource->low, sources,
          resource->programs, resource->images);
      if (!resource->hasLow) resource->low.passes.clear();
    }
    if (resource->normal.passes.empty()) {
      nlohmann::json fallback;
      fallback["targets"] = nlohmann::json::object();
      fallback["passes"] = nlohmann::json::array();
      fallback["passes"].push_back({{"shader", "main.glsl"}, {"output", "$screen"}});
      applyPadding(resource->normal, normalPadding);
      loadChannel(root, mainSource, &fallback, resource->normal, sources, resource->programs,
          resource->images);
    }
  } else {
    resource->normal.blockMaskScaleX = 1.0F;
    resource->normal.blockMaskScaleY = 1.0F;
  }
  return resource;
}

bool RpeNoisePass::prepare(const std::filesystem::path& packDirectory,
    const std::vector<game::RpeNoiseLayer>& layers, const std::filesystem::path& assetRoot,
    gl::Texture* displace, gl::Texture* spark, gl::Texture* noise) {
  release();
  packDirectory_ = packDirectory;
  material_ = std::make_unique<RpeNoiseMaterial>();
  timelines_ = std::make_unique<TouchTimelines>();
  material_->prepare(assetRoot, displace, spark, noise);
  material_->setViewport(width_, height_);
  for (const auto& layer : layers) {
    try {
      resources_.push_back(loadResource(layer));
    } catch (const std::exception& error) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise skin %s: %s", layer.skin.c_str(), error.what());
      auto resource = std::make_unique<Resource>();
      resource->layerId = layer.id;
      resource->skin = layer.skin;
      resource->failed = true;
      resources_.push_back(std::move(resource));
    }
    resources_.back()->material = std::make_unique<RpeNoiseMaterial>();
    resources_.back()->material->prepare(assetRoot, displace, spark, noise);
    resources_.back()->material->setViewport(width_, height_);
  }
  return ready();
}

void RpeNoisePass::copyRect(gl::Texture& source, gl::Framebuffer& target, const float rect[4]) {
  if (!copyProgram_.valid()) {
    const char* fragment = R"(
uniform sampler2D sourceTexture;
uniform vec4 sourceRect;
in vec2 uv;
out vec4 fragmentColor;
void main(){fragmentColor=texture(sourceTexture,sourceRect.xy+uv*sourceRect.zw);}
)";
    if (!copyProgram_.build(fullscreenVertexSource(), fragment)) {
      throw std::runtime_error("Cannot compile noise capture shader");
    }
  }
  target.bind();
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  copyProgram_.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, source.id());
  copyProgram_.set1i("sourceTexture", 0);
  copyProgram_.set4f("sourceRect", rect[0], rect[1], rect[2], rect[3]);
  FullscreenQuad::instance().draw();
}

gl::Texture* RpeNoisePass::run(Resource& resource, const Channel& channel, gl::Texture& input,
    const game::RpeNoiseLayer& layer, double seconds,
    const std::vector<RpeNoiseTouchSample>& touches, double musicOffsetSec,
    int logicalWidth, int logicalHeight) {
  const auto padding = rpeNoisePaddingPixels(channel.padding, logicalWidth, logicalHeight);
  const bool paddedScreen = channel.guarded && channel.padding.screen;
  resource.screenFrame = rpeNoiseTargetFrame(logicalWidth, logicalHeight, logicalWidth, logicalHeight,
      paddedScreen ? padding[0] : 0, paddedScreen ? padding[1] : 0);
  const auto& screenFrame = resource.screenFrame;
  GLint maximum = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
  const auto allocate = [maximum](gl::Framebuffer& target, const RpeNoiseTargetFrame& frame) {
    if (frame.width > maximum || frame.height > maximum || !target.resize(frame.width, frame.height)) {
      throw std::runtime_error("Noise target exceeds the device texture limit");
    }
  };
  const bool resized = resource.screens[0].width() != screenFrame.width
      || resource.screens[0].height() != screenFrame.height;
  for (auto& screen : resource.screens) {
    allocate(screen, screenFrame);
    screen.color().setFilter(true);
  }
  const bool repeated = !resized && resource.lastSeconds == seconds && resource.lastParameters == layer.parameters;
  BlitPass::instance().ensure();
  for (const auto& [name, spec] : channel.targets) {
    auto& target = resource.targets[name];
    const bool created = !target;
    if (!target) target = std::make_unique<Target>();
    target->spec = spec;
    const int targetLogicalWidth = std::max(1, static_cast<int>(logicalWidth * spec.scaleX));
    const int targetLogicalHeight = std::max(1, static_cast<int>(logicalHeight * spec.scaleY));
    target->frame = rpeNoiseTargetFrame(logicalWidth, logicalHeight, targetLogicalWidth, targetLogicalHeight,
        channel.guarded ? padding[0] : 0, channel.guarded ? padding[1] : 0);
    const bool changedSize = target->front.width() != target->frame.width
        || target->front.height() != target->frame.height;
    allocate(target->front, target->frame);
    allocate(target->back, target->frame);
    const int targetWidth = target->frame.width;
    const int targetHeight = target->frame.height;
    target->front.color().setFilter(spec.linear);
    target->back.color().setFilter(spec.linear);
    if (created || changedSize) {
      clearTarget(target->front, spec.channels < 4);
      clearTarget(target->back, spec.channels < 4);
    }
    if (!spec.noClear) {
      clearTarget(target->front, spec.channels < 4);
      continue;
    }
    auto& history = resource.history[name];
    if (!history) history = std::make_unique<gl::Framebuffer>();
    const bool readyHistory = history->width() == targetWidth && history->height() == targetHeight;
    allocate(*history, target->frame);
    auto& source = repeated && readyHistory ? *history : target->front;
    auto& destination = repeated && readyHistory ? target->front : *history;
    destination.bind();
    glViewport(0, 0, targetWidth, targetHeight);
    glDisable(GL_BLEND);
    BlitPass::instance().draw(source.color(), 1.0F, 1.0F, 1.0F, 1.0F, false);
  }
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  copyRect(input, resource.screens[0], screenFrame.outputRect);
  int screenIndex = 0;
  gl::Texture* current = &resource.screens[0].color();
  if (channel.passes.empty()) return current;
  for (const auto& pass : channel.passes) {
    gl::Framebuffer* target = nullptr;
    if (pass.output != "$screen") {
      const auto found = resource.targets.find(pass.output);
      if (found != resource.targets.end()) target = &found->second->back;
    }
    gl::Framebuffer& destination = target != nullptr
        ? *target : resource.screens[1 - screenIndex];
    destination.bind();
    glViewport(0, 0, destination.width(), destination.height());
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (target != nullptr) {
      auto found = resource.targets.find(pass.output);
      if (pass.component != '\0') {
        glDisable(GL_BLEND);
        BlitPass::instance().draw(found->second->front.color(), 1.0F, 1.0F, 1.0F, 1.0F, false);
      }
    }
    const auto targetEntry = resource.targets.find(pass.output);
    const auto& destinationFrame = target != nullptr && targetEntry != resource.targets.end()
        ? targetEntry->second->frame : screenFrame;
    if (channel.guarded && channel.padding.geometryOnly && !paddedScreen && resource.guardSides >= 0) {
      const int sides = resource.guardSides;
      glEnable(GL_SCISSOR_TEST);
      glScissor((sides & 1) ? 0 : destinationFrame.padX, (sides & 4) ? 0 : destinationFrame.padY,
          destinationFrame.logicalWidth + ((sides & 1) ? destinationFrame.padX : 0)
              + ((sides & 2) ? destinationFrame.padX : 0),
          destinationFrame.logicalHeight + ((sides & 4) ? destinationFrame.padY : 0)
              + ((sides & 8) ? destinationFrame.padY : 0));
    } else glDisable(GL_SCISSOR_TEST);
    pass.program->use();
    pass.program->set2f("rpenGuardOrigin", static_cast<float>(destinationFrame.padX), static_cast<float>(destinationFrame.padY));
    pass.program->set2f("rpenGuardLogicalSize", static_cast<float>(destinationFrame.logicalWidth),
        static_cast<float>(destinationFrame.logicalHeight));
    const auto sampler = [&](const std::string& name, gl::Texture& texture,
        const RpeNoiseTargetFrame& frame, int unit) {
      const std::string key = channel.guarded ? "rpenGuardSampler_" + name : name;
      glActiveTexture(GL_TEXTURE0 + unit);
      glBindTexture(GL_TEXTURE_2D, texture.id());
      pass.program->set1i(key.c_str(), unit);
      pass.program->set2f((name + "Size").c_str(), static_cast<float>(frame.logicalWidth),
          static_cast<float>(frame.logicalHeight));
      if (channel.guarded) pass.program->set4f(("rpenGuardRect_" + name).c_str(),
          frame.sampleRect[0], frame.sampleRect[1], frame.sampleRect[2], frame.sampleRect[3]);
    };
    sampler("screenTexture", *current, screenFrame, 0);
    sampler("blockMask", resource.mask, resource.maskFrame, 1);
    pass.program->set2f("screenSize", static_cast<float>(logicalWidth), static_cast<float>(logicalHeight));
    pass.program->set2f("screenTextureSize", static_cast<float>(logicalWidth), static_cast<float>(logicalHeight));
    pass.program->set2f("blockMaskSize", static_cast<float>(resource.maskFrame.logicalWidth),
        static_cast<float>(resource.maskFrame.logicalHeight));
    pass.program->set2f("targetSize", static_cast<float>(destinationFrame.logicalWidth),
        static_cast<float>(destinationFrame.logicalHeight));
    pass.program->set2f("targetTexelSize", 1.0F / destinationFrame.logicalWidth,
        1.0F / destinationFrame.logicalHeight);
    pass.program->set1f("time", static_cast<float>(seconds + musicOffsetSec));
    pass.program->set1i("touchCount", std::min(32, static_cast<int>(touches.size())));
    float touchPoints[128]{};
    for (std::size_t index = 0; index < touches.size() && index < 32; ++index) {
      touchPoints[index * 4] = touches[index].x;
      touchPoints[index * 4 + 1] = touches[index].y;
      touchPoints[index * 4 + 2] = touches[index].age;
      touchPoints[index * 4 + 3] = touches[index].held ? 1.0F : 0.0F;
    }
    pass.program->set4fv("touchPoints", std::min(32, static_cast<int>(touches.size())), touchPoints);
    glActiveTexture(GL_TEXTURE0);
    int unit = 2;
    for (const auto& [name, inputName] : pass.inputs) {
      gl::Texture* texture = current;
      if (inputName != "$screen") {
        const auto found = resource.targets.find(inputName);
        if (found == resource.targets.end()) continue;
        texture = &found->second->front.color();
      }
      const auto found = resource.targets.find(inputName);
      sampler(name, *texture, inputName == "$screen" || found == resource.targets.end()
          ? screenFrame : found->second->frame, unit++);
    }
    for (const auto& image : pass.images) {
      const auto found = resource.images.find(image.key);
      if (found == resource.images.end()) continue;
      const auto imageFrame = rpeNoiseTargetFrame(found->second.width(), found->second.height(),
          found->second.width(), found->second.height(), 0, 0);
      sampler(image.name, found->second, imageFrame, unit++);
    }
    for (const auto& [name, values] : resource.parameterDefaults) {
      const auto override = layer.parameters.find(name);
      const auto& selected = override == layer.parameters.end() ? values : override->second;
      if (selected.size() >= 4) pass.program->set4f(name.c_str(), selected[0], selected[1], selected[2], selected[3]);
      else if (selected.size() == 2) pass.program->set2f(name.c_str(), selected[0], selected[1]);
      else if (!selected.empty()) pass.program->set1f(name.c_str(), selected[0]);
    }
    for (const auto& [name, values] : pass.constants) {
      if (values.size() >= 4) pass.program->set4f(name.c_str(), values[0], values[1], values[2], values[3]);
      else if (values.size() == 2) pass.program->set2f(name.c_str(), values[0], values[1]);
      else if (!values.empty()) pass.program->set1f(name.c_str(), values[0]);
    }
    if (pass.component != '\0') {
      glColorMask(pass.component == 'r', pass.component == 'g', pass.component == 'b',
          pass.component == 'a');
    }
    FullscreenQuad::instance().draw();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (target != nullptr) {
      auto found = resource.targets.find(pass.output);
      std::swap(found->second->front, found->second->back);
    } else {
      screenIndex = 1 - screenIndex;
      current = &resource.screens[screenIndex].color();
    }
  }
  glDisable(GL_SCISSOR_TEST);
  if (paddedScreen) {
    if (!resource.output.resize(logicalWidth, logicalHeight)) throw std::runtime_error("Cannot allocate noise output");
    copyRect(*current, resource.output, screenFrame.sampleRect);
    return &resource.output.color();
  }
  return current;
}

double RpeNoisePass::touchReleaseSeconds(
    const Resource& resource, const game::RpeNoiseLayer& layer) const {
  double release = 0.1;
  if (const auto found = resource.parameterDefaults.find("touchReleaseDuration");
      found != resource.parameterDefaults.end() && !found->second.empty()) {
    release = std::max(0.0F, found->second.front());
  }
  if (const auto found = layer.parameters.find("touchReleaseDuration");
      found != layer.parameters.end() && !found->second.empty()) {
    release = std::max(0.0F, found->second.front());
  }
  return release;
}

std::vector<RpeNoiseTouch> RpeNoisePass::normalizedTouches(
    const std::vector<RpeNoiseTouch>& touches, float x, float y, float width, float height) const {
  if (!(width > 0.0F)) width = static_cast<float>(width_);
  if (!(height > 0.0F)) height = static_cast<float>(height_);
  std::vector<RpeNoiseTouch> normalized;
  normalized.reserve(touches.size());
  for (const auto& touch : touches) {
    normalized.push_back({touch.id, (touch.x - x) / width, 1.0F - (touch.y - y) / height});
  }
  return normalized;
}

void RpeNoisePass::updateTouches(const std::vector<RpeNoiseTouch>& touches,
    double chartTimeSec, const std::vector<game::RpeNoiseLayer>& layers,
    float stageX, float stageY, float stageWidth, float stageHeight) {
  if (!timelines_ || width_ <= 0 || height_ <= 0) return;
  const auto full = normalizedTouches(touches);
  const auto local = normalizedTouches(touches, stageX, stageY, stageWidth, stageHeight);
  for (std::size_t index = 0; index < layers.size() && index < resources_.size(); ++index) {
    if (!resources_[index]) continue;
    const auto& resource = *resources_[index];
    const auto& channel = layers[index].channel == "low" && resource.hasLow ? resource.low : resource.normal;
    const bool custom = !resource.failed && !resource.skin.empty() && !channel.passes.empty();
    timelines_->entries[layers[index].id].update(custom ? local : full, chartTimeSec,
        touchReleaseSeconds(resource, layers[index]));
  }
}

gl::Texture* RpeNoisePass::draw(gl::Texture& scene,
    const std::vector<game::RpeNoiseArea>& areas,
    const std::vector<game::RpeNoiseLayer>& layers, double chartTimeSec, float stageX,
    float stageY, float stageWidth, float stageHeight, bool singleInversion,
    const std::vector<RpeNoiseTouch>& touches,
    const game::RpeCameraFrame* camera, float cameraViewScale, int layerMask,
    double musicOffsetSec) {
  if (!ready() || width_ <= 0 || height_ <= 0) return &scene;
  GLint oldFbo = 0;
  GLint oldViewport[4]{};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
  glGetIntegerv(GL_VIEWPORT, oldViewport);
  const bool blend = glIsEnabled(GL_BLEND) != GL_FALSE;
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE;
  const bool depth = glIsEnabled(GL_DEPTH_TEST) != GL_FALSE;
  GLboolean oldColorMask[4]{};
  glGetBooleanv(GL_COLOR_WRITEMASK, oldColorMask);
  GLint oldScissor[4]{};
  glGetIntegerv(GL_SCISSOR_BOX, oldScissor);
  struct Restore {
    GLint fbo; GLint* viewport; GLboolean* colorMask; GLint* scissorBox;
    bool blend, scissor, depth;
    ~Restore() {
      glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
      glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
      glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
      glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
      if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
      if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
      if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    }
  } restore{oldFbo, oldViewport, oldColorMask, oldScissor, blend, scissor, depth};
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  gl::Texture* current = &scene;
  for (std::size_t index = 0; index < layers.size() && index < resources_.size(); ++index) {
    if (std::none_of(areas.begin(), areas.end(), [&](const auto& area) {
          return area.layerId == layers[index].id && chartTimeSec >= area.appear &&
              chartTimeSec < area.disappear;
        })) continue;
    auto& resource = *resources_[index];
    if (resource.lastSeconds > -1.0e299 &&
        (chartTimeSec < resource.lastSeconds - 1.0e-9 ||
         std::abs(chartTimeSec - resource.lastSeconds) > 1.0 ||
         resource.lastParameters != layers[index].parameters)) {
      for (auto& [name, target] : resource.targets) {
        clearTarget(target->front, target->spec.channels < 4);
        clearTarget(target->back, target->spec.channels < 4);
      }
      resource.history.clear();
      timelines_->entries[layers[index].id].reset();
    }
    const Channel& channel = layers[index].channel == "low" && resource.hasLow
        ? resource.low : resource.normal;
    const bool custom = !resource.failed && !resource.skin.empty() && !channel.passes.empty();
    const auto normalized = custom
        ? normalizedTouches(touches, stageX, stageY, stageWidth, stageHeight)
        : normalizedTouches(touches);
    auto& timelineEntry = timelines_->entries[layers[index].id];
    // The underlay pass deliberately carries no touches; updating the timeline with that
    // empty list would release held fingers, and the composite pass would then revive them
    // from a fade that had already started. Only touch-aware passes advance it, and only
    // they receive the samples.
    static const std::vector<RpeNoiseTouchSample> noTouches;
    const auto& timeline = (layerMask & 2) != 0
        ? timelineEntry.update(normalized, chartTimeSec, touchReleaseSeconds(resource, layers[index]))
        : noTouches;
    if (custom && (layerMask & 2) != 0) {
      try {
      const int localWidth = std::max(1, static_cast<int>(std::round(stageWidth)));
      const int localHeight = std::max(1, static_cast<int>(std::round(stageHeight)));
      const auto padding = rpeNoisePaddingPixels(channel.padding, localWidth, localHeight);
      const int maskWidth = std::max(1, static_cast<int>(localWidth * channel.blockMaskScaleX));
      const int maskHeight = std::max(1, static_cast<int>(localHeight * channel.blockMaskScaleY));
      resource.maskFrame = rpeNoiseTargetFrame(localWidth, localHeight, maskWidth, maskHeight,
          channel.guarded ? padding[0] : 0, channel.guarded ? padding[1] : 0);
      const auto& maskFrame = resource.maskFrame;
      auto coverage = buildRpeNoiseCoverage(maskWidth, maskHeight, areas, layers[index].id,
          chartTimeSec, 0.0F, 0.0F, stageWidth, stageHeight, true, camera,
          cameraViewScale, maskFrame.padX, maskFrame.padY, true);
      maskData_.resize(coverage.skin.size());
      const auto rowBytes = static_cast<std::size_t>(maskFrame.width) * 4;
      for (int row = 0; row < maskFrame.height; ++row) {
        std::copy_n(coverage.skin.data() + static_cast<std::size_t>(row) * rowBytes, rowBytes,
            maskData_.data() + static_cast<std::size_t>(maskFrame.height - 1 - row) * rowBytes);
      }
      if (resource.mask.width() != maskFrame.width || resource.mask.height() != maskFrame.height) {
        resource.mask.uploadRgba(maskFrame.width, maskFrame.height, maskData_.data());
      } else {
        resource.mask.updateRgba(maskFrame.width, maskFrame.height, maskData_.data());
      }
      resource.mask.setFilter(false);
      int sides = -1;
      if (channel.padding.geometryOnly && !channel.padding.screen && (camera == nullptr || !camera->active)
          && std::none_of(channel.targets.begin(), channel.targets.end(),
              [](const auto& pair) { return pair.second.noClear; })) {
        sides = 0;
        for (const auto& area : areas) {
          if (area.layerId != layers[index].id) continue;
          const auto sample = game::RpeNoiseRuntime(area).sample(chartTimeSec);
          if (sample.state == game::RpeNoiseState::HiddenBefore || sample.state == game::RpeNoiseState::HiddenAfter) continue;
          for (const auto& point : sample.points) {
            const double x = (0.5 + point.x / 1350.0) * localWidth;
            const double y = (0.5 + point.y / 900.0) * localHeight;
            if (x < padding[0]) sides |= 1;
            if (x > localWidth - padding[0]) sides |= 2;
            if (y < padding[1]) sides |= 4;
            if (y > localHeight - padding[1]) sides |= 8;
          }
        }
      }
      if (resource.guardSides != sides) {
        for (auto& [name, target] : resource.targets) clearTarget(target->back, target->spec.channels < 4);
      }
      resource.guardSides = sides;
      glDisable(GL_BLEND);
      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_DEPTH_TEST);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      const bool fullStage = stageX == 0.0F && stageY == 0.0F
          && stageWidth == width_ && stageHeight == height_;
      gl::Texture* captured = current;
      if (!fullStage) {
        if (!resource.capture.resize(localWidth, localHeight)) throw std::runtime_error("Cannot allocate noise capture");
        const float rect[4]{stageX / width_, (height_ - stageY - stageHeight) / height_,
            stageWidth / width_, stageHeight / height_};
        copyRect(*current, resource.capture, rect);
        captured = &resource.capture.color();
      }
      auto* result = run(resource, channel, *captured, layers[index], chartTimeSec, timeline,
          musicOffsetSec, localWidth, localHeight);
      if (!fullStage) {
        if (!resource.composite.resize(width_, height_)) throw std::runtime_error("Cannot allocate noise composite");
        const float identity[4]{0.0F, 0.0F, 1.0F, 1.0F};
        copyRect(*current, resource.composite, identity);
        resource.composite.bind();
        glViewport(static_cast<int>(std::round(stageX)),
            static_cast<int>(std::round(height_ - stageY - stageHeight)), localWidth, localHeight);
        BlitPass::instance().draw(*result, 1.0F, 1.0F, 1.0F, 1.0F, false);
        current = &resource.composite.color();
      } else {
        current = result;
      }
      } catch (const std::exception& error) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[render] noise skin %s: %s", resource.skin.c_str(), error.what());
        resource.failed = true;
        auto coverage = buildRpeNoiseCoverage(std::max(1, width_ / 8) * 2,
            std::max(1, height_ / 8) * 2, areas, layers[index].id, chartTimeSec, stageX, stageY,
            stageWidth, stageHeight, singleInversion, camera, cameraViewScale,
            0, 0, false, static_cast<float>(width_), static_cast<float>(height_));
        current = resource.material->draw(*current, resource.materialScreens, coverage, chartTimeSec, timeline, layerMask);
      }
    } else {
      auto coverage = buildRpeNoiseCoverage(std::max(1, width_ / 8) * 2,
          std::max(1, height_ / 8) * 2, areas, layers[index].id, chartTimeSec, stageX, stageY,
          stageWidth, stageHeight, singleInversion, camera, cameraViewScale,
          0, 0, false, static_cast<float>(width_), static_cast<float>(height_));
      current = resource.material->draw(*current, resource.materialScreens, coverage, chartTimeSec, timeline, layerMask);
    }
    if (!custom || (layerMask & 2) != 0) {
      resource.lastSeconds = chartTimeSec;
      resource.lastParameters = layers[index].parameters;
      resource.lastOutput = current;
    }
  }
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
  glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
  if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
  if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  return current;
}

} // namespace rechigros::render::fx
