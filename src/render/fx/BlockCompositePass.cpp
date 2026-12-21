#include "rechigros/render/fx/BlockCompositePass.hpp"

#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/render/gl/Texture.hpp"
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace rechigros::render::fx {
namespace {

const char* const kPrepassShader = "official_shaders/block_prepass.glsl";
const char* const kCompositeShader = "official_shaders/block_composite.glsl";

// Active, disabled, ready and touch parameters shared by both chart formats.
constexpr float kMatParams[8][4] = {
    {0.8F, 0.667F, 0.667F, 3.5F},
    {5.69F, 0.2F, 2.39F, 0.411F},
    {1.5F, 0.15F, 6.0F, 37.9F},
    {0.12F, 0.4F, 0.5F, 0.47F},
    {0.41F, 0.03F, 60.0F, 1.0F},
    {0.48F, 1.0F, 0.11F, 0.63F},
    {0.34F, 9.3F, 0.0F, 0.0F},
    {8.0F, 2.0F, 0.0F, 0.0F},
};

constexpr float kMatColors[7][4] = {
    {1.0F, 0.3301886F, 0.3301886F, 1.0F},
    {0.7132075F, 0.235493F, 0.235493F, 1.0F},
    {0.3113208F, 0.0778302F, 0.0778302F, 1.0F},
    {1.0F, 0.2849057F, 0.2849057F, 1.0F},
    {0.497F, 0.137669F, 0.137669F, 1.0F},
    {1.0F, 0.0F, 0.0F, 1.0F},
    {1.0F, 1.0F, 1.0F, 1.0F},
};

constexpr float kMatExtra[5][4] = {
    {2.13F, 1.02F, 2.59F, 0.1F},
    {0.8F, 0.3F, 1.5F, 0.15F},
    {3.0F, 1.2F, 0.5F, 0.2F},
    {0.3F, 2.29F, 0.55F, 0.3F},
    {2.9F, 0.08F, 1.5F, 1.46F},
};

// Raw-colour additive quads. The sprite batch cannot fill the masks: it multiplies its
// colour by alpha and every mask texel keeps its coverage in the colour channels.
const char* const kMaskVertexSource = R"(
in vec2 aPosition;
in vec4 aColor;
out vec4 vColor;
void main() {
  vColor = aColor;
  gl_Position = vec4(aPosition, 0.0, 1.0);
}
)";

const char* const kMaskFragmentSource = R"(
in vec4 vColor;
out vec4 fragmentColor;
void main() {
  fragmentColor = floor(vColor * 255.0 + 0.5) / 255.0;
}
)";

// The hover channel is a sprite with its own alpha: the shipped shader writes only the
// sprite's alpha into the second mask, multiplied by the quad's colour alpha. This uses a
// separate program for the hover channel rather than the mask program, so the coverage is a
// picture of the touched spot rather than a flat rectangle.
const char* const kHoverFragmentSource = R"(
in vec4 vColor;
in vec2 vUv;
uniform sampler2D uTex;
out vec4 fragmentColor;
void main() {
  fragmentColor = vec4(0.0, 0.0, 0.0, texture(uTex, vUv).a * vColor.a);
}
)";

const char* const kHoverVertexSource = R"(
in vec2 aPosition;
in vec4 aColor;
in vec2 aUv;
out vec4 vColor;
out vec2 vUv;
void main() {
  vColor = aColor;
  vUv = aUv;
  gl_Position = vec4(aPosition, 0.0, 1.0);
}
)";

[[nodiscard]] std::string readShader(const std::filesystem::path& assetRoot, const char* relative) {
  const auto bytes = platform::AssetManager::readBinary(assetRoot, relative);
  return std::string(bytes.begin(), bytes.end());
}

