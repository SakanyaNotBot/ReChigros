#include "rechigros/game/Chart.hpp"
#include "rechigros/render/batch/SpriteBatch.hpp"
#include "rechigros/render/fx/BadEffectField.hpp"
#include "rechigros/render/fx/ClickEffectField.hpp"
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

#include <algorithm>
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
  const auto numbers = nlohmann::ordered_json::parse("[0,-0.0,12.0,-1.25,0.000001,1e-7,1e20,1e21,0.071]");
  require(rpeNoiseSkinFingerprint(numbers, {}) == "63:440b1881:dcddf5eb",
      "fingerprints preserve JSON number spelling at the fixed and exponential boundaries");
  require(!rpeShaderPortable("// uniform sampler2D screenTexture;"), "comments do not declare a portable sampler");
  rechigros::game::RpeNoiseArea warning;
  warning.appear = 1; warning.disappear = 10;
  warning.intervals.push_back({3, 4, 0.5});
  const rechigros::game::RpeNoiseRuntime warningRuntime(warning);
  require(close(warningRuntime.sample(1).showProgress, 0) &&
      close(warningRuntime.sample(1.25).showProgress, 0.5) &&
      close(warningRuntime.sample(1.5).showProgress, 1),
      "an inactive area appears over half a second instead of starting opaque");
  require(close(warningRuntime.sample(4.5).showProgress, 1) &&
      close(warningRuntime.sample(1.25).showProgress, 0.5),
      "disabled areas retain completed appearance and seeking restores the authored fade");
  warning.intervals.front().start = 1;
  const rechigros::game::RpeNoiseRuntime initiallyActive(warning);
  require(close(initiallyActive.sample(1).showProgress, 1) && close(initiallyActive.sample(4.5).showProgress, 1),
      "an area already active on appearance retains its full disabled weight afterwards");
  warning.appear = 2;
  warning.intervals = {{0, 1, 0}, {1.5, 2.1, 0}};
  const rechigros::game::RpeNoiseRuntime laterActive(warning);
  require(close(laterActive.sample(2).showProgress, 1) && close(laterActive.sample(2.2).showProgress, 1),
      "appearance detects the current activation interval after earlier completed intervals");
  const std::string custom = "precision highp float;uniform sampler2D screenTexture;uniform vec2 screenSize;"
      "void main(){vec4 p=gl_FragCoord;gl_FragColor=texture2D(screenTexture,p.xy/screenSize);}";
  const auto physical = rechigros::render::gl::prepareShaderSourceForLanguage(true, false, custom, true, true);
  const auto legacy = rechigros::render::gl::prepareShaderSourceForLanguage(true, false, custom, true);
  require(physical.find("p=effectFragCoord") != std::string::npos && physical.find("p.xy/screenSize") != std::string::npos &&
      physical.find("gl_FragCoord.xy - rpeRectMin * effectSurfaceSize") != std::string::npos,
      "custom pixel coordinates retain local physical dimensions independent of logical resolution");
  require(legacy.find("p.xy/resolution") != std::string::npos,
      "the legacy shader coordinate policy remains unchanged");
  rpeNoiseCoverageTests();
}

