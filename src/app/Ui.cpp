#include "rechigros/app/Ui.hpp"

#include "rechigros/app/UiText.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "mvc/GlBackend.hpp"
#include "mvc/MvcHost.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace rechigros::app::ui {
namespace {
struct QueuedEvent {
  SDL_Event event{};
  std::string text;
};
struct Context {
  SDL_Window* window{};
  bool ownsWindow{};
  bool ownsVideo{};
  bool headless{};
  std::unique_ptr<GlBackend> backend;
  RechigrosMvcHost* host{};
  Metrics metrics;
  Input input;
  Paint background{Layer::Background};
  Paint content;
  Paint overlay{Layer::Overlay};
  std::vector<QueuedEvent> queued;
  std::vector<SDL_Keycode> keys;
  std::string modal;
  Rect modalBox;
  int page{-1};
  TouchPointer touch;
  TouchSnapshot contacts;
  unsigned inputLogs{};
  unsigned touchRecoveries{};
};
std::unique_ptr<Context> context;
constexpr float kPi = 3.14159265358979323846F;

Context& current() {
  if (!context && !initializeHeadless()) throw std::runtime_error("Cannot initialize ObjectivelyMVC");
  return *context;
}
SDL_FRect nativeRect(Rect rect) {
  return {rect.min.x, rect.min.y, std::max(0.0F, rect.max.x - rect.min.x),
      std::max(0.0F, rect.max.y - rect.min.y)};
}
Rect intersect(Rect first, Rect second) {
  Rect result{{std::max(first.min.x, second.min.x), std::max(first.min.y, second.min.y)},
      {std::min(first.max.x, second.max.x), std::min(first.max.y, second.max.y)}};
  result.max.x = std::max(result.min.x, result.max.x);
  result.max.y = std::max(result.min.y, result.max.y);
  return result;
}
void emit(Layer layer, Rect clip, std::uint64_t texture, std::span<const RechigrosMvcVertex> vertices) {
  if (clip.max.x <= clip.min.x || clip.max.y <= clip.min.y || vertices.empty()) return;
  auto& state = current();
  rechigros_mvc_geometry(state.host, static_cast<int>(layer), vertices.data(), vertices.size(),
      texture, nativeRect(clip));
}
RechigrosMvcVertex vertex(Point position, Color tint, Point uv = {}) {
  return {position.x, position.y, uv.x, uv.y, tint, {}, {}};
}
Point normal(Point first, Point second) {
  const float dx = second.x - first.x, dy = second.y - first.y;
  const float length = std::sqrt(dx * dx + dy * dy);
  return length > 0.0F ? Point{dy / length, -dx / length} : Point{};
}
Point joint(Point first, Point second) {
  Point result{(first.x + second.x) * 0.5F, (first.y + second.y) * 0.5F};
  const float squared = result.x * result.x + result.y * result.y;
  if (squared > 0.0F) {
    const float scale = std::min(1.0F / squared, 100.0F);
    result.x *= scale;
    result.y *= scale;
  }
  return result;
}
Color alpha(Color tint, float amount) {
  const auto value = static_cast<Color>(std::lround(static_cast<float>(tint >> kAlphaShift)
      * std::clamp(amount, 0.0F, 1.0F)));
  return (tint & ~kAlphaMask) | value << kAlphaShift;
}
void registerFont(Context& state) {
  const auto bytes = platform::AssetManager::readBinary(platform::assetRoot(), "res/font.ttf");
  if (!bytes.empty()) rechigros_mvc_set_font(state.host, bytes.data(), bytes.size());
  for (const auto& path : platform::AssetManager::fallbackFonts(platform::assetRoot())) {
    const auto fallback = platform::readBinaryFile(path);
    if (!fallback.empty()) rechigros_mvc_add_fallback_font(state.host, fallback.data(), fallback.size());
  }
}
} // namespace