void bindTexture(int unit, const char* sampler, const gl::Texture* texture,
    const gl::ShaderProgram& program) {
  glActiveTexture(GL_TEXTURE0 + unit);
  glBindTexture(GL_TEXTURE_2D, texture != nullptr ? texture->id() : 0);
  program.set1i(sampler, unit);
}

// Appends one rotated quad as two triangles. Positions arrive in screen pixels with the
// origin at the top left and leave as clip space, one texel per vertex.
void appendQuad(std::vector<float>& out, const BlockMaskQuad& quad, int width, int height) {
  constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;
  const float radians = quad.rotationDeg * kDegToRad;
  const float cosine = std::cos(radians);
  const float sine = std::sin(radians);
  const float halfWidth = quad.width * 0.5F;
  const float halfHeight = quad.height * 0.5F;
  const float corners[4][2] = {
      {-halfWidth, -halfHeight},
      {halfWidth, -halfHeight},
      {-halfWidth, halfHeight},
      {halfWidth, halfHeight}};
  const float safeWidth = static_cast<float>(std::max(1, width));
  const float safeHeight = static_cast<float>(std::max(1, height));
  float clip[4][2];
  for (int corner = 0; corner < 4; ++corner) {
    const float localX = corners[corner][0];
    const float localY = corners[corner][1];
    const float x = quad.centerX + localX * cosine - localY * sine;
    const float y = quad.centerY + localX * sine + localY * cosine;
    clip[corner][0] = x * 2.0F / safeWidth - 1.0F;
    clip[corner][1] = 1.0F - y * 2.0F / safeHeight;
  }
  const int order[6] = {0, 1, 2, 2, 1, 3};
  for (const int index : order) {
    out.push_back(clip[index][0]);
    out.push_back(clip[index][1]);
    out.push_back(quad.red);
    out.push_back(quad.green);
    out.push_back(quad.blue);
    out.push_back(quad.alpha);
  }
}

} // namespace

float BlockCompositePass::gate(float value) noexcept {
  return value >= GATE_LOW && value < GATE_HIGH ? 1.0F : 0.0F;
}

std::array<float, 2> BlockCompositePass::disabledSubtract(float count, float fade) noexcept {
  const float progress = std::clamp((0.2F - fade) * 10.0F, 0.0F, 1.0F);
  const float coverage = gate(count) + progress * progress * (3.0F - 2.0F * progress);
  return {std::clamp(coverage, 0.0F, 1.0F),
      std::clamp(fade * coverage * 10.0F, 0.0F, 1.0F)};
}

int BlockCompositePass::reducedSize(int screenPixels, int divisor) noexcept {
  if (divisor <= 0) return std::max(1, screenPixels);
  return std::max(1, screenPixels / divisor);
}

std::array<float, 2> BlockRevealTransform::toEffectPoint(float x, float y) const noexcept {
  if (scale == 1.0F) return {x, y};
  return {centerX + (x - centerX) / scale, centerY + (y - centerY) / scale};
}

std::array<float, 2> BlockRevealTransform::toScenePoint(float x, float y) const noexcept {
  if (scale == 1.0F) return {x, y};
  return {centerX + (x - centerX) * scale, centerY + (y - centerY) * scale};
}

bool BlockCompositePass::prepare(
    const std::filesystem::path& assetRoot, gl::Texture* displace, gl::Texture* spark,
    gl::Texture* noise, bool packed) noexcept {
  // Keep the allocated targets across a rebuild: a caller that prepared once and then
  // re-prepared (a chart switch) must not lose its viewport size.
  const int previousWidth = width_;
  const int previousHeight = height_;
  release();
  packed_ = packed;
  displaceMap_ = displace;
  sparkMap_ = spark;
  noiseMap_ = noise;
  for (auto* texture : {displaceMap_, noiseMap_}) {
    if (!texture) continue;
    texture->setFilter(false);
    texture->setWrapMirrored(true, true);
  }
  if (sparkMap_) {
    sparkMap_->setFilter(false);
    sparkMap_->setWrapRepeat(true, true);
  }
  assetRoot_ = assetRoot;
  const std::string prepass = readShader(assetRoot, kPrepassShader);
  const std::string composite = readShader(assetRoot, kCompositeShader);
  if (prepass.empty() || composite.empty()) return false;
  if (!prepass_.build(prepass.c_str())) return false;
  if (!composite_.build(composite.c_str())) return false;
  ensureMaskRasteriser();
  ready_ = true;
  if (previousWidth > 0 && previousHeight > 0) resize(previousWidth, previousHeight);
  return true;
}

