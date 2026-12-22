#include "GlBackend.hpp"
#include "rechigros/app/Ui.hpp"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>

namespace rechigros::app::ui {
namespace {
const char* kVertex = R"(
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texcoord;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 rect;
layout(location = 4) in vec2 shape;
uniform vec2 windowSize;
out vec2 uv;
out vec4 tint;
flat out vec4 box;
flat out vec2 edge;
out vec2 localPosition;
void main() {
  uv = texcoord;
  tint = color;
  box = rect;
  edge = shape;
  localPosition = position;
  gl_Position = vec4(position.x * 2.0 / windowSize.x - 1.0,
      1.0 - position.y * 2.0 / windowSize.y, 0.0, 1.0);
}
)";

// rect/shape follow ObjectivelyMVC's rounded-box vertex contract.
const char* kFragment = R"(
uniform sampler2D image;
in vec2 uv;
in vec4 tint;
flat in vec4 box;
flat in vec2 edge;
in vec2 localPosition;
out vec4 fragmentColor;
void main() {
  fragmentColor = tint * texture(image, uv);
  if (box.z > 0.0) {
    float radius = min(edge.x, min(box.z, box.w));
    vec2 distanceToEdge = abs(localPosition - box.xy) - box.zw + radius;
    float distance = length(max(distanceToEdge, 0.0))
        + min(max(distanceToEdge.x, distanceToEdge.y), 0.0) - radius;
    if (edge.y > 0.0) distance = max(distance, -distance - edge.y);
    float coverage = clamp(0.5 - distance / max(fwidth(distance), 0.0001), 0.0, 1.0);
    fragmentColor.a *= coverage;
  }
}
)";

GLuint compileShader(GLenum type, const char* body) {
  std::string source = render::gl::SHADER_HEADER;
#ifdef RECHIGROS_GLES
  source += "precision highp float;\nprecision highp int;\n";
#endif
  source += body;
  const char* text = source.c_str();
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  GLint compiled = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled == GL_TRUE) return shader;
  std::array<char, 4096> log{};
  glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr, log.data());
  SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[ui] MVC shader: %s", log.data());
  glDeleteShader(shader);
  return 0;
}

void restoreEnable(GLenum capability, GLboolean enabled) {
  if (enabled) glEnable(capability); else glDisable(capability);
}
} // namespace

GlBackend::~GlBackend() { release(); }

bool GlBackend::initialize() {
  if (ready()) return true;
  if (!(SDL_GL_GetCurrentContext() != nullptr)) return false;
  const GLuint vertex = compileShader(GL_VERTEX_SHADER, kVertex);
  const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, kFragment);
  if (vertex == 0 || fragment == 0) {
    if (vertex) glDeleteShader(vertex);
    if (fragment) glDeleteShader(fragment);
    return false;
  }
  program_ = glCreateProgram();
  glAttachShader(program_, vertex);
  glAttachShader(program_, fragment);
  glLinkProgram(program_);
  glDeleteShader(vertex);
  glDeleteShader(fragment);
  GLint linked = GL_FALSE;
  glGetProgramiv(program_, GL_LINK_STATUS, &linked);
  if (linked != GL_TRUE) {
    std::array<char, 4096> log{};
    glGetProgramInfoLog(program_, static_cast<GLsizei>(log.size()), nullptr, log.data());
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[ui] MVC program: %s", log.data());
    glDeleteProgram(program_);
    program_ = 0;
    return false;
  }
  glGenVertexArrays(1, &vertexArray_);
  glGenBuffers(1, &vertexBuffer_);
  sizeLocation_ = glGetUniformLocation(program_, "windowSize");
  liveContext_ = true;
  return vertexArray_ != 0 && vertexBuffer_ != 0;
}

void GlBackend::release() noexcept {
  if (liveContext_ && (SDL_GL_GetCurrentContext() != nullptr)) {
    if (program_) glDeleteProgram(program_);
    if (vertexArray_) glDeleteVertexArrays(1, &vertexArray_);
    if (vertexBuffer_) glDeleteBuffers(1, &vertexBuffer_);
  }
  contextLost();
}

void GlBackend::contextLost() noexcept {
  program_ = vertexArray_ = vertexBuffer_ = 0;
  sizeLocation_ = -1;
  liveContext_ = false;
}

RechigrosMvcBackend GlBackend::callbacks() noexcept {
  return {this, &GlBackend::createTexture, &GlBackend::destroyTexture, &GlBackend::submit};
}

std::uint64_t GlBackend::createTexture(void* user, int width, int height,
    const void* pixels, int pitch) {
  auto& self = *static_cast<GlBackend*>(user);
  if (!self.liveContext_ || !(SDL_GL_GetCurrentContext() != nullptr)) return ++self.headlessTexture_;
  if (width <= 0 || height <= 0 || pitch < width * 4) return 0;
  GLint previousTexture = 0, previousAlignment = 0, previousRowLength = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousAlignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previousRowLength);
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch / 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, previousRowLength);
  glPixelStorei(GL_UNPACK_ALIGNMENT, previousAlignment);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTexture));
  return texture;
}

