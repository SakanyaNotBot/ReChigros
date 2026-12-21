#pragma once

#include "rechigros/render/fx/FullscreenPass.hpp"
#include "rechigros/render/gl/Framebuffer.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace rechigros::render::fx {

// One rectangle a zone contributes to a mask target. Positions are screen pixels with
// the origin at the top left, matching how the zones are laid out. Several rectangles
// accumulate into the same texel, which is how a hole written twice cancels.
struct BlockMaskQuad {
  float centerX{};
  float centerY{};
  float width{};
  float height{};
  float rotationDeg{};
  float red{};
  float green{};
  float blue{};
  float alpha{};
  float readyRed{};
  float readyGreen{};
};

struct BlockRevealTransform {
  float centerX{};
  float centerY{};
  float scale{1.0F};

  [[nodiscard]] std::array<float, 2> toEffectPoint(float x, float y) const noexcept;
  [[nodiscard]] std::array<float, 2> toScenePoint(float x, float y) const noexcept;
};

// The screen-space composite displaces coverage, builds the edge target from the resulting
// silhouette and applies a spark-overlaid resample of the scene inside the zone. The scene
// being resampled is a colour copy of the finished frame, so it must be a texture rather
// than the target the composite writes to.
//
// The shaders ship as assets, so this class only drives them: their sources are loaded
// unchanged and the shader program rewrites the legacy spellings for the active context.
class BlockCompositePass final {
public:
  // Coverage gate applied to the subtract mask, as the shipped material thresholds it.
  static constexpr float GATE_LOW = 0.09F;
  static constexpr float GATE_HIGH = 0.12F;
  // One sprite writes 0.1 into a mask; two overlapping sprites write 0.2.
  static constexpr float MASK_WRITE_ALPHA = 0.1F;
  // The effect grid subdivides each camera texel into exactly four cells.
  static constexpr int MASK_DIVISOR = 8;
  static constexpr int COMPOSE_DIVISOR = MASK_DIVISOR;
  static constexpr int EDGE_SCALE = 2;
  // The material animates on chart time divided by this value.
  static constexpr float TIME_DIVISOR = 20.0F;
  static constexpr float HOVER_HEIGHT = 44.0F / 100.0F * 11.5F / 10.0F;

  // A subtract write is enabled only between the low and high thresholds.
  [[nodiscard]] static float gate(float value) noexcept;
  [[nodiscard]] static std::array<float, 2> disabledSubtract(float count, float fade) noexcept;
  // Size of a reduced target for a screen dimension, never below one texel.
  [[nodiscard]] static int reducedSize(int screenPixels, int divisor) noexcept;

  // Loads both shaders. The three noise textures are owned by the caller's texture cache.
  [[nodiscard]] bool prepare(
      const std::filesystem::path& assetRoot, gl::Texture* displace, gl::Texture* spark,
      gl::Texture* noise, bool packed = false) noexcept;
  // The layer owns both camera-grid textures, including their symmetric guard bands.
  void setPackedMask(gl::Texture& mask, gl::Texture* fades) noexcept;
  void release() noexcept;
  [[nodiscard]] bool ready() const noexcept { return ready_; }
  // True once resize() has allocated the intermediate targets. A prepared pass that has
  // not been given a viewport yet cannot draw, so callers gate on both.
  [[nodiscard]] bool allocated() const noexcept {
    return compose_.valid() && effect_.valid() && maskFbo_[1].valid() &&
        (packed_ ? packedMask_ != nullptr : maskFbo_[0].valid() && maskFbo_[2].valid());
  }

  // Allocates the reduced coverage and effect targets.
  void resize(int width, int height) noexcept;
  // The effects stay in full-size coordinates and are transformed only at composition.
  void setRevealTransform(BlockRevealTransform transform) noexcept;

  // Rows the composite may treat as the play field, in screen pixels. Pixels outside it
  // are left untouched, which keeps the composite from distorting a letterbox. Defaults
  // to the whole viewport.
  void setStageRect(float left, float top, float right, float bottom) noexcept;