void lightKernelTests(const std::string& source) {
  using namespace rechigros::render;
  fx::FullscreenPass originalPass;
  require(originalPass.build(fx::preparePresetSource(source).c_str()), "the original light source compiles");
  rechigros::game::PrprEffect effect;
  effect.shader = "light-kernel-test";
  effect.startTime = 0;
  effect.endTime = 10;
  effect.global = true;
  fx::PrprChain chain;
  chain.prepare(std::filesystem::u8path(RECHIGROS_TEST_ASSET_ROOT), {{effect.shader, source}},
      {effect}, rechigros::game::RpeDialect::Next);
  gl::Framebuffer ping, pong, expected;
  for (const auto size : {std::array{320, 180}, std::array{321, 181}, std::array{400, 180},
      std::array{160, 90}, std::array{320, 240}, std::array{320, 180}}) {
    const int width = size[0], height = size[1];
    std::vector<std::uint8_t> input(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
      const auto at = static_cast<std::size_t>(y * width + x) * 4;
      input[at] = static_cast<std::uint8_t>(x * 17 + y * 31);
      input[at + 1] = static_cast<std::uint8_t>(x * 53 + y * 11);
      input[at + 2] = static_cast<std::uint8_t>(x * 7 + y * 47);
      input[at + 3] = 255;
    }
    gl::Texture texture;
    require(texture.uploadRgba(width, height, input.data()) && ping.resize(width, height) &&
        pong.resize(width, height) && expected.resize(width, height), "light regression targets allocate");
    for (const float bloom : {0.1F, 0.1F, 1.55F, 0.54F, 0.0F, 0.1F}) {
      effect.variables["bloom"].values = {bloom};
      effect.variables["softness"].values = {0.18F};
      effect.variables["fade"].values = {1.0F};
      chain.setStageSize(static_cast<float>(width), static_cast<float>(height));
      auto* output = chain.apply({effect}, &texture, ping, pong, 1.0, true);
      require(output != nullptr, "the optimized light pass returns an image");
      ping.bind();
      std::vector<std::uint8_t> actual(input.size()), baseline(input.size());
      glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      expected.bind();
      glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
      auto& shader = originalPass.program();
      shader.use();
      glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, texture.id());
      shader.set1i("screenTexture", 0);
      shader.set2f("screenSize", static_cast<float>(width), static_cast<float>(height));
      shader.set1f("bloom", bloom); shader.set1f("softness", 0.18F); shader.set1f("fade", 1.0F);
      fx::FullscreenQuad::instance().draw();
      glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, baseline.data());
      int maximum = 0;
      for (std::size_t i = 0; i < actual.size(); ++i) maximum = std::max(maximum,
          std::abs(static_cast<int>(actual[i]) - static_cast<int>(baseline[i])));
      require(maximum <= 1, "cached light offsets preserve all taps across strength changes, resizing and repeated draws");
    }
  }
  require(glGetError() == GL_NO_ERROR, "light regression leaves no GL error");
}

void hitCanvasTests() {
  using namespace rechigros;
  using namespace rechigros::render;
  // One opaque texel per cell makes the canvas edges and the selected frame observable.
  std::array<std::uint8_t, 5 * 6 * 4> pixels{};
  for (int frame = 0; frame < 30; ++frame) {
    pixels[frame * 4] = static_cast<std::uint8_t>(8 * (frame + 1));
    pixels[frame * 4 + 3] = 255;
  }
  gl::Texture sheet;
  gl::Framebuffer target;
  require(sheet.uploadRgba(5, 6, pixels.data()) && target.resize(64, 64),
      "hit atlas and canvas allocate");
  target.bind();
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0, 0, 0, 0);
  const auto projection = math::Mat4::orthoTopLeft(64, 64);
  batch::SpriteBatch batch;
  game::Chart chart;
  game::JudgeLine line;
  line.eventLayers.emplace_back();
  game::Note note;
  note.master = &line;
  note.judgeResult = 1;
  chart.allNotesSorted.push_back(&note);
  std::mt19937 random(7);
  chart.clickEffectsSorted.emplace_back(&note, 0.0, random);
  fx::HitEffectField manual;
  fx::ClickEffectField autoplay;
  manual.setAtlas({5, 6});
  manual.setStyle({1.25F, 0.6F, 0.5F, false, false, false});
  fx::HitEffectSkin skin;
  skin.perfectAlpha = skin.goodAlpha = 1.0F;
  manual.setSkin(skin);
  manual.update(chart, {}, 0, 0, 64, 64, 20);
  autoplay.advance(chart, 0, 0, 0.5);

  // The BAD and the first hit sprite reuse slot zero in consecutive batches.
  fx::BadEffectField bad;
  bad.spawn(0, 32, 32, 24, 16, 0, 0, 0, 1, 1, &sheet, 0.5F);
  glClear(GL_COLOR_BUFFER_BIT);
  batch.begin();
  bad.draw(batch, projection, 0, sheet);
  // At screen y = 38.5 the left edge is x = 20 + 0.5 * 6.5 = 23.25.
  std::array<std::uint8_t, 2 * 4> edge{};
  glReadPixels(22, 25, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, edge.data());
  require(edge[3] == 0 && edge[7] == 255, "BAD keeps its explicit shear");

  // 20 * (2.56 * 1.35 / 2.1758) * 1.25 * 0.6 covers 24 centred pixel columns and rows.
  for (int frame = 0; frame < 30; ++frame) {
    const double age = (frame + 0.5) / 60.0;
    for (bool automatic : {false, true}) {
      glClear(GL_COLOR_BUFFER_BIT);
      if (automatic) {
        autoplay.draw(chart, batch, projection, sheet, sheet, age, age, 0, 0, 64, 64, 20,
            manual.atlas(), manual.style(), skin, false);
      } else {
        manual.draw(batch, projection, sheet, sheet, age);
      }
      std::array<std::uint8_t, 64 * 64 * 4> actual{};
      glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
        const bool inside = x >= 20 && x < 44 && y >= 20 && y < 44;
        const int at = (y * 64 + x) * 4;
        require(actual[at + 3] == (inside ? 255 : 0) &&
            std::abs(actual[at] - (inside ? pixels[frame * 4] : 0)) <= 1,
            "manual Good and autoplay Perfect select each cell on the same fixed canvas");
      }
    }
  }
  require(glGetError() == GL_NO_ERROR, "hit canvas draws leave no GL error");
}