void BlockCompositePass::release() noexcept {
  ready_ = false;
  packed_ = false;
  packedMask_ = packedFades_ = nullptr;
  prepass_.release();
  composite_.release();
  maskProgram_.reset();
  if (maskVao_ != 0) glDeleteVertexArrays(1, &maskVao_);
  if (maskVbo_ != 0) glDeleteBuffers(1, &maskVbo_);
  maskVao_ = 0;
  maskVbo_ = 0;
  for (auto& target : maskFbo_) target.reset();
  compose_.reset();
  effect_.reset();
  hoverProgram_.reset();
  hoverTexture_.reset();
  if (hoverVao_ != 0) glDeleteVertexArrays(1, &hoverVao_);
  hoverVao_ = 0;
  hoverReady_ = false;
  width_ = 0;
  height_ = 0;
  materialsUploaded_ = false;
  stageLeft_ = stageTop_ = stageRight_ = stageBottom_ = 0.0F;
}

void BlockCompositePass::ensureMaskRasteriser() noexcept {
  if (maskVao_ != 0 && maskVbo_ != 0 && maskProgram_.valid()) return;
  if (!maskProgram_.valid() && !maskProgram_.build(kMaskVertexSource, kMaskFragmentSource)) return;
  if (maskVao_ == 0) glGenVertexArrays(1, &maskVao_);
  if (maskVbo_ == 0) glGenBuffers(1, &maskVbo_);
  if (maskVao_ == 0 || maskVbo_ == 0) return;
  glBindVertexArray(maskVao_);
  glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
  const int position = maskProgram_.attribute("aPosition");
  const int color = maskProgram_.attribute("aColor");
  constexpr int kStride = 6 * static_cast<int>(sizeof(float));
  if (position >= 0) {
    glEnableVertexAttribArray(static_cast<GLuint>(position));
    glVertexAttribPointer(static_cast<GLuint>(position), 2, GL_FLOAT, GL_FALSE, kStride, nullptr);
  }
  if (color >= 0) {
    glEnableVertexAttribArray(static_cast<GLuint>(color));
    glVertexAttribPointer(static_cast<GLuint>(color), 4, GL_FLOAT, GL_FALSE, kStride,
        reinterpret_cast<const void*>(2 * sizeof(float)));
  }
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void BlockCompositePass::resize(int width, int height) noexcept {
  if (width == width_ && height == height_ && allocated()) return;
  // Allocating a target leaves it bound and the caller is usually mid-frame, so the
  // previous binding and viewport are restored before returning.
  GLint previousFbo = 0;
  GLint previousViewport[4] = {0, 0, 1, 1};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
  glGetIntegerv(GL_VIEWPORT, previousViewport);
  width_ = std::max(1, width);
  height_ = std::max(1, height);
  // The masks and the displaced coverage keep the shipped screen/8 grid. A packed layer
  // already supplies geometry, so only its hover camera needs storage.
  const int columns = reducedSize(width_, MASK_DIVISOR);
  const int rows = reducedSize(height_, MASK_DIVISOR);
  if (!packed_) {
    maskFbo_[0].resize(columns, rows);
    maskFbo_[2].resize(columns, rows, 2);
    maskFbo_[0].color().setFilter(false);
    maskFbo_[2].color().setFilter(false);
  }
  maskFbo_[1].resize(columns, rows);
  maskFbo_[1].color().setFilter(false);
  compose_.resize(columns, rows);
  compose_.color().setFilter(false);
  effect_.resize(columns * EDGE_SCALE, rows * EDGE_SCALE, 1);
  effect_.color().setFilter(true);
  setStageRect(0.0F, 0.0F, static_cast<float>(width_), static_cast<float>(height_));
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<unsigned int>(previousFbo));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2],
      previousViewport[3]);
}

