#pragma once

#include <SDL3/SDL.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RechigrosMvcHost RechigrosMvcHost;

typedef struct {
  float x, y, u, v;
  uint32_t color;
  float rect[4];
  float shape[2];
} RechigrosMvcVertex;

typedef struct {
  uint64_t texture;
  SDL_Rect clip;
  uint32_t first, count;
} RechigrosMvcDraw;

typedef struct {
  size_t stride;
  size_t position, uv, color, rect, shape;
} RechigrosMvcVertexLayout;

typedef struct {
  void *user;
  uint64_t (*createTexture)(void *user, int width, int height, const void *pixels, int pitch);
  void (*destroyTexture)(void *user, uint64_t texture);
  void (*submit)(void *user, const void *vertices, size_t count,
      const RechigrosMvcVertexLayout *layout, const RechigrosMvcDraw *draws, size_t drawCount,
      int width, int height, int drawableWidth, int drawableHeight);
} RechigrosMvcBackend;

typedef struct {
  void *user;
  char *(*read)(void *user);
  bool (*write)(void *user, const char *text);
} RechigrosMvcClipboard;

typedef struct {
  bool hovered, active, activated, deactivated, pressed;
} RechigrosMvcInteraction;

typedef struct {
  bool changed, submitted, active;
} RechigrosMvcTextResult;

RechigrosMvcHost *rechigros_mvc_create(SDL_Window *window, const RechigrosMvcBackend *backend);
void rechigros_mvc_destroy(RechigrosMvcHost *host);
void rechigros_mvc_set_font(RechigrosMvcHost *host, const void *bytes, size_t length);
void rechigros_mvc_set_symbols(RechigrosMvcHost *host, const void *bytes, size_t length);
void rechigros_mvc_add_fallback_font(RechigrosMvcHost *host, const void *bytes, size_t length);
bool rechigros_mvc_has_glyph(RechigrosMvcHost *host, uint32_t codepoint, float fontSize);
void rechigros_mvc_clipboard(RechigrosMvcHost *host, const RechigrosMvcClipboard *clipboard);
void rechigros_mvc_begin(RechigrosMvcHost *host, int width, int height,
    int drawableWidth, int drawableHeight, double now);
void rechigros_mvc_page(RechigrosMvcHost *host, const char *name);
bool rechigros_mvc_event(RechigrosMvcHost *host, const SDL_Event *event);
void rechigros_mvc_cancel_pointer(RechigrosMvcHost *host);
void rechigros_mvc_render(RechigrosMvcHost *host);
void rechigros_mvc_idle(RechigrosMvcHost *host);
void rechigros_mvc_reset(RechigrosMvcHost *host, const RechigrosMvcBackend *backend);
bool rechigros_mvc_wants_text(const RechigrosMvcHost *host);
bool rechigros_mvc_wants_pointer(const RechigrosMvcHost *host);

RechigrosMvcInteraction rechigros_mvc_control(RechigrosMvcHost *host, const char *name,
    SDL_FRect frame, const SDL_FPoint *polygon, size_t pointCount);
void rechigros_mvc_geometry(RechigrosMvcHost *host, int layer, const RechigrosMvcVertex *vertices,
    size_t count, uint64_t texture, SDL_FRect clip);
RechigrosMvcTextResult rechigros_mvc_text_field(RechigrosMvcHost *host, const char *name,
    SDL_FRect frame, char *text, size_t capacity, float fontSize, bool decimal,
    bool focus, uint32_t color);
void rechigros_mvc_text(RechigrosMvcHost *host, int layer, SDL_FPoint position,
    const char *text, float fontSize, uint32_t color, SDL_FRect clip);
SDL_FPoint rechigros_mvc_measure_text(RechigrosMvcHost *host, const char *text, float fontSize);
size_t rechigros_mvc_vertex_count(const RechigrosMvcHost *host);
size_t rechigros_mvc_copy_vertices(const RechigrosMvcHost *host, RechigrosMvcVertex *vertices, size_t capacity);
size_t rechigros_mvc_control_count(const RechigrosMvcHost *host);

#ifdef __cplusplus
}
#endif
