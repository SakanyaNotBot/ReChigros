#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "rechigros/render/fx/PrprChain.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/gl/Framebuffer.hpp"
#include "rechigros/render/gl/ShaderProgram.hpp"
#include "rechigros/render/gl/Texture.hpp"

#include <SDL3/SDL.h>

#ifndef RECHIGROS_GLES
#include <glad/glad.h>
#endif

#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

void rpeNoiseCoverageTests();
void rpeNoiseIntegrationTests();

namespace {
void require(bool valid, const char* message) {
  if (!valid) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
bool close(double a, double b) { return std::abs(a - b) < 1e-6; }

void cpuTests() {
  using namespace rechigros::render::fx;
  const auto defaultPadding = parseRpeNoisePadding(nullptr, nullptr);
  require(rpeNoisePaddingPixels(defaultPadding, 1280, 720) == std::array<int, 2>{32, 32},
      "noise padding defaults to 32 screen pixels");
  nlohmann::json config = {{"padding", {{"screenWidth", 0.071}, {"screenHeight", 0.071}}}};
  require(rpeNoisePaddingPixels(parseRpeNoisePadding(nullptr, &config), 1280, 720) == std::array<int, 2>{91, 52},
      "fractional noise guard bands round up in each screen axis");
  nlohmann::json channel = {{"padding", 0}};
  require(rpeNoisePaddingPixels(parseRpeNoisePadding(&channel, &config), 1280, 720) == std::array<int, 2>{0, 0},
      "a zero channel padding overrides its parent");
  channel["padding"] = -1;
  require(!parseRpeNoisePadding(&channel, &config).valid, "negative padding is rejected");
  const auto frame = rpeNoiseTargetFrame(1280, 720, 640, 360, 32, 32);
  require(frame.width == 672 && frame.height == 392 && frame.padX == 16 && frame.padY == 16,
      "scaled targets carry a proportional guard band");
  require(close(frame.sampleRect[0], 16.0 / 672) && close(frame.sampleRect[2], 640.0 / 672)
      && close(frame.outputRect[1], -16.0 / 360), "guarded sample and output rectangles retain the logical frame");
  const auto raw = normaliseRpeUniformVec4("value", {2, 3, 4, 5}, false);
  require(raw == std::array<float, 4>{2, 3, 4, 5}, "custom shader vectors retain their authored units");
  const auto color = normaliseRpeUniformVec4("color", {255, 128, 0, 255}, true);
  require(close(color[0], 1) && close(color[1], 128.0 / 255) && close(color[3], 1),
      "builtin shader color defaults retain byte conversion");
  require(rpeShaderPortable("uniform highp sampler2D screenTexture;"), "portable shaders accept a precision qualifier");
  require(rpeShaderBuiltinMarker("// @rpen-builtin\nuniform sampler2D screenTexture;"), "builtin identity is explicit in the shader source");
  nlohmann::ordered_json fingerprintConfig = nlohmann::ordered_json::parse(R"({"a":1.0,"b":0.071,"label":"雪🙂"})");
  std::map<std::string, std::string> sources{{"main.glsl", "\r\n  void main(){} \r\n"}};
  const auto key = rpeNoiseSkinFingerprint(fingerprintConfig, sources);
  require(key == "55:54e8f51b:a60fc339", "skin fingerprints use compact numeric JSON and UTF-16 code units");
  require(!adaptRpeNoiseSkin(fingerprintConfig, sources), "unrecognized skins are not adapted based on their name");
  require(!rpeShaderPortable("// uniform sampler2D screenTexture;"), "comments do not declare a portable sampler");
  rpeNoiseCoverageTests();
}

int glTests() {
  using namespace rechigros::render;
  if (!SDL_Init(SDL_INIT_VIDEO)) { std::cerr << SDL_GetError() << '\n'; return 77; }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  auto* window = SDL_CreateWindow("RPE effect checks", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (!window) { SDL_Quit(); return 77; }
  auto context = SDL_GL_CreateContext(window);
  if (!context) { SDL_DestroyWindow(window); SDL_Quit(); return 77; }
#ifndef RECHIGROS_GLES
  require(gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress)) != 0, "GL entry points load");
#endif
  {
    const std::vector<std::string> fragments{
      "precision highp float; varying vec2 uv; uniform sampler2D t; void main(){gl_FragColor=texture2D(t,uv);}",
      "precision highp float; varying vec2 uv; uniform sampler2D t; vec4 read(sampler2D t,vec2 p){return texture2D(t,p);} void main(){gl_FragColor=read(t,uv);}",
      "precision highp float; varying vec2 uv; uniform sampler2D t; vec4 read(sampler2D s,vec2 p); vec4 read(sampler2D s,vec2 p){return texture2D(s,p);} void main(){float v=0.;{vec2 t=uv;v=t.x;}gl_FragColor=read(t,uv)+vec4(v*0.);}",
      "precision highp float; varying vec2 uv; uniform sampler2D t;\n#define READ(s,p) texture2D(s,p)\nvec4 f(float t){return vec4(t);}void main(){vec4 c=READ(t,uv);{float t=1.;c+=f(t)*0.;}gl_FragColor=c;}"
    };
    std::vector<std::uint8_t> pixels(8 * 8 * 4, 0);
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) {
      const auto i = static_cast<std::size_t>(y * 8 + x) * 4;
      pixels[i] = static_cast<std::uint8_t>(x * 25);
      pixels[i + 1] = static_cast<std::uint8_t>(y * 25);
      pixels[i + 3] = 255;
    }
    gl::Texture texture;
    require(texture.uploadRgba(8, 8, pixels.data()), "sample texture uploads");
    texture.setFilter(false);
    gl::Framebuffer output;
    require(output.resize(8, 8), "guarded output allocates");
    fx::FullscreenQuad::instance().ensure();
    for (const auto& source : fragments) {
      gl::ShaderProgram program;
      const auto prepared = fx::paddedRpeNoiseShader(source);
      if (!program.build(fx::fullscreenVertexSource(), prepared)) {
        std::cerr << program.log() << '\n' << prepared << '\n';
        require(false, "guarded shader compiles with sampler arguments, macros and nested shadows");
      }
      output.bind();
      glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
      program.use();
      glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, texture.id());
      program.set1i("rpenGuardSampler_t", 0);
      program.set4f("rpenGuardRect_t", 0.25F, 0.25F, 0.5F, 0.5F);
      program.set2f("rpenGuardOrigin", 2, 2);
      program.set2f("rpenGuardLogicalSize", 4, 4);
      fx::FullscreenQuad::instance().draw();
      std::array<std::uint8_t, 4 * 4 * 4> actual{};
      glReadPixels(2, 2, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
        const auto i = static_cast<std::size_t>(y * 4 + x) * 4;
        require(actual[i] == (x + 2) * 25 && actual[i + 1] == (y + 2) * 25 && actual[i + 3] == 255,
            "guarded GLSL reads the original logical pixel exactly");
      }
    }
    gl::ShaderProgram portable;
    require(portable.build(fx::fullscreenVertexSource(),
        "varying vec2 uv; uniform highp sampler2D screenTexture; void main(){gl_FragColor=texture (screenTexture,uv);}", true),
        "a precision-qualified portable shader compiles with viewport adaptation");
    output.bind(); portable.use();
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, texture.id());
    portable.set1i("u_texture", 0);
    portable.set2f("rpeRectMin", 0, 0); portable.set2f("rpeRectMax", 1, 1);
    fx::FullscreenQuad::instance().draw();
    std::vector<std::uint8_t> portablePixels(pixels.size());
    glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, portablePixels.data());
    require(portablePixels == pixels, "a precision-qualified portable shader samples the complete logical image");
    rpeNoiseIntegrationTests();
  }
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window); SDL_Quit();
  return 0;
}
} // namespace