void BlockCompositePass::setPackedMask(gl::Texture& mask, gl::Texture* fades) noexcept {
  packedMask_ = &mask;
  packedFades_ = fades;
}

void BlockCompositePass::setRevealTransform(BlockRevealTransform transform) noexcept {
  transform.scale = std::clamp(std::isfinite(transform.scale) ? transform.scale : 1.0F,
      0.05F, 1.0F);
  revealTransform_ = transform;
}

void BlockCompositePass::setStageRect(float left, float top, float right, float bottom) noexcept {
  stageLeft_ = left;
  stageTop_ = top;
  stageRight_ = right;
  stageBottom_ = bottom;
}

void BlockCompositePass::clearMasks() noexcept {
  GLint previousFbo = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
  for (auto& target : maskFbo_) {
    if (!target.valid()) continue;
    target.bind();
    glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<unsigned int>(previousFbo));
}

void BlockCompositePass::rasteriseMasks(const std::vector<BlockMaskQuad>& maskAQuads,
    const std::vector<BlockMaskQuad>& maskBQuads) noexcept {
  if (!allocated()) return;
  ensureMaskRasteriser();
  if (!maskProgram_.valid() || maskVao_ == 0 || maskVbo_ == 0) return;

  // The masks are additive: overlapping writes accumulate and the shader then runs the
  // sum through the low/high gate. Blend, scissor and depth state belong to the frame
  // the composite runs in, so every one of them is put back before returning.
  GLint previousFbo = 0;
  GLint previousViewport[4] = {0, 0, 1, 1};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
  glGetIntegerv(GL_VIEWPORT, previousViewport);
  const GLboolean blendWasOn = glIsEnabled(GL_BLEND);
  const GLboolean scissorWasOn = glIsEnabled(GL_SCISSOR_TEST);
  const GLboolean depthWasOn = glIsEnabled(GL_DEPTH_TEST);
  const GLboolean ditherWasOn = glIsEnabled(GL_DITHER);
  GLint blendState[6] = {GL_ONE, GL_ZERO, GL_ONE, GL_ZERO, GL_FUNC_ADD, GL_FUNC_ADD};
  glGetIntegerv(GL_BLEND_SRC_RGB, &blendState[0]);
  glGetIntegerv(GL_BLEND_DST_RGB, &blendState[1]);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &blendState[2]);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &blendState[3]);
  glGetIntegerv(GL_BLEND_EQUATION_RGB, &blendState[4]);
  glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blendState[5]);

  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_DITHER);
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_ONE, GL_ONE);

  auto& vertices = maskVertices_;
  vertices.clear();
  vertices.reserve((maskAQuads.size() + maskBQuads.size() * 2U) * 6U * 6U);
  // These are float indices into the interleaved buffer; glDrawArrays takes vertex indices,
  // and every vertex is kFloatsPerVertex floats. Using the float index directly skipped the
  // first two thirds of the second mask's geometry, so any quad whose range started past the
  // first mask read the wrong vertices — the hover channel written into the second mask was
  // silently dropped this way.
  constexpr std::size_t kFloatsPerVertex = 6;
  const std::size_t firstAFloat = vertices.size();
  for (const auto& quad : maskAQuads) appendQuad(vertices, quad, width_, height_);
  const std::size_t firstBFloat = vertices.size();
  // Hover quads are not zone geometry: they are drawn below with the sprite's own coverage, and
  // letting them through this additive pass as well would leave a hard rectangle of alpha
  // underneath every soft blob.
  for (const auto& quad : maskBQuads) {
    if (quad.alpha > 0.0F) continue;
    appendQuad(vertices, quad, width_, height_);
  }
  const std::size_t firstReadyFloat = vertices.size();
  for (const auto& quad : maskBQuads) {
    if (!(quad.readyRed > 0.0F)) continue;
    auto ready = quad;
    ready.red = quad.readyRed;
    ready.green = quad.readyGreen;
    ready.blue = ready.alpha = 0.0F;
    appendQuad(vertices, ready, width_, height_);
  }
  const std::size_t firstA = firstAFloat / kFloatsPerVertex;
  const std::size_t firstB = firstBFloat / kFloatsPerVertex;
  const std::size_t firstReady = firstReadyFloat / kFloatsPerVertex;
  const std::size_t vertexCountA = firstB - firstA;
  const std::size_t vertexCountB = firstReady - firstB;
  const std::size_t vertexCountReady = vertices.size() / kFloatsPerVertex - firstReady;

  // Hover quads carry a non-zero alpha in the second mask. They are emitted separately with
  // UVs so the shipped sprite supplies the coverage picture; second-mask zone quads keep
  // alpha zero and never enter this path.
  hoverVertices_.clear();
  for (const auto& quad : maskBQuads) {
    if (quad.alpha <= 0.0F) continue;
    const float halfW = quad.width * 0.5F;
    const float halfH = quad.height * 0.5F;
    const float left = quad.centerX - halfW;
    const float right = quad.centerX + halfW;
    const float top = quad.centerY - halfH;
    const float bottom = quad.centerY + halfH;
    const auto pushVertex = [&](float x, float y, float u, float v) {
      hoverVertices_.push_back(x * 2.0F / std::max(1.0F, static_cast<float>(width_)) - 1.0F);
      hoverVertices_.push_back(1.0F - y * 2.0F / std::max(1.0F, static_cast<float>(height_)));
      hoverVertices_.push_back(0.0F);
      hoverVertices_.push_back(0.0F);
      hoverVertices_.push_back(0.0F);
      hoverVertices_.push_back(quad.alpha);
      hoverVertices_.push_back(u);
      hoverVertices_.push_back(v);
    };
    const float corners[4][2] = {{left, top}, {right, top}, {left, bottom}, {right, bottom}};
    const float uvs[4][2] = {{0.0F, 0.0F}, {1.0F, 0.0F}, {0.0F, 1.0F}, {1.0F, 1.0F}};
    const int order[6] = {0, 1, 2, 2, 1, 3};
    for (const int index : order) {
      pushVertex(corners[index][0], corners[index][1], uvs[index][0], uvs[index][1]);
    }
  }

  maskProgram_.use();
  glBindVertexArray(maskVao_);
  glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
  if (!vertices.empty()) {
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)),
        vertices.data(), GL_STREAM_DRAW);
  }
  // Every target is cleared even when it receives no geometry: the prepasses sample all three.
  for (auto& target : maskFbo_) {
    if (!target.valid()) continue;
    target.bind();
    glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  const auto drawMask = [this](int index, std::size_t firstVertex, std::size_t vertexCount) {
    if (vertexCount == 0 || !maskFbo_[index].valid()) return;
    maskFbo_[index].bind();
    glDrawArrays(GL_TRIANGLES, static_cast<GLint>(firstVertex),
        static_cast<GLsizei>(vertexCount));
  };
  drawMask(0, firstA, vertexCountA);
  drawMask(1, firstB, vertexCountB);
  drawMask(2, firstReady, vertexCountReady);

  // The hover channel is drawn into the second mask after the zone quads, using the shipped
  // sprite's alpha rather than a constant. Quads that carry a hover coverage are emitted by
  // BlockOverlay::appendHoverQuads; they are drawn with the sprite here so the composite's
  // hover term reads a picture of the touched spot instead of a flat rectangle.
  if (!hoverVertices_.empty() && ensureHoverProgram(assetRoot_)) {
    maskFbo_[1].bind();
    glViewport(0, 0, maskFbo_[1].width(), maskFbo_[1].height());
    hoverProgram_.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hoverTexture_.id());
    glUniform1i(hoverProgram_.uniform("uTex"), 0);
    glBindVertexArray(hoverVao_);
    glBindBuffer(GL_ARRAY_BUFFER, maskVbo_);
    glBufferData(GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(hoverVertices_.size() * sizeof(float)),
        hoverVertices_.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(hoverVertices_.size() / 8));
  }

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindVertexArray(0);
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFbo));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  glBlendEquationSeparate(static_cast<GLenum>(blendState[4]), static_cast<GLenum>(blendState[5]));
  glBlendFuncSeparate(static_cast<GLenum>(blendState[0]), static_cast<GLenum>(blendState[1]),
      static_cast<GLenum>(blendState[2]), static_cast<GLenum>(blendState[3]));
  if (ditherWasOn) glEnable(GL_DITHER);
  if (blendWasOn) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  if (depthWasOn) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  if (scissorWasOn) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
}