void GlBackend::destroyTexture(void* user, std::uint64_t name) {
  auto& self = *static_cast<GlBackend*>(user);
  if (!self.liveContext_ || !(SDL_GL_GetCurrentContext() != nullptr)) return;
  const GLuint texture = static_cast<GLuint>(name);
  if (texture) glDeleteTextures(1, &texture);
}

void GlBackend::submit(void* user, const void* vertices, std::size_t count,
    const RechigrosMvcVertexLayout* layout, const RechigrosMvcDraw* draws,
    std::size_t drawCount, int width, int height, int drawableWidth, int drawableHeight) {
  auto& self = *static_cast<GlBackend*>(user);
  if (!self.ready() || !self.liveContext_ || count == 0 || width <= 0 || height <= 0
      || drawableWidth <= 0 || drawableHeight <= 0
      || count > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max())) return;

  GLint program = 0, vertexArray = 0, vertexBuffer = 0, activeTexture = 0, texture = 0, sampler = 0;
  GLint sourceRgb = 0, destinationRgb = 0, sourceAlpha = 0, destinationAlpha = 0;
  GLint equationRgb = 0, equationAlpha = 0;
  GLint viewport[4]{}, scissor[4]{};
  GLboolean colorMask[4]{};
  const GLboolean blend = glIsEnabled(GL_BLEND), depth = glIsEnabled(GL_DEPTH_TEST),
      cull = glIsEnabled(GL_CULL_FACE), clip = glIsEnabled(GL_SCISSOR_TEST);
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vertexBuffer);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetIntegerv(GL_SCISSOR_BOX, scissor);
  glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  glGetIntegerv(GL_BLEND_SRC_RGB, &sourceRgb);
  glGetIntegerv(GL_BLEND_DST_RGB, &destinationRgb);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &sourceAlpha);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &destinationAlpha);
  glGetIntegerv(GL_BLEND_EQUATION_RGB, &equationRgb);
  glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equationAlpha);

  glEnable(GL_BLEND);
  glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glViewport(0, 0, drawableWidth, drawableHeight);
  glUseProgram(self.program_);
  glUniform2f(self.sizeLocation_, static_cast<float>(width), static_cast<float>(height));
  glUniform1i(glGetUniformLocation(self.program_, "image"), 0);
  glBindSampler(0, 0);
  glBindVertexArray(self.vertexArray_);
  glBindBuffer(GL_ARRAY_BUFFER, self.vertexBuffer_);
  glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * layout->stride), vertices, GL_STREAM_DRAW);
  const std::size_t offsets[] = {layout->position, layout->uv, layout->color, layout->rect, layout->shape};
  const GLint components[] = {2, 2, 4, 4, 2};
  for (GLuint index = 0; index < 5; ++index) {
    glEnableVertexAttribArray(index);
    glVertexAttribPointer(index, components[index], index == 2 ? GL_UNSIGNED_BYTE : GL_FLOAT,
        index == 2 ? GL_TRUE : GL_FALSE, static_cast<GLsizei>(layout->stride),
        reinterpret_cast<const void*>(offsets[index]));
  }
  bool premultiplied = false;
  for (std::size_t index = 0; index < drawCount; ++index) {
    const auto& draw = draws[index];
    const int x0 = std::clamp(draw.clip.x, 0, drawableWidth);
    const int y0 = std::clamp(draw.clip.y, 0, drawableHeight);
    const int x1 = std::clamp(draw.clip.x + draw.clip.w, 0, drawableWidth);
    const int y1 = std::clamp(draw.clip.y + draw.clip.h, 0, drawableHeight);
    if (x1 <= x0 || y1 <= y0 || draw.first > count || draw.count > count - draw.first) continue;
    glScissor(x0, drawableHeight - y1, x1 - x0, y1 - y0);
    const bool usePremultiplied = (draw.texture & kPremultipliedTexture) != 0;
    if (premultiplied != usePremultiplied) {
      premultiplied = usePremultiplied;
      glBlendFuncSeparate(premultiplied ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
          GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(draw.texture));
    glDrawArrays(GL_TRIANGLES, static_cast<GLint>(draw.first), static_cast<GLsizei>(draw.count));
  }

  // A capture pass may leave a deleted-but-current program alive until this pass binds
  // its own. Such a name is no longer restorable after the deferred deletion completes.
  glUseProgram(program == 0 || glIsProgram(static_cast<GLuint>(program))
      ? static_cast<GLuint>(program) : 0);
  glBindVertexArray(static_cast<GLuint>(vertexArray));
  glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(vertexBuffer));
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
  glBindSampler(0, static_cast<GLuint>(sampler));
  glActiveTexture(static_cast<GLenum>(activeTexture));
  glBlendEquationSeparate(static_cast<GLenum>(equationRgb), static_cast<GLenum>(equationAlpha));
  glBlendFuncSeparate(static_cast<GLenum>(sourceRgb), static_cast<GLenum>(destinationRgb),
      static_cast<GLenum>(sourceAlpha), static_cast<GLenum>(destinationAlpha));
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
  glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
  restoreEnable(GL_BLEND, blend);
  restoreEnable(GL_DEPTH_TEST, depth);
  restoreEnable(GL_CULL_FACE, cull);
  restoreEnable(GL_SCISSOR_TEST, clip);
}

} // namespace rechigros::app::ui