bool initialize(SDL_Window* window) {
  shutdown();
  if (!window) return false;
  auto state = std::make_unique<Context>();
  state->window = window;
  state->backend = std::make_unique<GlBackend>();
  if (!state->backend->initialize()) return false;
  const auto callbacks = state->backend->callbacks();
  state->host = rechigros_mvc_create(window, &callbacks);
  if (!state->host) return false;
  registerFont(*state);
  context = std::move(state);
  return true;
}

bool initializeHeadless() {
  shutdown();
  auto state = std::make_unique<Context>();
  state->ownsVideo = (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0;
  if (state->ownsVideo) {
    const char* hint = SDL_GetHint(SDL_HINT_VIDEO_DRIVER);
    const bool hadHint = hint != nullptr;
    const std::string previous = hint ? hint : "";
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    const bool initialized = SDL_InitSubSystem(SDL_INIT_VIDEO);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    if (hadHint) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, previous.c_str());
    if (!initialized) return false;
  }
  state->window = SDL_CreateWindow("ReChigros UI self-test", 1280, 720, SDL_WINDOW_HIDDEN);
  if (!state->window) {
    if (state->ownsVideo) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }
  state->headless = state->ownsWindow = true;
  state->backend = std::make_unique<GlBackend>();
  const auto callbacks = state->backend->callbacks();
  state->host = rechigros_mvc_create(state->window, &callbacks);
  if (!state->host) {
    SDL_DestroyWindow(state->window);
    if (state->ownsVideo) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }
  registerFont(*state);
  context = std::move(state);
  return true;
}