bool BlockCompositePass::ensureHoverProgram(const std::filesystem::path& assetRoot) noexcept {
  if (hoverReady_) return hoverProgram_.valid() && hoverTexture_.valid();
  hoverReady_ = true;
  if (!hoverProgram_.build(kHoverVertexSource, kHoverFragmentSource)) return false;
  if (hoverVao_ == 0) glGenVertexArrays(1, &hoverVao_);
  glBindVertexArray(hoverVao_);
  const int position = hoverProgram_.attribute("aPosition");
  const int color = hoverProgram_.attribute("aColor");
  const int uv = hoverProgram_.attribute("aUv");
  if (position >= 0) {
    glEnableVertexAttribArray(static_cast<GLuint>(position));
    glVertexAttribPointer(static_cast<GLuint>(position), 2, GL_FLOAT, GL_FALSE,
        static_cast<GLsizei>(8 * sizeof(float)), nullptr);
  }
  if (color >= 0) {
    glEnableVertexAttribArray(static_cast<GLuint>(color));
    glVertexAttribPointer(static_cast<GLuint>(color), 4, GL_FLOAT, GL_FALSE,
        static_cast<GLsizei>(8 * sizeof(float)),
        reinterpret_cast<const void*>(2 * sizeof(float)));
  }
  if (uv >= 0) {
    glEnableVertexAttribArray(static_cast<GLuint>(uv));
    glVertexAttribPointer(static_cast<GLuint>(uv), 2, GL_FLOAT, GL_FALSE,
        static_cast<GLsizei>(8 * sizeof(float)),
        reinterpret_cast<const void*>(6 * sizeof(float)));
  }
  glBindVertexArray(0);
  int width = 0;
  int height = 0;
  int channels = 0;
  const auto bytes = platform::AssetManager::readBinary(assetRoot,
      "official_textures/TouchHover.png");
  unsigned char* pixels = bytes.empty() ? nullptr
      : stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height,
          &channels, 4);
  if (pixels == nullptr) return false;
  std::vector<std::uint8_t> flipped(static_cast<std::size_t>(width) * height * 4U);
  const auto rowBytes = static_cast<std::size_t>(width) * 4U;
  for (int row = 0; row < height; ++row) {
    std::copy_n(pixels + static_cast<std::size_t>(height - 1 - row) * rowBytes, rowBytes,
        flipped.data() + static_cast<std::size_t>(row) * rowBytes);
  }
  hoverTexture_.uploadRgba(width, height, flipped.data());
  stbi_image_free(pixels);
  hoverTexture_.setFilter(true);
  return hoverTexture_.valid();
}

