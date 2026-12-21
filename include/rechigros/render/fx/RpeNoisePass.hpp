#pragma once

#include "rechigros/render/gl/Framebuffer.hpp"
#include "rechigros/render/gl/ShaderProgram.hpp"
#include "rechigros/render/gl/Texture.hpp"
#include "rechigros/game/RpeNoiseArea.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rechigros::game { struct RpeCameraFrame; }

namespace rechigros::render::fx {

struct RpeNoiseTouch;
struct RpeNoiseTouchSample;

struct NoiseTextureBinding {
  std::string name;
  std::string path;
  bool linear{true};
  bool repeat{};
  bool mirror{};
  bool srgb{};
  bool premultiply{};
};

struct NoiseTargetFrame {
  int width{1}, height{1};
  int paddingX{}, paddingY{};
  [[nodiscard]] int physicalWidth() const noexcept { return width + paddingX * 2; }
  [[nodiscard]] int physicalHeight() const noexcept { return height + paddingY * 2; }
};

[[nodiscard]] std::vector<NoiseTextureBinding> noiseTextureBindings(const std::string& source);
[[nodiscard]] NoiseTargetFrame noiseTargetFrame(int width, int height, float scaleX,
    float scaleY, int paddingX, int paddingY) noexcept;
[[nodiscard]] bool invertedNoiseCoveredForTest(int overlapCount, bool single = false) noexcept;

struct RpeNoisePadding {
  float pixels{};
  float screenWidth{};
  float screenHeight{};
  bool screen{true};
  bool geometryOnly{};
  bool valid{true};
};

[[nodiscard]] RpeNoisePadding parseRpeNoisePadding(const nlohmann::json* channel,
    const nlohmann::json* config);
[[nodiscard]] std::array<int, 2> rpeNoisePaddingPixels(const RpeNoisePadding& padding,
    int width, int height);

struct RpeNoiseTargetFrame {
  int width{}, height{};
  int padX{}, padY{};
  int logicalWidth{}, logicalHeight{};
  float sampleRect[4]{0.0F, 0.0F, 1.0F, 1.0F};
  float outputRect[4]{0.0F, 0.0F, 1.0F, 1.0F};
};

[[nodiscard]] RpeNoiseTargetFrame rpeNoiseTargetFrame(int screenWidth, int screenHeight,
    int logicalWidth, int logicalHeight, int padX, int padY);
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
  [[nodiscard]] bool hasTouchFeedback() const noexcept;

  gl::Texture* draw(gl::Texture& scene, const std::vector<game::RpeNoiseArea>& areas,
      const std::vector<game::RpeNoiseLayer>& layers, double chartTimeSec, float stageX,
      float stageY, float stageWidth, float stageHeight, bool singleInversion,
      const std::vector<RpeNoiseTouch>& touches,
      const game::RpeCameraFrame* camera = nullptr, float cameraViewScale = 1.0F,
      int layerMask = 3, float revealScale = 1.0F, double shaderTimeOffsetSec = 0.0);

  void updateTouches(const std::vector<RpeNoiseTouch>& touches, double chartTimeSec,
      const std::vector<game::RpeNoiseLayer>& layers);

private:
  struct Resource;
  struct TouchTimelines;
  struct DefaultMaterial;
  std::unique_ptr<DefaultMaterial> material_;
  struct TargetSpec {
    float scaleX{1.0F}, scaleY{1.0F};
    int channels{4};
    bool linear{};
    bool noClear{};
  };
  struct Target {
    TargetSpec spec;
    NoiseTargetFrame frame;
    gl::Framebuffer front, back;
  };
  struct Pass {
    gl::ShaderProgram* program{};
    std::string output;
    char component{};
    std::unordered_map<std::string, std::string> inputs;
    std::unordered_map<std::string, std::vector<float>> constants;
    std::vector<NoiseTextureBinding> images;
  };
  struct Channel {
    float blockMaskScaleX{1.0F}, blockMaskScaleY{1.0F};
    float paddingPixels{32.0F}, paddingWidth{}, paddingHeight{};
    bool paddingScreen{true};
    bool geometryOnly{};
    std::unordered_map<std::string, TargetSpec> targets;
    std::vector<Pass> passes;
  };
  struct Resource {
    ~Resource();
    std::string layerId, skin;
    Channel normal, low;
    bool hasLow{};
    bool warningFade{};
    bool warningFadeActive{};
    std::unordered_map<std::string, std::unique_ptr<gl::ShaderProgram>> programs;
    std::unordered_map<std::string, gl::Texture> images;
    std::unordered_map<std::string, std::vector<NoiseTextureBinding>> imageBindings;
    std::unordered_map<std::string, std::vector<float>> parameterDefaults;
    std::map<std::string, std::string> sources;
    std::unordered_map<std::string, std::unique_ptr<Target>> targets;
    std::unordered_map<std::string, std::unique_ptr<gl::Framebuffer>> history;
    std::unordered_map<std::string, std::vector<float>> lastParameters;
    gl::Framebuffer screens[2];
    NoiseTargetFrame screenFrame, maskFrame;
    gl::Framebuffer mask, fullMask, warning, warningMask;
    NoiseTargetFrame warningFrame;
    unsigned stencil{};
    double lastSeconds{-1.0e300};
    int width{}, height{};
    unsigned guardSides{15};
    std::string channel;
    std::vector<std::pair<std::size_t, game::RpeNoiseSample>> hitAreas;
    std::vector<RpeNoiseTouch> filteredTouches;
  };

  std::unique_ptr<Resource> loadResource(const game::RpeNoiseLayer& layer);
  bool loadChannel(const std::filesystem::path& root, const std::string& mainSource,
      const nlohmann::json* channel, Resource& resource, Channel& result);
  gl::Texture* run(Resource& resource, const Channel& channel, gl::Texture& input,
      const game::RpeNoiseLayer& layer, double seconds,
      const std::vector<RpeNoiseTouchSample>& touches, const float* sourceRect, double shaderTimeOffsetSec);
  double touchReleaseSeconds(const Resource& resource, const game::RpeNoiseLayer& layer) const;
  static void clearTarget(gl::Framebuffer& target, bool opaqueAlpha = false);
  void copyRegion(gl::Texture& source, const float* sourceRect, const float* bounds = nullptr);
  bool geometryMask(Resource& resource, const std::vector<game::RpeNoiseArea>& areas,
      const std::string& layerId, double seconds, int paddingX, int paddingY,
      bool singleInversion, const game::RpeCameraFrame* camera, float cameraViewScale);

  std::filesystem::path packDirectory_, assetRoot_;
  int width_{}, height_{}, fieldWidth_{}, fieldHeight_{};
  std::vector<std::unique_ptr<Resource>> resources_;
  std::unique_ptr<TouchTimelines> timelines_;
  gl::ShaderProgram copy_, maskProgram_, downsample_, warningProgram_;
  unsigned maskVao_{}, maskVbo_{};
  gl::Framebuffer result_[2];
  const game::RpeNoiseArea* runtimeSource_{};
  std::vector<game::RpeNoiseRuntime> runtimes_;
};

} // namespace rechigros::render::fx