void shutdown() {
  if (!context) return;
  auto state = std::move(context);
  rechigros_mvc_destroy(state->host);
  state->backend->release();
  if (state->ownsWindow) SDL_DestroyWindow(state->window);
  if (state->ownsVideo) SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void resetGraphics() {
  if (!context || context->headless) return;
  auto previous = std::move(context->backend);
  previous->contextLost();
  context->backend = std::make_unique<GlBackend>();
  if (!context->backend->initialize()) throw std::runtime_error("Cannot rebuild MVC GL resources");
  const auto callbacks = context->backend->callbacks();
  rechigros_mvc_reset(context->host, &callbacks);
}

void setMetrics(const Metrics& value) {
  auto& state = current();
  state.metrics = value;
  if (state.headless) {
    int width = 0, height = 0;
    SDL_GetWindowSize(state.window, &width, &height);
    if (width != static_cast<int>(value.size.x) || height != static_cast<int>(value.size.y)) {
      SDL_SetWindowSize(state.window, static_cast<int>(value.size.x), static_cast<int>(value.size.y));
    }
  }
}
void beginFrame(const Metrics& value) { setMetrics(value); beginFrame(); }
void beginFrame() {
  auto& state = current();
  state.input.pressed = state.input.released = state.input.cancelled = false;
  state.input.wheel = {};
  state.keys.clear();
  const auto& frame = state.metrics;
  rechigros_mvc_begin(state.host, static_cast<int>(frame.size.x), static_cast<int>(frame.size.y),
      static_cast<int>(std::lround(frame.size.x * frame.framebufferScale.x)),
      static_cast<int>(std::lround(frame.size.y * frame.framebufferScale.y)), frame.nowSec);
  const Rect bounds{{0, 0}, frame.size};
  state.background.reset(bounds);
  state.content.reset(bounds);
  state.overlay.reset(bounds);
  auto queued = std::move(state.queued);
  state.queued.clear();
  for (auto& input : queued) {
    if (input.event.type == SDL_EVENT_TEXT_INPUT) input.event.text.text = input.text.c_str();
    processEvent(input.event);
  }
}

bool processEvent(const SDL_Event& original) {
  auto& state = current();
  SDL_Event event = original;
  switch (event.type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WILL_ENTER_BACKGROUND: {
      cancelInput();
      return false;
    }
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
      const TouchContact contact{event.tfinger.touchID, event.tfinger.fingerID};
      if (SDL_GetLogPriority(SDL_LOG_CATEGORY_INPUT) <= SDL_LOG_PRIORITY_DEBUG && state.inputLogs++ < 2048) {
        SDL_LogDebug(SDL_LOG_CATEGORY_INPUT,
            "[input] finger type=%u device=%llu id=%llu x=%.4f y=%.4f primary=%llu/%llu down=%d",
            event.type, static_cast<unsigned long long>(contact.device),
            static_cast<unsigned long long>(contact.finger), event.tfinger.x, event.tfinger.y,
            static_cast<unsigned long long>(state.touch.contact().device),
            static_cast<unsigned long long>(state.touch.contact().finger), state.input.down);
      }
      if (event.type == SDL_EVENT_FINGER_DOWN) {
        if (state.touch.active()) {
          const auto snapshot = state.headless ? state.contacts : captureTouchSnapshot();
          const auto primary = state.touch.contact();
          if (state.touch.accepts(contact)
              || (snapshot.valid && !snapshot.contains(primary) && !snapshot.awaiting(primary))) {
            cancelInput();
          }
        }
        if (!state.touch.active()) {
          state.touch.begin(contact);
          state.input.cancelled = false;
        }
      }
      if (!state.touch.accepts(contact)) return false;
      const bool motion = event.type == SDL_EVENT_FINGER_MOTION;
      const bool down = event.type == SDL_EVENT_FINGER_DOWN;
      const bool cancelled = event.type == SDL_EVENT_FINGER_CANCELED;
      if (cancelled) {
        cancelInput();
        return false;
      }
      const float x = event.tfinger.x * state.metrics.size.x;
      const float y = event.tfinger.y * state.metrics.size.y;
      event = {};
      event.type = motion ? SDL_EVENT_MOUSE_MOTION : down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
      if (motion) {
        event.motion.windowID = SDL_GetWindowID(state.window);
        event.motion.x = x; event.motion.y = y;
        event.motion.state = SDL_BUTTON_LMASK;
      } else {
        event.button.windowID = SDL_GetWindowID(state.window);
        event.button.button = SDL_BUTTON_LEFT;
        event.button.down = down;
        event.button.x = x; event.button.y = y;
      }
      state.input.touch = true;
      const bool consumed = processEvent(event);
      if (!motion && !down) state.touch.reset();
      return consumed;
    }
    case SDL_EVENT_MOUSE_MOTION:
      if (event.motion.which == SDL_TOUCH_MOUSEID) return false;
      state.input.pointer = {event.motion.x, event.motion.y};
      break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event.button.which == SDL_TOUCH_MOUSEID || event.button.button != SDL_BUTTON_LEFT) return false;
      state.input.pointer = {event.button.x, event.button.y};
      state.input.down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
      if (state.input.down) {
        state.input.pressed = true;
        state.input.pressOrigin = state.input.pointer;
      } else {
        state.input.released = true;
      }
      break;
    case SDL_EVENT_MOUSE_WHEEL:
      state.input.wheel.x += event.wheel.x;
      state.input.wheel.y += event.wheel.y;
      break;
    case SDL_EVENT_KEY_DOWN:
      if (!event.key.repeat) state.keys.push_back(event.key.key);
      state.input.modifiers = event.key.mod;
      break;
    case SDL_EVENT_KEY_UP:
      state.input.modifiers = event.key.mod;
      break;
    default: break;
  }
  return rechigros_mvc_event(state.host, &event);
}

void cancelInput() {
  if (!context) return;
  auto& state = *context;
  rechigros_mvc_cancel_pointer(state.host);
  state.touch.reset();
  SDL_Event release{};
  release.type = SDL_EVENT_MOUSE_BUTTON_UP;
  release.button.windowID = SDL_GetWindowID(state.window);
  release.button.button = SDL_BUTTON_LEFT;
  release.button.x = release.button.y = -100.0F;
  (void)processEvent(release);
  state.input.pressed = false;
  state.input.cancelled = true;
}