void BlockCompositePass::uploadMaterials(const Parameters* parameters) {
  const bool custom = parameters && !parameters->empty();
  if (materialsUploaded_ && !custom) return;
  auto& program = composite_.program();
  float params[8][4], extra[5][4];
  std::memcpy(params, kMatParams, sizeof(params));
  std::memcpy(extra, kMatExtra, sizeof(extra));
  float hover = 1.0F;
  program.set4f("outlineColor", 0, 0, 0, 0);
  if (custom) {
    const auto apply = [&](const char* name, float& value) {
      const auto it = parameters->find(name);
      if (it != parameters->end() && it->second.size() == 1) value = it->second.front();
    };
    apply("edgeOpacity", params[0][0]);
    apply("fillStrength", params[0][1]);
    apply("fillOpacity", params[0][2]);
    apply("activeSparkMapOpacity", params[1][0]);
    apply("backgroundPixelScale", params[2][2]);
    apply("shineSpeed", params[2][3]);
    apply("shineBrightness", params[3][0]);
    apply("disabledFillOpacity", params[3][1]);
    apply("touchPosBrightness", params[7][1]);
    apply("touchHoverStrength", hover);
    apply("activeDisplaceSpeed", extra[1][2]);
    apply("activeDisplaceStrength", extra[1][3]);
    if (const auto it = parameters->find("outlineColor"); it != parameters->end() && it->second.size() == 4) {
      const auto& c = it->second;
      program.set4f("outlineColor", c[0], c[1], c[2], 1.0F);
    }
  }
  program.set1f("hoverStrength", hover);
  glUniform4fv(program.uniform("matParams[0]"), 8, &params[0][0]);
  glUniform4fv(program.uniform("matColors[0]"), 7, &kMatColors[0][0]);
  glUniform4fv(program.uniform("matExtra[0]"), 5, &extra[0][0]);
  materialsUploaded_ = !custom;
}

