#pragma once

#include "rechigros/game/PrprEffect.hpp"
#include "rechigros/game/RpeCompatibility.hpp"
#include "rechigros/render/gl/Texture.hpp"
#include "rechigros/render/fx/BloomPass.hpp"
#include "rechigros/render/fx/FullscreenPass.hpp"

#include <array>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rechigros::render::asset { class TextureCache; }
namespace rechigros::render::gl { class Framebuffer; }

namespace rechigros::render::fx {

// Uniform values a shader preset declares with a trailing `// %value%` comment.
using UniformDefaults = std::unordered_map<std::string, std::vector<float>>;

// Fullscreen storyboard shader chain. Shaders are resolved from the chart's own
// sources first and then from the packaged preset list; each active effect runs
// as one pass over a ping-pong pair of render targets.
class PrprChain final {
public:
  PrprChain() = default;
  ~PrprChain();
  PrprChain(const PrprChain&) = delete;
  PrprChain& operator=(const PrprChain&) = delete;

  void prefetchAuxTextures(const std::filesystem::path& assetRoot,
      const std::vector<game::PrprEffect>& effects);

  // Registers the presets used by a chart. Custom portable sources retain their raw
  // uniform values when selected by the chart dialect.
  void prepare(const std::filesystem::path& assetRoot,
      const std::unordered_map<std::string, std::string>& chartSources,
      const std::vector<game::PrprEffect>& effects,
      game::RpeDialect dialect = game::RpeDialect::Auto);
  void release() noexcept;

  // The chain is usable when it owns at least one single-pass program or a prepared
  // multi-stage bloom chain. A chart whose only effect is bloom has no single pass.
  [[nodiscard]] bool empty() const noexcept { return programs_.empty() && !bloom_.ready(); }

  // Runs every selected effect over `input`, ping-ponging between `ping` and `pong`.
  // globalOnly filters the chart's original list without copying effect tracks.
  // Returns the texture that holds the final result.
  [[nodiscard]] gl::Texture* apply(const std::vector<game::PrprEffect>& effects,
      gl::Texture* input, gl::Framebuffer& ping, gl::Framebuffer& pong, double chartTimeSec,
      bool globalOnly = false);

  // Runs the non-global effects restricted to a sub-rectangle of the output, copying
  // the rest of the input through unchanged.
  [[nodiscard]] gl::Texture* applyStageViewport(const std::vector<game::PrprEffect>& effects,
      gl::Texture* input, gl::Framebuffer& ping, gl::Framebuffer& pong,
      const struct StageRect& rect, double chartTimeSec);

  // Binds the auxiliary textures the official presets expect.
  void setAuxTextures(gl::Texture* glitchMap, gl::Texture* glitchDogMap,
      gl::Texture* displaceMap) noexcept;
  void setFrozenNoiseClock(bool frozen) noexcept { frozenNoiseClock_ = frozen; }
  void setStageSize(float width, float height) noexcept {
    stageLogicalWidth_ = height > 1.0e-6F ? width * 900.0F / height : 1350.0F;
  }

private:
  struct Program {
    FullscreenPass pass;
    FullscreenPass fullCanvasPass;
    UniformDefaults defaults;
    bool valid{};
    // A Next chart's user-authored portable shader receives uniform values verbatim;
    // bundled presets and the legacy colour conversion leave this false.
    bool rawUniforms{};
    bool precomputedLight{};
    unsigned offsetsProgram{};
    int offsetsWidth{}, offsetsHeight{};
    float offsetsBloom{};
  };

  struct WireNoiseData {
    int size{};
    std::vector<unsigned char> pixels;
  };

  Program* resolve(const game::PrprEffect& effect);
  static WireNoiseData decodeWireNoise(const std::filesystem::path& assetRoot);
  void prepareWireNoise();
  // Runs the multi-stage bloom chain for one `official_bloom` effect. Returns the
  // texture holding the result, or nullptr when the chain could not run.
  gl::Texture* applyBloom(const game::PrprEffect& effect, gl::Texture* input,
      gl::Framebuffer& output, double chartTimeSec);

  // Renders the procedural noise target a vignette pass samples through `noiseCol`.
  // Returns the texture to bind, or nullptr when the effect asks for no noise.
  gl::Texture* prepareVignetteNoise(const game::PrprEffect& effect, int screenWidth,
      int screenHeight, double chartTimeSec);
  static void applyUniforms(const game::PrprEffect& effect, Program& program,
      gl::ShaderProgram& shader, double chartTimeSec, int width, int height);
  void applyPass(const game::PrprEffect& effect, Program& program, gl::Texture* input,
      gl::Framebuffer& output, double chartTimeSec);
  // One pass whose shader output is restricted to a pixel rectangle of the target; the rest
  // of the target keeps a copy of the input, so the surround passes through unprocessed.
  void applyPassScissored(const game::PrprEffect& effect, Program& program, gl::Texture* input,
      gl::Framebuffer& output, double chartTimeSec, int x, int y, int width, int height);

  std::filesystem::path assetRoot_;
  BloomPass bloom_;
  // Procedural noise generator for the vignette presets.
  FullscreenPass vignetteNoise_;
  bool vignetteNoiseReady_{};
  std::unique_ptr<gl::Framebuffer> noiseTarget_;
  // Live playback advances the noise from wall time; offscreen capture uses a pinned
  // chart-time phase instead so repeated frames are reproducible.
  double noiseClockBaseSec_{};
  bool frozenNoiseClock_{};
  // Scratch target the bloom chain writes into before it becomes the chain input.
  std::unique_ptr<gl::Framebuffer> bloomTarget_;
  // Boxed because FullscreenPass owns GL handles and is intentionally not movable.
  std::unordered_map<std::string, std::unique_ptr<Program>> programs_;
  float stageLogicalWidth_{1350.0F};
  gl::Texture* glitchMap_{};
  gl::Texture* glitchDogMap_{};
  unsigned int wireNoiseArray_{};
  int wireNoiseSize_{};
  std::filesystem::path wireNoiseSource_;
  std::future<WireNoiseData> wireNoiseLoad_;
  gl::Texture* displaceMap_{};
};

// Sub-rectangle in pixels that a stage-scoped pass may write.
struct StageRect {
  float left{};
  float top{};
  float width{};
  float height{};
};

// Maps a preset key to its packaged file name, or nullptr for custom shaders.
[[nodiscard]] const char* presetFileForKey(const std::string& key) noexcept;

// Strips the version directive and hoists global initialisers into main, which is
// required by several presets that seed globals with non-constant expressions.
[[nodiscard]] std::string preparePresetSource(const std::string& source);

// Reads the `// %...%` uniform defaults out of a preset source.
[[nodiscard]] UniformDefaults parseUniformDefaults(const std::string& source);

// True when the source declares `uniform [precision] sampler2D screenTexture`, the
// portable form a user-authored shader uses to sample the frame.
[[nodiscard]] bool rpeShaderPortable(std::string_view source);

// True when a line begins with the `// @rpen-builtin` marker that opts a source into
// the bundled preset value policy even though it is portable.
[[nodiscard]] bool rpeShaderBuiltinMarker(std::string_view source);

// Pads a uniform value list to four components and, for builtin programs only, applies
// the byte-colour conversion: a four-component value named color/*Color or carrying any
// component above 1 is divided by 255. Raw (user-authored Next) values pass through.
[[nodiscard]] std::array<float, 4> normaliseRpeUniformVec4(const std::string& name,
    const std::vector<float>& values, bool builtin);

} // namespace rechigros::render::fx