void reconcileTouches(const TouchSnapshot& snapshot) {
  if (!context) return;
  auto& state = *context;
  state.contacts = snapshot;
  if (state.touch.lost(snapshot)) {
    if (state.touchRecoveries++ < 8) {
      SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "[input] recovering a missing primary touch %llu/%llu",
          static_cast<unsigned long long>(state.touch.contact().device),
          static_cast<unsigned long long>(state.touch.contact().finger));
    }
    cancelInput();
  }
}

bool hasTouch() { return context && context->touch.active(); }

void render() { rechigros_mvc_render(current().host); }
void idle() { if (context) rechigros_mvc_idle(context->host); }
bool ready() { return context && context->host; }
const Metrics& metrics() { return current().metrics; }
const Input& input() { return current().input; }
bool keyPressed(SDL_Keycode key) {
  const auto& keys = current().keys;
  return std::find(keys.begin(), keys.end(), key) != keys.end();
}
bool wantsPointer() { return context && rechigros_mvc_wants_pointer(context->host); }
bool wantsText() { return context && rechigros_mvc_wants_text(context->host); }
double time() { return current().metrics.nowSec; }
Paint* paint(Layer layer) {
  auto& state = current();
  if (layer == Layer::Background) return &state.background;
  if (layer == Layer::Overlay) return &state.overlay;
  return &state.content;
}
void selectPage(int id) {
  auto& state = current();
  if (state.page != id) {
    if (state.touch.active()) cancelInput();
    state.page = id;
  }
  const std::string name = "screen:" + std::to_string(id);
  rechigros_mvc_page(state.host, name.c_str());
}
void cancelPointer() { if (context) rechigros_mvc_cancel_pointer(context->host); }

ControlState control(std::string_view id, Rect bounds, std::span<const Point> polygon) {
  auto& state = current();
  std::array<SDL_FPoint, 8> points{};
  const std::size_t count = std::min(points.size(), polygon.size());
  for (std::size_t i = 0; i < count; ++i) points[i] = {polygon[i].x, polygon[i].y};
  const std::string name(id);
  const auto result = rechigros_mvc_control(state.host, name.c_str(), nativeRect(bounds), points.data(), count);
  return {result.pressed, result.hovered, result.active, result.activated, result.deactivated};
}
TextResult textField(std::string_view id, Rect bounds, char* value, std::size_t capacity,
    float size, bool decimal, bool focus, Color tint) {
  const std::string name(id);
  const auto result = rechigros_mvc_text_field(current().host, name.c_str(), nativeRect(bounds),
      value, capacity, size, decimal, focus, tint);
  return {result.changed, result.submitted, result.active};
}

Point measureText(std::string_view value, float size) {
  if (value.empty()) return {0, size};
  if (!fontCache().ready()) {
    const std::string text(value);
    const auto measured = rechigros_mvc_measure_text(current().host, text.c_str(), size);
    return {measured.x, measured.y};
  }
  const auto scale = metrics().framebufferScale;
  const float rasterSize = size * scale.x;
  float width = 0, maximum = 0;
  int lines = 1;
  std::uint32_t previous = 0;
  for (std::size_t index = 0; index < value.size();) {
    std::size_t bytes = 0;
    const auto codepoint = UiFontCache::decode(value, index, bytes);
    if (!bytes) break;
    index += bytes;
    if (codepoint == '\n') { maximum = std::max(maximum, width); width = 0; previous = 0; ++lines; continue; }
    if (codepoint == 0xFE0FU) continue;
    if (previous) width += fontCache().kerning(previous, codepoint, rasterSize, false) / scale.x;
    width += fontCache().advance(codepoint, rasterSize, false) / scale.x;
    previous = codepoint;
  }
  return {std::max(maximum, width), lines * (fontCache().ascent(rasterSize) + fontCache().descent(rasterSize)) / scale.y};
}
void tooltip(std::string_view text) {
  const auto point = input().pointer;
  const auto extent = measureText(text, 16);
  auto* output = paint(Layer::Overlay);
  output->fillRect({point.x + 10, point.y + 16}, {point.x + extent.x + 26, point.y + extent.y + 28}, color(20, 24, 30, 245), 4);
  output->text({point.x + 18, point.y + 22}, 16, color(255, 255, 255), text);
}