void BlockCompositePass::runPrepasses(float chartTimeSec) {
  if (!prepass_.valid() || !compose_.valid() || !effect_.valid()) return;
  GLint previousFbo = 0;
  GLint previousViewport[4] = {0, 0, 1, 1};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
  glGetIntegerv(GL_VIEWPORT, previousViewport);
  const GLboolean blendWasOn = glIsEnabled(GL_BLEND);

  auto& program = prepass_.program();
  program.use();
  program.set1f("time", chartTimeSec / TIME_DIVISOR);
  program.set4f("composeParams", kMatExtra[0][0], kMatExtra[0][1], kMatExtra[0][2],
      kMatExtra[0][3]);

  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);

  compose_.bind();
  program.set1i("passMode", 0);
  program.set1i("packedMask", packed_);
  program.set1i("hasFades", packedFades_ != nullptr);
  bindTexture(0, "displaceMap", displaceMap_, program);
  bindTexture(1, "maskA", packed_ ? packedMask_ : &maskFbo_[0].color(), program);
  bindTexture(2, "maskB", &maskFbo_[1].color(), program);
  bindTexture(4, "readyMask", packed_ ? (packedFades_ ? packedFades_ : packedMask_)
                                      : &maskFbo_[2].color(), program);
  // composeRT stays an active sampler of this program, so its unit must not still hold
  // the target compose_ writes to.
  bindTexture(3, "composeRT", nullptr, program);
  FullscreenQuad::instance().draw();

  // One dilation step at twice the camera resolution.
  effect_.bind();
  bindTexture(3, "composeRT", &compose_.color(), program);
  program.set1i("passMode", 2);
  FullscreenQuad::instance().draw();

  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFbo));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  if (blendWasOn) glEnable(GL_BLEND); else glDisable(GL_BLEND);
}

void BlockCompositePass::draw(gl::Texture& scene, float chartTimeSec) {
  draw(scene, chartTimeSec, TouchState{});
}