  // Mask targets: 0 holds active coverage and disabled fades, 1 holds disabled subtract
  // counts, ready normals and hover, 2 holds ready subtract counts and fades.
  [[nodiscard]] gl::Framebuffer& mask(int index) noexcept { return maskFbo_[index]; }
  void clearMasks() noexcept;

  // Rasterises the packed masks in one call. `maskA` uses RGBA; `maskB` uses RG and
  // hover alpha, with readyRed/readyGreen routed to the third target.
  void rasteriseMasks(const std::vector<BlockMaskQuad>& maskAQuads,
      const std::vector<BlockMaskQuad>& maskBQuads) noexcept;

  // Runs the compose and edge pre-passes for this frame. Kept separate from the
  // composite draw so a diagnostic caller can inspect the intermediate targets.
  void runPrepasses(float chartTimeSec);

  // A finger held over the block area, in the shader's own space: `x` is a fraction of the
  // width and `y` a fraction of the height measured from the bottom, which is what the
  // shipped hover shader expects.
  struct TouchPoint {
    float x{};
    float y{};
  };

  // A point stays alive while the finger stays down and is cleared on release,
  // so the glow does not fade as the finger moves. Callers pass the live held points and the
  // wall clock the shine wave runs on; both default to the no-touch state.
  struct TouchState {
    TouchPoint points[10]{};
    int count{};
    double realTimeSec{};
  };

  // Composites `scene` over the currently bound target. The caller's framebuffer binding
  // and viewport are restored before returning, so this may run mid-frame.
  void draw(gl::Texture& scene, float chartTimeSec);
  using Parameters = std::unordered_map<std::string, std::vector<float>>;
  void draw(gl::Texture& scene, float chartTimeSec, const TouchState& touch,
      const Parameters* parameters = nullptr);

  // The composite program, exposed so a probe can assert its uniforms resolve.
  [[nodiscard]] gl::ShaderProgram& compositeProgram() noexcept { return composite_.program(); }

  // Intermediate targets, exposed so a standalone probe can dump each stage.
  [[nodiscard]] gl::Framebuffer& composeTarget() noexcept { return compose_; }
  [[nodiscard]] gl::Framebuffer& effectTarget() noexcept { return effect_; }

private:
  void uploadMaterials(const Parameters* parameters);
  void ensureMaskRasteriser() noexcept;
  // Loads the hover sprite and builds its program once per asset root. Returns false when
  // the sprite is missing, which leaves the zone quads as the only mask content.
  bool ensureHoverProgram(const std::filesystem::path& assetRoot) noexcept;

  FullscreenPass prepass_;
  FullscreenPass composite_;
  // Raw-colour additive quad program used only to fill the mask targets. The sprite
  // batch cannot be reused: it premultiplies its colour by alpha, while a mask carries
  // its coverage in the colour channels and uses alpha as a separate weight.
  gl::ShaderProgram maskProgram_;
  unsigned int maskVao_{};
  unsigned int maskVbo_{};
  // Reused between frames: a chapter-level chart can hand over dozens of quads per frame
  // and allocating the vertex staging buffer each time would churn the heap mid-frame.
  std::vector<float> maskVertices_;
  gl::Framebuffer maskFbo_[3];
  gl::Framebuffer compose_;
  gl::Framebuffer effect_;
  gl::Texture* displaceMap_{};
  gl::Texture* sparkMap_{};
  gl::Texture* noiseMap_{};
  bool packed_{};
  gl::Texture* packedMask_{};
  gl::Texture* packedFades_{};
  std::filesystem::path assetRoot_;
  std::vector<float> hoverVertices_;
  bool hoverReady_{};
  // A soft sprite with its own alpha, used for the hover channel instead of a constant.
  gl::Texture hoverTexture_;
  gl::ShaderProgram hoverProgram_;
  unsigned int hoverVao_{};
  int width_{};
  int height_{};
  BlockRevealTransform revealTransform_;
  bool materialsUploaded_{};
  float stageLeft_{};
  float stageTop_{};
  float stageRight_{};
  float stageBottom_{};
  bool ready_{};
};

} // namespace rechigros::render::fx