void openModal(std::string_view name) { current().modal = name; cancelPointer(); }
bool modalOpen(std::string_view name) { return current().modal == name; }
bool beginModal(std::string_view name, Point size) {
  auto& state = current();
  if (state.modal != name) return false;
  const auto viewport = state.metrics.size;
  const float scale = std::min(viewport.x / 1280.0F, viewport.y / 720.0F);
  const Point extent{size.x * std::max(0.7F, scale), size.y * std::max(0.7F, scale)};
  state.modalBox = {{(viewport.x - extent.x) * 0.5F, (viewport.y - extent.y) * 0.5F},
      {(viewport.x + extent.x) * 0.5F, (viewport.y + extent.y) * 0.5F}};
  (void)control("modal-shield", {{0, 0}, viewport});
  paint()->fillRect({0, 0}, viewport, color(0, 0, 0, 150));
  paint()->fillRect(state.modalBox.min, state.modalBox.max, color(25, 31, 40), 8);
  return true;
}
void endModal() {}
void closeModal() { current().modal.clear(); cancelPointer(); }
Rect modalBounds() { return current().modalBox; }

void enqueuePointerMotion(float x, float y) {
  QueuedEvent input;
  input.event.type = SDL_EVENT_MOUSE_MOTION;
  input.event.motion.windowID = SDL_GetWindowID(current().window);
  input.event.motion.x = x; input.event.motion.y = y;
  current().queued.push_back(std::move(input));
}
void enqueuePointerButton(bool down) {
  QueuedEvent input;
  input.event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
  input.event.button.windowID = SDL_GetWindowID(current().window);
  input.event.button.button = SDL_BUTTON_LEFT;
  input.event.button.down = down;
  Point point = current().input.pointer;
  for (auto iterator = current().queued.rbegin(); iterator != current().queued.rend(); ++iterator) {
    if (iterator->event.type == SDL_EVENT_MOUSE_MOTION) { point = {iterator->event.motion.x, iterator->event.motion.y}; break; }
  }
  input.event.button.x = point.x; input.event.button.y = point.y;
  current().queued.push_back(std::move(input));
}
void enqueueWheel(float x, float y) {
  QueuedEvent input;
  input.event.type = SDL_EVENT_MOUSE_WHEEL;
  input.event.wheel.windowID = SDL_GetWindowID(current().window);
  input.event.wheel.x = x; input.event.wheel.y = y;
  current().queued.push_back(std::move(input));
}
void enqueueKey(SDL_Keycode key, SDL_Keymod modifiers) {
  QueuedEvent input;
  input.event.type = SDL_EVENT_KEY_DOWN;
  input.event.key.windowID = SDL_GetWindowID(current().window);
  input.event.key.down = true;
  input.event.key.key = key;
  input.event.key.mod = modifiers;
  current().queued.push_back(std::move(input));
}
void enqueueText(std::string_view value) {
  QueuedEvent input;
  input.event.type = SDL_EVENT_TEXT_INPUT;
  input.event.text.windowID = SDL_GetWindowID(current().window);
  input.text = value;
  current().queued.push_back(std::move(input));
}
std::size_t vertexCount() { return rechigros_mvc_vertex_count(current().host); }
std::vector<Vertex> vertices() {
  std::vector<RechigrosMvcVertex> native(vertexCount());
  rechigros_mvc_copy_vertices(current().host, native.data(), native.size());
  std::vector<Vertex> result;
  result.reserve(native.size());
  for (const auto& point : native) result.push_back({{point.x, point.y}, {point.u, point.v}, point.color});
  return result;
}
std::size_t controlCount() { return rechigros_mvc_control_count(current().host); }

