#pragma once

#include "rechigros/render/gl/Framebuffer.hpp"
#include "rechigros/render/gl/ShaderProgram.hpp"
#include "rechigros/render/gl/Texture.hpp"
#include "rechigros/game/RpeNoiseArea.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <memory>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace rechigros::game { struct RpeCameraFrame; }

namespace rechigros::render::fx {

struct RpeNoiseTouch;
struct RpeNoiseTouchSample;
class RpeNoiseMaterial;

[[nodiscard]] bool invertedNoiseCoveredForTest(int overlapCount, bool single = false) noexcept;

// A skin's guard-band specification. `valid` is false for a malformed value, which
// rejects the skin rather than silently coercing it into a different allocation.
struct RpeNoisePadding {
  float pixels{};
  float screenWidth{};
  float screenHeight{};
  bool screen{true};
  bool geometryOnly{};
  bool valid{true};
};

// Resolves channel.padding, then config.padding, then the default of 32 pixels.
[[nodiscard]] RpeNoisePadding parseRpeNoisePadding(const nlohmann::json* channel,
    const nlohmann::json* config);

// Guard band in screen pixels: ceil(pixels + size * screenFraction) per axis.
[[nodiscard]] std::array<int, 2> rpeNoisePaddingPixels(const RpeNoisePadding& padding,
    int width, int height);

// Padded allocation frame for one render target. `sampleRect` maps a logical UV into the
// padded texture; `outputRect` maps the padded quad back onto the logical domain. Both
// are the identity when the target carries no guard band.
struct RpeNoiseTargetFrame {
  int width{}, height{};
  int padX{}, padY{};
  int logicalWidth{}, logicalHeight{};
  float sampleRect[4]{0.0F, 0.0F, 1.0F, 1.0F};
  float outputRect[4]{0.0F, 0.0F, 1.0F, 1.0F};
};

[[nodiscard]] RpeNoiseTargetFrame rpeNoiseTargetFrame(int screenWidth, int screenHeight,
    int logicalWidth, int logicalHeight, int padX, int padY);

// Rewrites a noise skin pass source for guard-band sampling: every sampler2D carries a
// sampling rectangle, texture reads map through it, and gl_FragCoord/uv are relative to
// the logical origin. A token scanner with lexical macro aliasing keeps function sampler
// parameters and nested shadows correct. The result is still legacy ES spelling, ready
// for the normal shader source preparation.
[[nodiscard]] std::string paddedRpeNoiseShader(const std::string& source);

[[nodiscard]] std::string rpeNoiseSkinFingerprint(const nlohmann::ordered_json& config,
    const std::map<std::string, std::string>& sources);
[[nodiscard]] bool adaptRpeNoiseSkin(nlohmann::ordered_json& config,
    std::map<std::string, std::string>& sources);

class RpeNoisePass final {
public:
  RpeNoisePass();
  ~RpeNoisePass();
  RpeNoisePass(const RpeNoisePass&) = delete;
  RpeNoisePass& operator=(const RpeNoisePass&) = delete;

  bool prepare(const std::filesystem::path& packDirectory,
      const std::vector<game::RpeNoiseLayer>& layers, const std::filesystem::path& assetRoot,
      gl::Texture* displace, gl::Texture* spark, gl::Texture* noise);
  void release() noexcept;
  void resize(int width, int height);
  [[nodiscard]] bool ready() const noexcept;

  // `musicOffsetSec` shifts only the custom skin's `time` uniform onto the music clock
  // (chart seconds + Chart.offset). Area sampling, history, seeking and touch feedback
  // stay on chartTimeSec.
  gl::Texture* draw(gl::Texture& scene, const std::vector<game::RpeNoiseArea>& areas,
      const std::vector<game::RpeNoiseLayer>& layers, double chartTimeSec, float stageX,
      float stageY, float stageWidth, float stageHeight, bool singleInversion,
      const std::vector<RpeNoiseTouch>& touches,
      const game::RpeCameraFrame* camera = nullptr, float cameraViewScale = 1.0F,
      int layerMask = 3, double musicOffsetSec = 0.0);