int glTests(const std::string& lightSource = {}) {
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
    gl::Framebuffer target;
    for (int channels : {1, 2, 4}) {
      require(target.resize(17, 13, channels), "odd-size channel-specific render targets allocate");
      glBindTexture(GL_TEXTURE_2D, target.color().id());
      GLint format = 0;
      glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
      require(format == (channels == 1 ? GL_R8 : channels == 2 ? GL_RG8 : GL_RGBA8),
          "r8 and rg8 render targets use actual reduced-channel GPU storage");
    }
    require(!target.resize(17, 13, 3), "unsupported render-target formats are rejected");
  }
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
    {
      const std::string source = "precision highp float;uniform sampler2D screenTexture;uniform vec2 screenSize;"
          "void main(){gl_FragColor=vec4(screenSize/1000.0,gl_FragCoord.x/screenSize.x,1.0);}";
      rechigros::game::PrprEffect effect;
      effect.shader = "custom-pixels";
      effect.startTime = 0; effect.endTime = 10;
      fx::PrprChain chain;
      chain.prepare(std::filesystem::u8path(RECHIGROS_TEST_ASSET_ROOT), {{effect.shader, source}},
          {effect}, rechigros::game::RpeDialect::Next);
      chain.setStageSize(256, 144);
      gl::Framebuffer scene, ping, pong;
      require(scene.resize(320, 180) && ping.resize(320, 180) && pong.resize(320, 180),
          "physical-uniform test targets allocate");
      auto* result = chain.applyStageViewport({effect}, &scene.color(), ping, pong,
          fx::StageRect{32, 18, 256, 144}, 1);
      require(result != nullptr, "custom physical-pixel stage renders");
      ping.bind();
      std::array<std::uint8_t, 4> sample{};
      glReadPixels(160, 90, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, sample.data());
      require(std::abs(sample[0] - 65) <= 1 && std::abs(sample[1] - 37) <= 1 && std::abs(sample[2] - 128) <= 1,
          "the actual shader receives rect-sized physical screenSize and origin-relative fragment coordinates");
    }
    rpeNoiseIntegrationTests();
    hitCanvasTests();
    if (!lightSource.empty()) lightKernelTests(lightSource);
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
    std::string lightSource;
    if (argc > 2) {
      std::ifstream input(std::filesystem::u8path(argv[2]), std::ios::binary);
      require(static_cast<bool>(input), "the light regression source exists");
      lightSource.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    const int result = glTests(lightSource);
    if (result != 0) return result;
  }
  std::cout << "All RPE effect tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