void Paint::reset(Rect clip) { clip_ = clip; clips_.clear(); path_.clear(); }
void Paint::pushClip(Point minimum, Point maximum, bool intersectPrevious) {
  clips_.push_back(clip_);
  const Rect next{minimum, maximum};
  clip_ = intersectPrevious ? intersect(clip_, next) : next;
}
void Paint::popClip() { if (!clips_.empty()) { clip_ = clips_.back(); clips_.pop_back(); } }
void Paint::quad(std::uint64_t texture, const std::array<Point, 4>& positions,
    const std::array<Point, 4>& uv, const std::array<Color, 4>& colors,
    const std::array<float, 4>& box, const std::array<float, 2>& shape) {
  std::array<RechigrosMvcVertex, 6> data{};
  constexpr int order[] = {0, 1, 2, 0, 2, 3};
  for (std::size_t i = 0; i < data.size(); ++i) {
    const int source = order[i];
    data[i] = vertex(positions[source], colors[source], uv[source]);
    std::copy(box.begin(), box.end(), data[i].rect);
    std::copy(shape.begin(), shape.end(), data[i].shape);
  }
  emit(layer_, clip_, texture, data);
}
void Paint::fillRect(Point minimum, Point maximum, Color fill, float radius) {
  if (!(fill & kAlphaMask) || maximum.x <= minimum.x || maximum.y <= minimum.y) return;
  const std::array<Point, 4> points{{minimum, {maximum.x, minimum.y}, maximum, {minimum.x, maximum.y}}};
  const std::array<Color, 4> colors{fill, fill, fill, fill};
  if (radius <= 0) quad(0, points, {}, colors);
  else quad(0, points, {}, colors, {(minimum.x + maximum.x) * 0.5F, (minimum.y + maximum.y) * 0.5F,
      (maximum.x - minimum.x) * 0.5F, (maximum.y - minimum.y) * 0.5F}, {radius, 0});
}
void Paint::strokeRect(Point minimum, Point maximum, Color stroke, float radius, float thickness) {
  if (!(stroke & kAlphaMask) || thickness <= 0 || maximum.x <= minimum.x || maximum.y <= minimum.y) return;
  const float expansion = (thickness - 1.0F) * 0.5F;
  minimum.x -= expansion; minimum.y -= expansion;
  maximum.x += expansion; maximum.y += expansion;
  quad(0, {{minimum, {maximum.x, minimum.y}, maximum, {minimum.x, maximum.y}}}, {},
      {stroke, stroke, stroke, stroke}, {(minimum.x + maximum.x) * 0.5F, (minimum.y + maximum.y) * 0.5F,
        (maximum.x - minimum.x) * 0.5F, (maximum.y - minimum.y) * 0.5F}, {radius, thickness});
}
void Paint::fillGradient(Point minimum, Point maximum, Color topLeft, Color topRight,
    Color bottomRight, Color bottomLeft) {
  quad(0, {{minimum, {maximum.x, minimum.y}, maximum, {minimum.x, maximum.y}}}, {},
      {topLeft, topRight, bottomRight, bottomLeft});
}
void Paint::fillPolygon(const Point* points, int count, Color fill) {
  if (!points || count < 3 || !(fill & kAlphaMask)) return;
  float area = 0;
  for (int i = 0; i < count; ++i) area += points[i].x * points[(i + 1) % count].y - points[(i + 1) % count].x * points[i].y;
  if (std::abs(area) < 0.000001F) return;
  std::vector<Point> normals(static_cast<std::size_t>(count)), inner(normals.size()), outer(normals.size());
  for (int i = 0; i < count; ++i) {
    normals[i] = normal(points[i], points[(i + 1) % count]);
    if (area < 0) { normals[i].x = -normals[i].x; normals[i].y = -normals[i].y; }
  }
  for (int i = 0; i < count; ++i) {
    const auto offset = joint(normals[(i + count - 1) % count], normals[i]);
    inner[i] = {points[i].x - offset.x * 0.5F, points[i].y - offset.y * 0.5F};
    outer[i] = {points[i].x + offset.x * 0.5F, points[i].y + offset.y * 0.5F};
  }
  for (int i = 1; i + 1 < count; ++i) {
    const RechigrosMvcVertex triangle[] = {vertex(inner[0], fill), vertex(inner[i], fill), vertex(inner[i + 1], fill)};
    emit(layer_, clip_, 0, triangle);
  }
  for (int i = 0; i < count; ++i) {
    const int next = (i + 1) % count;
    quad(0, {inner[i], inner[next], outer[next], outer[i]}, {}, {fill, fill, fill & ~kAlphaMask, fill & ~kAlphaMask});
  }
}
void Paint::polyline(const Point* points, int count, Color stroke, float thickness, bool closed) {
  if (!points || count < 2 || !(stroke & kAlphaMask) || thickness <= 0) return;
  thickness = std::max(1.0F, thickness);
  std::vector<Point> normals(static_cast<std::size_t>(count)), offsets(normals.size());
  const int segments = closed ? count : count - 1;
  for (int i = 0; i < segments; ++i) normals[i] = normal(points[i], points[(i + 1) % count]);
  if (!closed) normals[count - 1] = normals[count - 2];
  for (int i = 0; i < count; ++i) offsets[i] = !closed && (i == 0 || i == count - 1)
      ? normals[i] : joint(normals[(i + count - 1) % count], normals[i]);
  const float inner = std::max(0.0F, (thickness - 1.0F) * 0.5F), outer = inner + 1.0F;
  const auto offset = [&](int index, float distance) { return Point{points[index].x + offsets[index].x * distance,
      points[index].y + offsets[index].y * distance}; };
  for (int i = 0; i < segments; ++i) {
    const int next = (i + 1) % count;
    quad(0, {offset(i, -outer), offset(next, -outer), offset(next, -inner), offset(i, -inner)}, {},
        {stroke & ~kAlphaMask, stroke & ~kAlphaMask, stroke, stroke});
    quad(0, {offset(i, -inner), offset(next, -inner), offset(next, inner), offset(i, inner)}, {}, {stroke, stroke, stroke, stroke});
    quad(0, {offset(i, inner), offset(next, inner), offset(next, outer), offset(i, outer)}, {},
        {stroke, stroke, stroke & ~kAlphaMask, stroke & ~kAlphaMask});
  }
}
void Paint::line(Point from, Point to, Color stroke, float thickness) {
  const Point points[] = {{from.x + 0.5F, from.y + 0.5F}, {to.x + 0.5F, to.y + 0.5F}};
  polyline(points, 2, stroke, thickness);
}
void Paint::circle(Point center, float radius, Color fill, int segments) {
  if (radius <= 0 || !(fill & kAlphaMask)) return;
  if (segments <= 0) segments = std::clamp(static_cast<int>(std::ceil(kPi * std::sqrt(radius))), 12, 64);
  std::vector<Point> points(static_cast<std::size_t>(segments));
  for (int i = 0; i < segments; ++i) {
    const float angle = i * (2.0F * kPi / segments);
    points[i] = {center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)};
  }
  fillPolygon(points.data(), segments, fill);
}
void Paint::triangle(Point first, Point second, Point third, Color fill) {
  const Point points[] = {first, second, third};
  fillPolygon(points, 3, fill);
}
void Paint::image(std::uint64_t texture, Point minimum, Point maximum, Point uvMinimum, Point uvMaximum, Color tint) {
  imageQuad(texture, minimum, {maximum.x, minimum.y}, maximum, {minimum.x, maximum.y},
      uvMinimum, {uvMaximum.x, uvMinimum.y}, uvMaximum, {uvMinimum.x, uvMaximum.y}, tint);
}
void Paint::imageQuad(std::uint64_t texture, Point first, Point second, Point third, Point fourth,
    Point uvFirst, Point uvSecond, Point uvThird, Point uvFourth, Color tint) {
  if (!texture || !(tint & kAlphaMask)) return;
  quad(texture, {first, second, third, fourth}, {uvFirst, uvSecond, uvThird, uvFourth}, {tint, tint, tint, tint});
}
void Paint::imageFade(std::uint64_t texture, Point minimum, Point maximum, Point uvMinimum,
    Point uvMaximum, Color tint, float left, float right, float fadingWidth) {
  const auto fadeAt = [&](float x) { return fadingWidth > 0 && right > left
      ? alpha(tint, std::min((x - left) / fadingWidth, (right - x) / fadingWidth)) : tint; };
  const Color first = fadeAt(minimum.x), second = fadeAt(maximum.x);
  quad(texture, {{minimum, {maximum.x, minimum.y}, maximum, {minimum.x, maximum.y}}},
      {{uvMinimum, {uvMaximum.x, uvMinimum.y}, uvMaximum, {uvMinimum.x, uvMaximum.y}}}, {first, second, second, first});
}
void Paint::text(Point position, float size, Color tint, std::string_view value) {
  if (value.empty() || size <= 0 || !(tint & kAlphaMask)) return;
  if (!fontCache().ready()) {
    const std::string owned(value);
    rechigros_mvc_text(current().host, static_cast<int>(layer_), {position.x, position.y}, owned.c_str(), size, tint, nativeRect(clip_));
    return;
  }
  const auto scale = metrics().framebufferScale;
  const float rasterSize = size * scale.x;
  const float ascent = fontCache().ascent(rasterSize) / scale.y;
  const float lineHeight = (fontCache().ascent(rasterSize) + fontCache().descent(rasterSize) + fontCache().lineGap(rasterSize)) / scale.y;
  float x = position.x, baseline = position.y + ascent;
  std::uint32_t previous = 0;
  for (std::size_t index = 0; index < value.size();) {
    std::size_t bytes = 0;
    const auto codepoint = UiFontCache::decode(value, index, bytes);
    if (!bytes) break;
    index += bytes;
    if (codepoint == '\n') { x = position.x; baseline += lineHeight; previous = 0; continue; }
    if (codepoint == 0xFE0FU) continue;
    if (previous) x += fontCache().kerning(previous, codepoint, rasterSize, false) / scale.x;
    if (codepoint != ' ') {
      const auto* glyph = fontCache().glyph(codepoint, rasterSize, false);
      if (glyph && glyph->width > 0) {
        const Point minimum{std::round((x + glyph->offsetX / scale.x) * scale.x) / scale.x,
            std::round((baseline + glyph->offsetY / scale.y) * scale.y) / scale.y};
        const Point maximum{std::round((x + (glyph->offsetX + glyph->width) / scale.x) * scale.x) / scale.x,
            std::round((baseline + (glyph->offsetY + glyph->height) / scale.y) * scale.y) / scale.y};
        image(fontCache().textureId(), minimum, maximum, {glyph->u0, glyph->v0}, {glyph->u1, glyph->v1}, tint);
      }
    }
    x += fontCache().advance(codepoint, rasterSize, false) / scale.x;
    previous = codepoint;
  }
}
void Paint::clearPath() { path_.clear(); }
void Paint::arc(Point center, float radius, float from, float to, int segments) {
  if (segments <= 0) segments = std::max(4, static_cast<int>(std::ceil(std::abs(to - from) * std::sqrt(std::max(1.0F, radius)))));
  for (int i = 0; i <= segments; ++i) {
    const float angle = from + (to - from) * static_cast<float>(i) / segments;
    path_.push_back({center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)});
  }
}
void Paint::strokePath(Color stroke, float thickness, bool closed) {
  polyline(path_.data(), static_cast<int>(path_.size()), stroke, thickness, closed);
  path_.clear();
}

} // namespace rechigros::app::ui