int main(int argc, char** argv) try {
  cpuTests();
  if (argc > 3 && std::string(argv[1]) == "--skin-fingerprint") {
    const std::filesystem::path root = std::filesystem::u8path(argv[2]);
    const bool ocean = std::string(argv[3]) == "Ocean";
    std::ifstream configFile(root / "config.json", std::ios::binary);
    auto config = nlohmann::ordered_json::parse(configFile);
    config.erase("padding");
    std::map<std::string, std::string> sources;
    const auto read = [&](const std::string& name) {
      if (sources.contains(name)) return;
      std::ifstream input(root / std::filesystem::u8path(name), std::ios::binary);
      require(static_cast<bool>(input), "fingerprint fixture source exists");
      sources[name] = std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };
    read("main.glsl");
    const auto collect = [&](const auto& channel) {
      for (const auto& pass : channel.at("passes")) read(pass.at("shader").template get<std::string>());
    };
    collect(config);
    if (config.contains("lowPerformance")) collect(config.at("lowPerformance"));
    if (ocean) {
      const auto reverse = [&](const char* file, const char* from, const char* to) {
        auto& source = sources.at(file);
        const auto at = source.find(from);
        require(at != std::string::npos, "guard-band fixture contains the expected sampling expression");
        source.replace(at, std::char_traits<char>::length(from), to);
      };
      reverse("main.glsl", "uv+waveUV", "clamp(uv+waveUV,vec2(0.0),vec2(1.0))");
      reverse("edgeBand.glsl", "uv + d", "clamp(uv + d, vec2(0.0), vec2(1.0))");
    }
    using namespace rechigros::render::fx;
    const auto key = rpeNoiseSkinFingerprint(config, sources);
    std::cout << "fingerprint=" << key << '\n';
    require(key == (ocean ? "24481:85fe9955:ea87701d" : "29552:8068e241:baf581ad"),
        "a known skin matches the independently recorded content signature");
    require(adaptRpeNoiseSkin(config, sources), "a pinned skin receives its matching guard-band settings");
    require(config["padding"]["geometryOnly"] == true && config["padding"]["screen"] == false,
        "the pinned skin retains a geometry-bounded screen capture");
  }
  if (argc > 1 && std::string(argv[1]) == "--gl") {
    const int result = glTests();
    if (result != 0) return result;
  }
  std::cout << "All RPE effect tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
