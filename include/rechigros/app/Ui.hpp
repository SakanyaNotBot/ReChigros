#pragma once

#include <SDL3/SDL_events.h>
#include "rechigros/app/TouchInput.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct SDL_Window;

namespace rechigros::app::ui {

struct Point {
  float x{}, y{};
  constexpr Point() = default;
  constexpr Point(float xValue, float yValue) : x(xValue), y(yValue) {}
};
struct Rect {
  Point min{}, max{};
};
using Color = std::uint32_t;
// Native GL names occupy the low 32 bits of the MVC texture handle.
constexpr std::uint64_t kPremultipliedTexture = std::uint64_t{1} << 32;
constexpr unsigned kRedShift = 0, kGreenShift = 8, kBlueShift = 16, kAlphaShift = 24;
constexpr Color kAlphaMask = 0xFF000000U;
[[nodiscard]] constexpr Color color(int r, int g, int b, int a = 255) {
  return static_cast<Color>(r) | static_cast<Color>(g) << 8
      | static_cast<Color>(b) << 16 | static_cast<Color>(a) << 24;
}

struct Metrics {
  Point size{1280.0F, 720.0F};
  Point framebufferScale{1.0F, 1.0F};
  float deltaSec{1.0F / 60.0F};
  double nowSec{};
};
struct Input {
  Point pointer{-100.0F, -100.0F};
  Point pressOrigin{-100.0F, -100.0F};
  Point wheel{};
  bool down{}, pressed{}, released{}, cancelled{};
  bool touch{};
  SDL_Keymod modifiers{};
};
struct ControlState {
  bool pressed{}, hovered{}, active{}, activated{}, deactivated{};
};
struct TextResult {
  bool changed{}, submitted{}, active{};
};
struct Vertex {
  Point position;
  Point uv;
  Color color{};
};

enum class Layer : int { Background = -1, Content = 0, Overlay = 1 };

// Paint batches belong to retained MVC geometry views. Controls and text fields have
// persistent MVC identities, event capture and focus independent of their painted shapes.
class Paint final {
public:
  explicit Paint(Layer layer = Layer::Content) : layer_(layer) {}
  void reset(Rect clip);
  void fillRect(Point minimum, Point maximum, Color fill, float radius = 0.0F);
  void strokeRect(Point minimum, Point maximum, Color stroke, float radius = 0.0F,
      float thickness = 1.0F);
  void fillGradient(Point minimum, Point maximum, Color topLeft, Color topRight,
      Color bottomRight, Color bottomLeft);
  void fillPolygon(const Point* points, int count, Color fill);
  void polyline(const Point* points, int count, Color stroke, float thickness, bool closed = false);
  void line(Point from, Point to, Color stroke, float thickness = 1.0F);
  void circle(Point center, float radius, Color fill, int segments = 0);
  void triangle(Point first, Point second, Point third, Color fill);
  void image(std::uint64_t texture, Point minimum, Point maximum, Point uvMinimum = {0, 0},
      Point uvMaximum = {1, 1}, Color tint = 0xFFFFFFFFU);
  void imageQuad(std::uint64_t texture, Point first, Point second, Point third, Point fourth,
      Point uvFirst = {0, 0}, Point uvSecond = {1, 0}, Point uvThird = {1, 1},
      Point uvFourth = {0, 1}, Color tint = 0xFFFFFFFFU);
  void imageFade(std::uint64_t texture, Point minimum, Point maximum, Point uvMinimum,
      Point uvMaximum, Color tint, float left, float right, float fadingWidth);
  void text(Point position, float size, Color tint, std::string_view value);
  void pushClip(Point minimum, Point maximum, bool intersect = true);
  void popClip();
  void clearPath();
  void arc(Point center, float radius, float from, float to, int segments = 0);
  void strokePath(Color stroke, float thickness = 1.0F, bool closed = false);
  [[nodiscard]] Rect clip() const noexcept { return clip_; }

private:
  void quad(std::uint64_t texture, const std::array<Point, 4>& positions,
      const std::array<Point, 4>& uv, const std::array<Color, 4>& colors,
      const std::array<float, 4>& shapeRect = {}, const std::array<float, 2>& shape = {});
  Layer layer_;
  Rect clip_;
  std::vector<Rect> clips_;
  std::vector<Point> path_;
};

bool initialize(SDL_Window* window);
bool initializeHeadless();
void shutdown();
void resetGraphics();
void beginFrame();
void beginFrame(const Metrics& metrics);
bool processEvent(const SDL_Event& event);
void reconcileTouches(const TouchSnapshot& snapshot);
void cancelInput();
[[nodiscard]] bool hasTouch();
void render();
void idle();
[[nodiscard]] bool ready();
[[nodiscard]] const Metrics& metrics();
void setMetrics(const Metrics& metrics);
[[nodiscard]] const Input& input();
[[nodiscard]] bool keyPressed(SDL_Keycode key);
[[nodiscard]] bool wantsPointer();
[[nodiscard]] bool wantsText();
[[nodiscard]] double time();
[[nodiscard]] Paint* paint(Layer layer = Layer::Content);

void selectPage(int id);
void cancelPointer();
ControlState control(std::string_view id, Rect bounds, std::span<const Point> polygon = {});
TextResult textField(std::string_view id, Rect bounds, char* value, std::size_t capacity,
    float size, bool decimal = false, bool focus = false, Color tint = 0xFFFFFFFFU);
[[nodiscard]] Point measureText(std::string_view value, float size);
void tooltip(std::string_view text);

void openModal(std::string_view name);
[[nodiscard]] bool modalOpen(std::string_view name);
bool beginModal(std::string_view name, Point size = {420.0F, 190.0F});
void endModal();
void closeModal();
[[nodiscard]] Rect modalBounds();

// Synthetic input uses the same SDL/MVC event path as the application.
void enqueuePointerMotion(float x, float y);
void enqueuePointerButton(bool down);
void enqueueWheel(float x, float y);
void enqueueKey(SDL_Keycode key, SDL_Keymod modifiers = SDL_KMOD_NONE);
void enqueueText(std::string_view value);
[[nodiscard]] std::size_t vertexCount();
[[nodiscard]] std::vector<Vertex> vertices();
[[nodiscard]] std::size_t controlCount();

} // namespace rechigros::app::ui
