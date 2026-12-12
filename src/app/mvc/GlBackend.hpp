#pragma once

#include "MvcHost.h"
#include "rechigros/render/gl/Gl.hpp"

#include <cstddef>
#include <cstdint>

namespace rechigros::app::ui {

// An MVC renderer submits into the caller's current GL framebuffer and context.
class GlBackend final {
public:
  GlBackend() = default;
  ~GlBackend();
  GlBackend(const GlBackend&) = delete;
  GlBackend& operator=(const GlBackend&) = delete;

  bool initialize();
  void release() noexcept;
  void contextLost() noexcept;
  [[nodiscard]] RechigrosMvcBackend callbacks() noexcept;
  [[nodiscard]] bool ready() const noexcept { return program_ != 0; }

private:
  static std::uint64_t createTexture(void*, int, int, const void*, int);
  static void destroyTexture(void*, std::uint64_t);
  static void submit(void*, const void*, std::size_t, const RechigrosMvcVertexLayout*,
      const RechigrosMvcDraw*, std::size_t, int, int, int, int);

  GLuint program_{};
  GLuint vertexArray_{};
  GLuint vertexBuffer_{};
  GLint sizeLocation_{-1};
  std::uint64_t headlessTexture_{};
  bool liveContext_{};
};

} // namespace rechigros::app::ui
