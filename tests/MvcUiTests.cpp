#include "MvcHost.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
void require(bool condition, const char* message) {
  if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
struct Fixture {
  SDL_Window* window{};
  RechigrosMvcHost* host{};
  double now{};
  std::string clipboard;

  explicit Fixture(const char* fontPath) {
    require(SDL_Init(SDL_INIT_VIDEO), "SDL video initialized");
    window = SDL_CreateWindow("MVC headless tests", 640, 360, SDL_WINDOW_HIDDEN);
    require(window != nullptr, "hidden UI window created");
    RechigrosMvcBackend backend{};
    host = rechigros_mvc_create(window, &backend);
    require(host != nullptr, "MVC host initialized without a GPU");
    std::ifstream input{std::filesystem::u8path(fontPath), std::ios::binary};
    const std::vector<char> bytes{std::istreambuf_iterator<char>{input}, {}};
    require(!bytes.empty(), "bundled UI font loaded");
    rechigros_mvc_set_font(host, bytes.data(), bytes.size());
    const RechigrosMvcClipboard service{this,
      [](void* user) { return SDL_strdup(static_cast<Fixture*>(user)->clipboard.c_str()); },
      [](void* user, const char* value) { static_cast<Fixture*>(user)->clipboard = value; return true; }};
    rechigros_mvc_clipboard(host, &service);
  }
  ~Fixture() {
    rechigros_mvc_destroy(host);
    SDL_DestroyWindow(window);
    SDL_Quit();
  }
  void begin(const char* page) {
    now += 1.0 / 60.0;
    rechigros_mvc_begin(host, 640, 360, 640, 360, now);
    rechigros_mvc_page(host, page);
  }
  RechigrosMvcTextResult field(const char* id, char* value, std::size_t capacity,
      bool decimal = false, bool focus = false) {
    return rechigros_mvc_text_field(host, id, {40, 50, 500, 50}, value, capacity,
        20.0F, decimal, focus, 0xFFFFFFFFU);
  }
  void key(SDL_Keycode key, SDL_Keymod modifiers = SDL_KMOD_NONE) {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.windowID = SDL_GetWindowID(window);
    event.key.down = true;
    event.key.key = key;
    event.key.mod = modifiers;
    (void)rechigros_mvc_event(host, &event);
  }
  void text(const char* value, bool composing = false) {
    SDL_Event event{};
    event.type = composing ? SDL_EVENT_TEXT_EDITING : SDL_EVENT_TEXT_INPUT;
    if (composing) { event.edit.windowID = SDL_GetWindowID(window); event.edit.text = value; }
    else { event.text.windowID = SDL_GetWindowID(window); event.text.text = value; }
    require(rechigros_mvc_event(host, &event), "focused field consumed UTF-8 input");
  }
  bool pointer(bool down, float x, float y) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = down;
    event.button.x = x; event.button.y = y;
    return rechigros_mvc_event(host, &event);
  }
};
} // namespace

