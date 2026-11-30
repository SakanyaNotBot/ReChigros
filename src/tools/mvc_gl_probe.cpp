#include "MvcHost.h"
#include "GlBackend.hpp"

#include "rechigros/render/gl/Gl.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
constexpr std::uint32_t rgba(unsigned r, unsigned g, unsigned b, unsigned a = 255) {
  return r | g << 8 | b << 16 | a << 24;
}
void quad(RechigrosMvcHost* host, SDL_FRect rectangle, std::uint32_t color) {
  const float x0 = rectangle.x, x1 = x0 + rectangle.w;
  const float y0 = rectangle.y, y1 = y0 + rectangle.h;
  const RechigrosMvcVertex vertices[] = {
      {x0, y0, 0, 0, color, {}, {}}, {x1, y0, 1, 0, color, {}, {}},
      {x0, y1, 0, 1, color, {}, {}}, {x1, y0, 1, 0, color, {}, {}},
      {x1, y1, 1, 1, color, {}, {}}, {x0, y1, 0, 1, color, {}, {}},
  };
  rechigros_mvc_geometry(host, 0, vertices, std::size(vertices), 0, {0, 0, 640, 360});
}
} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_Window* window = SDL_CreateWindow("mvc-gl-probe", 640, 360,
      SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (!window) { std::fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
  SDL_GLContext context = SDL_GL_CreateContext(window);
  if (!context) { std::fprintf(stderr, "GL context: %s\n", SDL_GetError()); return 1; }
#ifndef RECHIGROS_GLES
  if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress))) return 1;
#endif
  rechigros::app::ui::GlBackend backend;
  if (!backend.initialize()) return 1;
  const auto callbacks = backend.callbacks();
  RechigrosMvcHost* host = rechigros_mvc_create(window, &callbacks);
  if (!host) return 1;
  std::puts("MVC-GL host=ok (shared SDL_GL context)");
  if (argc > 1) {
    std::ifstream font{std::filesystem::u8path(argv[1]), std::ios::binary};
    const std::vector<char> bytes{std::istreambuf_iterator<char>{font}, {}};
    if (bytes.empty()) return 1;
    rechigros_mvc_set_font(host, bytes.data(), bytes.size());
  }

  char value[128] = "中文测试";
  const auto buildFrame = [&] {
    quad(host, {30, 30, 580, 300}, rgba(20, 30, 50));
    (void)rechigros_mvc_control(host, "action", {50, 80, 160, 60}, nullptr, 0);
    quad(host, {50, 80, 160, 60}, rgba(220, 50, 40));
    (void)rechigros_mvc_text_field(host, "entry", {240, 80, 320, 60}, value,
        sizeof(value), 20.0F, false, false, rgba(255, 255, 255));
    rechigros_mvc_text(host, 1, {60, 180}, "ObjectivelyMVC / 中文 / 123", 20.0F,
        rgba(255, 255, 255), {0, 0, 640, 360});
  };
  rechigros_mvc_begin(host, 640, 360, 640, 360, 0.0);
  rechigros_mvc_page(host, "probe");
  buildFrame();
  glViewport(0, 0, 640, 360);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  rechigros_mvc_render(host);
  std::printf("MVC-GL geometry=%zu controls=%zu\n", rechigros_mvc_vertex_count(host),
      rechigros_mvc_control_count(host));
  std::vector<unsigned char> pixels(640 * 360 * 4);
  glReadPixels(0, 0, 640, 360, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  unsigned red = 0, bright = 0;
  for (std::size_t offset = 0; offset < pixels.size(); offset += 4) {
    if (pixels[offset] > 180 && pixels[offset + 1] < 100 && pixels[offset + 2] < 100) ++red;
    if (pixels[offset] > 180 && pixels[offset + 1] > 180 && pixels[offset + 2] > 180) ++bright;
  }
  std::printf("MVC-GL pixels red=%u glyphs=%u\n", red, bright);
  bool ok = red > 5000 && bright > 100 && rechigros_mvc_control_count(host) == 2;

  rechigros_mvc_begin(host, 640, 360, 640, 360, 1.0);
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.windowID = SDL_GetWindowID(window);
  event.button.button = SDL_BUTTON_LEFT;
  event.button.down = true;
  event.button.x = 100; event.button.y = 110;
  const bool down = rechigros_mvc_event(host, &event);
  event.type = SDL_EVENT_MOUSE_BUTTON_UP;
  event.button.down = false;
  const bool up = rechigros_mvc_event(host, &event);
  const auto press = rechigros_mvc_control(host, "action", {50, 80, 160, 60}, nullptr, 0);
  ok = ok && down && up && press.pressed && !press.active;
  std::printf("MVC-GL input down=%d up=%d pressed=%d\n", down, up, press.pressed);
  buildFrame();
  rechigros_mvc_render(host);

  rechigros_mvc_begin(host, 640, 360, 640, 360, 2.0);
  (void)rechigros_mvc_text_field(host, "entry", {240, 80, 320, 60}, value,
      sizeof(value), 20.0F, false, true, rgba(255, 255, 255));
  SDL_Event text{};
  text.type = SDL_EVENT_TEXT_INPUT;
  text.text.windowID = SDL_GetWindowID(window);
  text.text.text = "A";
  const bool edited = rechigros_mvc_event(host, &text);
  const auto edit = rechigros_mvc_text_field(host, "entry", {240, 80, 320, 60}, value,
      sizeof(value), 20.0F, false, false, rgba(255, 255, 255));
  ok = ok && edited && edit.changed && std::strstr(value, "A") != nullptr;
  std::printf("MVC-GL text changed=%d value=%s\n", edit.changed, value);

  rechigros_mvc_destroy(host);
  backend.release();
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::puts(ok ? "MVC-GL PASS" : "MVC-GL FAIL");
  return ok ? 0 : 1;
}