void BlockCompositePass::draw(gl::Texture& scene, float chartTimeSec, const TouchState& touch,
    const Parameters* parameters) {
  if (!ready_ || !composite_.valid() || !scene.valid()) return;
  if (!compose_.valid() || !effect_.valid()) return;
  if (!FullscreenQuad::instance().ensure()) return;

  // Everything the frame had bound before this call is restored at the end: the composite
  // runs in the middle of a frame, and a stale binding here is what makes the following
  // passes draw into a reduced-size target instead of the screen.
  GLint previousFbo = 0;
  GLint previousViewport[4] = {0, 0, 1, 1};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
  glGetIntegerv(GL_VIEWPORT, previousViewport);
  const GLboolean blendWasOn = glIsEnabled(GL_BLEND);
  const GLboolean scissorWasOn = glIsEnabled(GL_SCISSOR_TEST);
  const GLboolean depthWasOn = glIsEnabled(GL_DEPTH_TEST);
  GLboolean colorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  // Preserve the frame's channel write mask alongside its other GL state.
  glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);

  // The pre-passes change the bound target; they restore it themselves, and the composite
  // below re-binds the caller's target explicitly.
  runPrepasses(chartTimeSec);
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFbo));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);

  auto& program = composite_.program();
  program.use();
  uploadMaterials(parameters);
  program.set1f("time", chartTimeSec / TIME_DIVISOR);
  program.set1f("timeY", chartTimeSec);
  program.set2f("screenSize", static_cast<float>(width_), static_cast<float>(height_));
  program.set4f("viewport", static_cast<float>(previousViewport[0]), static_cast<float>(previousViewport[1]),
      static_cast<float>(previousViewport[2]), static_cast<float>(previousViewport[3]));
  program.set4f("stageRect", stageLeft_, stageTop_, stageRight_, stageBottom_);
  program.set3f("revealTransform", revealTransform_.centerX / static_cast<float>(width_),
      1.0F - revealTransform_.centerY / static_cast<float>(height_), revealTransform_.scale);
  // Touch hover state: the live held points, and a shine that runs on
  // real time rather than the chart clock so a paused chart does not freeze the glow.
  const int touchCount = std::clamp(touch.count, 0, 10);
  program.set1i("touchCount", touchCount);
  if (touchCount > 0) {
    float positions[20]{};
    for (int index = 0; index < touchCount; ++index) {
      const auto point = revealTransform_.toEffectPoint(touch.points[index].x * width_,
          (1.0F - touch.points[index].y) * height_);
      positions[index * 2] = revealTransform_.scale == 1.0F ? touch.points[index].x
          : point[0] / static_cast<float>(width_);
      positions[index * 2 + 1] = revealTransform_.scale == 1.0F ? touch.points[index].y
          : 1.0F - point[1] / static_cast<float>(height_);
    }
    program.set2fv("touchPos", touchCount, positions);
  }
  // Shine wave: (low + (1 - low) * (sin(speed * realTime) * 0.5 + 0.5)) * brightness,
  // with speed 43, low 0.63 and brightness 2.0.
  const float wave = static_cast<float>(std::sin(43.0F * touch.realTimeSec)) * 0.5F + 0.5F;
  program.set1f("touchShineValue", 0.63F + (1.0F - 0.63F) * wave);

  bindTexture(0, "screenTexture", &scene, program);
  bindTexture(1, "displaceMap", displaceMap_, program);
  bindTexture(2, "sparkMap", sparkMap_, program);
  bindTexture(3, "composeRT", &compose_.color(), program);
  bindTexture(4, "effectRT", &effect_.color(), program);
  bindTexture(5, "maskB", &maskFbo_[1].color(), program);
  bindTexture(6, "noiseMap", noiseMap_, program);
  FullscreenQuad::instance().draw();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, 0);

  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFbo));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
  if (blendWasOn) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  if (depthWasOn) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  if (scissorWasOn) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
}

} // namespace rechigros::render::fx