int main(int argc, char** argv) {
  require(argc == 2, "font argument supplied");
  Fixture fixture(argv[1]);
  const auto primaryPath = std::filesystem::u8path(argv[1]);
  std::ifstream primaryInput(primaryPath, std::ios::binary);
  const std::vector<char> primaryBytes{std::istreambuf_iterator<char>{primaryInput}, {}};
  std::ifstream fallbackInput(primaryPath.parent_path() / "font-fallback.ttf", std::ios::binary);
  const std::vector<char> fallbackBytes{std::istreambuf_iterator<char>{fallbackInput}, {}};
  require(!fallbackBytes.empty(), "the portable text fallback is bundled");
  require(!rechigros_mvc_has_glyph(fixture.host, 0x03AC, 20), "the main face lacks alpha with tonos");
  rechigros_mvc_set_font(fixture.host, primaryBytes.data(), primaryBytes.size());
  rechigros_mvc_add_fallback_font(fixture.host, primaryBytes.data(), primaryBytes.size());
  rechigros_mvc_add_fallback_font(fixture.host, fallbackBytes.data(), fallbackBytes.size());
  for (const char32_t codepoint : U"\u03AC\u03AD\u03AE\u03AF\u03CC\u03CD\u03CE\u038F\u0390\u03B0\u1F04\u00E9\u0101\u0416\u00FC") {
    if (codepoint == 0) continue;
    require(rechigros_mvc_has_glyph(fixture.host, static_cast<uint32_t>(codepoint), 20),
        "native controls reach a later fallback with a real Unicode glyph");
  }
  char value[128] = "中文";
  fixture.begin("editing");
  fixture.field("entry", value, sizeof(value), false, true);
  require(rechigros_mvc_wants_text(fixture.host), "native key responder owns text focus");
  fixture.key(SDLK_END);
  fixture.text("A");
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "中文A") == 0, "UTF-8 insertion uses complete codepoints");
  fixture.key(SDLK_A, SDL_KMOD_CTRL);
  fixture.key(SDLK_C, SDL_KMOD_CTRL);
  require(fixture.clipboard == "中文A", "select-all copies the complete UTF-8 value");
  fixture.text("Z");
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "Z") == 0, "typing replaces the selected range");
  fixture.key(SDLK_V, SDL_KMOD_CTRL);
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "Z中文A") == 0, "paste inserts at the caret");
  fixture.key(SDLK_Z, SDL_KMOD_CTRL);
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "Z") == 0, "undo restores the previous text");
  fixture.key(SDLK_Y, SDL_KMOD_CTRL);
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "Z中文A") == 0, "redo reapplies the edit");
  fixture.key(SDLK_A, SDL_KMOD_CTRL);
  fixture.key(SDLK_X, SDL_KMOD_CTRL);
  fixture.field("entry", value, sizeof(value));
  require(value[0] == 0 && fixture.clipboard == "Z中文A", "cut keeps selection and clipboard consistent");
  fixture.key(SDLK_Z, SDL_KMOD_CTRL);
  fixture.field("entry", value, sizeof(value));
  require(std::strcmp(value, "Z中文A") == 0, "cut is undoable");

  char number[16] = "0";
  fixture.begin("number");
  fixture.field("number", number, sizeof(number), true, true);
  fixture.text("12a.5");
  fixture.field("number", number, sizeof(number), true);
  require(std::strcmp(number, "12.5") == 0, "decimal input filters unsupported characters");
  fixture.begin("number");
  fixture.field("number", number, sizeof(number), true);
  fixture.key(SDLK_A, SDL_KMOD_CTRL);
  fixture.text("abc");
  const auto rejected = fixture.field("number", number, sizeof(number), true);
  require(!rejected.changed && std::strcmp(number, "12.5") == 0,
      "rejected input does not delete the selected numeric value");

  char bounded[8] = "中文";
  fixture.begin("bounded");
  fixture.field("bounded", bounded, sizeof(bounded), false, true);
  fixture.key(SDLK_END);
  fixture.text("字");
  fixture.field("bounded", bounded, sizeof(bounded));
  require(std::strcmp(bounded, "中文") == 0, "the byte limit never splits a UTF-8 character");
  fixture.text("A");
  fixture.field("bounded", bounded, sizeof(bounded));
  require(std::strcmp(bounded, "中文A") == 0, "the last available byte remains usable");

  char emptyOnly[1] = {};
  fixture.begin("empty-only");
  fixture.field("empty-only", emptyOnly, sizeof(emptyOnly), false, true);
  fixture.text("A");
  const auto full = fixture.field("empty-only", emptyOnly, sizeof(emptyOnly));
  require(!full.changed && emptyOnly[0] == 0, "a terminator-only buffer accepts no payload");

  char composing[128] = "文";
  fixture.begin("composition");
  fixture.field("ime", composing, sizeof(composing), false, true);
  fixture.key(SDLK_END);
  fixture.text("拼音", true);
  fixture.field("ime", composing, sizeof(composing));
  require(std::strcmp(composing, "文") == 0, "IME composition does not prematurely commit text");
  rechigros_mvc_render(fixture.host);
  require(rechigros_mvc_vertex_count(fixture.host) > 0, "the retained text view produces geometry headlessly");
  fixture.text("字");
  fixture.field("ime", composing, sizeof(composing));
  require(std::strcmp(composing, "文字") == 0, "IME commits the final UTF-8 text");
  fixture.key(SDLK_A, SDL_KMOD_CTRL);
  fixture.text("^1:C:/中文");
  fixture.field("ime", composing, sizeof(composing));
  require(std::strcmp(composing, "^1:C:/中文") == 0, "paths and caret sequences stay literal");
  fixture.key(SDLK_ESCAPE);
  const auto cancelled = fixture.field("ime", composing, sizeof(composing));
  require(std::strcmp(composing, "文") == 0 && !cancelled.submitted,
      "Escape restores the original value without submitting");
  fixture.begin("composition");
  fixture.field("ime", composing, sizeof(composing), false, true);
  fixture.key(SDLK_RETURN);
  const auto submitted = fixture.field("ime", composing, sizeof(composing));
  require(submitted.submitted && !rechigros_mvc_wants_text(fixture.host), "Enter submits and releases native text focus");

  fixture.begin("first-page");
  rechigros_mvc_control(fixture.host, "button", {100, 160, 160, 60}, nullptr, 0);
  rechigros_mvc_render(fixture.host);
  fixture.begin("first-page");
  require(fixture.pointer(true, 150, 180), "the native control captures its press");
  fixture.begin("second-page");
  rechigros_mvc_control(fixture.host, "button", {100, 160, 160, 60}, nullptr, 0);
  fixture.pointer(false, 150, 180);
  const auto foreign = rechigros_mvc_control(fixture.host, "button", {100, 160, 160, 60}, nullptr, 0);
  require(!foreign.pressed, "a new page does not accept a press inherited from its predecessor");

  std::puts("All ReChigros MVC UI tests passed");
  return 0;
}