  // Advances every layer's touch timeline whether or not its zone is currently drawn. A
  // release during a gap must be observed, otherwise the old hover survives unseen and pops
  // back when the next zone opens.
  void updateTouches(const std::vector<RpeNoiseTouch>& touches, double chartTimeSec,
      const std::vector<game::RpeNoiseLayer>& layers, float stageX = 0.0F, float stageY = 0.0F,
      float stageWidth = 0.0F, float stageHeight = 0.0F);

private:
  struct Resource;

  [[nodiscard]] double touchReleaseSeconds(
      const Resource& resource, const game::RpeNoiseLayer& layer) const;
  [[nodiscard]] std::vector<RpeNoiseTouch> normalizedTouches(
      const std::vector<RpeNoiseTouch>& touches, float x = 0.0F, float y = 0.0F,
      float width = 0.0F, float height = 0.0F) const;

  struct TargetSpec {
    float scaleX{1.0F};
    float scaleY{1.0F};
    int channels{4};
    bool linear{};
    bool noClear{};
  };
  struct Target {
    TargetSpec spec;
    RpeNoiseTargetFrame frame;
    gl::Framebuffer front;
    gl::Framebuffer back;
  };
  struct ImageSpec {
    std::string name;
    std::string key;
    std::filesystem::path path;
    bool linear{true};
    bool repeat{};
    bool mirror{};
    bool srgb{};
    bool premultiply{};
  };
  struct Pass {
    gl::ShaderProgram* program{};
    std::string output;
    char component{};
    std::unordered_map<std::string, std::string> inputs;
    std::unordered_map<std::string, std::vector<float>> constants;
    std::vector<ImageSpec> images;
    std::vector<std::string> parameters;
  };
  struct Channel {
    float blockMaskScaleX{1.0F};
    float blockMaskScaleY{1.0F};
    RpeNoisePadding padding;
    // True when the spec can produce a non-zero guard band, so passes compile with the
    // guarded sampling transform and targets allocate padded frames.
    bool guarded{};
    std::unordered_map<std::string, TargetSpec> targets;
    std::vector<Pass> passes;
  };
  struct Resource {
    std::string layerId;
    std::string skin;
    Channel normal;
    Channel low;
    bool hasLow{};
    bool failed{};
    std::unordered_map<std::string, std::unique_ptr<gl::ShaderProgram>> programs;
    std::unordered_map<std::string, gl::Texture> images;
    std::unordered_map<std::string, std::vector<float>> parameterDefaults;
    std::unordered_map<std::string, std::unique_ptr<Target>> targets;
    std::unordered_map<std::string, std::unique_ptr<gl::Framebuffer>> history;
    std::unordered_map<std::string, std::vector<float>> lastParameters;
    gl::Framebuffer screens[2];
    gl::Framebuffer materialScreens[2];
    gl::Framebuffer capture;
    gl::Framebuffer composite;
    gl::Framebuffer output;
    gl::Texture mask;
    RpeNoiseTargetFrame screenFrame, maskFrame;
    int guardSides{-1};
    std::unique_ptr<RpeNoiseMaterial> material;
    double lastSeconds{-1.0e300};
    gl::Texture* lastOutput{};
  };
  struct TouchTimelines;

  std::unique_ptr<Resource> loadResource(const game::RpeNoiseLayer& layer);
  bool loadChannel(const std::filesystem::path& root, const std::string& mainSource,
      const nlohmann::json* channel, Channel& result, const std::map<std::string, std::string>& sources,
      std::unordered_map<std::string, std::unique_ptr<gl::ShaderProgram>>& programs,
      std::unordered_map<std::string, gl::Texture>& images);
  gl::Texture* run(Resource& resource, const Channel& channel, gl::Texture& input,
      const game::RpeNoiseLayer& layer, double seconds,
      const std::vector<RpeNoiseTouchSample>& touches, double musicOffsetSec,
      int logicalWidth, int logicalHeight);
  static void clearTarget(gl::Framebuffer& target, bool opaqueAlpha = false);
  void copyRect(gl::Texture& source, gl::Framebuffer& target, const float rect[4]);

  gl::ShaderProgram copyProgram_;
  std::filesystem::path packDirectory_;
  int width_{};
  int height_{};
  std::vector<std::unique_ptr<Resource>> resources_;
  std::unique_ptr<RpeNoiseMaterial> material_;
  std::unique_ptr<TouchTimelines> timelines_;
  std::unique_ptr<gl::Texture> maskPixels_;
  std::vector<std::uint8_t> maskData_;
};

} // namespace rechigros::render::fx
