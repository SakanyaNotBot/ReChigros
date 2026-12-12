#include "MvcHost.h"
#include "TextField.h"

#include <Objectively.h>
#include <ObjectivelyMVC.h>

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Host-owned GL textures carry their native name separately from SDL_GPUTexture. */
typedef struct {
  Texture texture;
  TextureInterface *interface[0];
  RechigrosMvcBackend backend;
  uint64_t name;
  bool owned;
} GlTexture;

static Class *_GlTexture(void);
#define _Class _GlTexture
static void textureDealloc(Object *object) {
  GlTexture *texture = (GlTexture *) object;
  if (texture->owned && texture->name && texture->backend.destroyTexture) {
    texture->backend.destroyTexture(texture->backend.user, texture->name);
  }
  super(Object, object, dealloc);
}
static void textureInitialize(Class *clazz) {
  ((ObjectInterface *) clazz->interface)->dealloc = textureDealloc;
}
static Class *_GlTexture(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosGlTexture", .superclass = _Texture(),
      .instanceSize = sizeof(GlTexture), .interfaceSize = sizeof(TextureInterface),
      .initialize = textureInitialize });
  });
  return clazz;
}
#undef _Class

static Texture *wrapTexture(const RechigrosMvcBackend *backend, uint64_t name,
    int width, int height, bool owned) {
  GlTexture *texture = alloc(GlTexture);
  $((Object *) texture, init);
  texture->backend = *backend;
  texture->name = name;
  texture->owned = owned;
  texture->texture.size = MakeSize(width, height);
  texture->texture.type = SDL_GPU_TEXTURETYPE_2D;
  texture->texture.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  return (Texture *) texture;
}

typedef struct {
  RenderDevice device;
  RenderDeviceInterface *interface[0];
  RechigrosMvcBackend backend;
} GlDevice;
static Class *_GlDevice(void);
#define _Class _GlDevice
static Texture *deviceCreateTexture(RenderDevice *device, const SDL_GPUTextureCreateInfo *info,
    const void *pixels) {
  GlDevice *self = (GlDevice *) device;
  const uint64_t name = self->backend.createTexture
      ? self->backend.createTexture(self->backend.user, (int) info->width,
          (int) info->height, pixels, (int) info->width * 4) : 0;
  return wrapTexture(&self->backend, name, (int) info->width, (int) info->height, true);
}
static Texture *deviceCreateSurface(RenderDevice *device, SDL_Surface *surface,
    SDL_GPUTextureUsageFlags usage, bool mipmaps) {
  (void) usage; (void) mipmaps;
  SDL_Surface *rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
  if (!rgba) return NULL;
  GlDevice *self = (GlDevice *) device;
  const uint64_t name = self->backend.createTexture
      ? self->backend.createTexture(self->backend.user, rgba->w, rgba->h,
          rgba->pixels, rgba->pitch) : 0;
  Texture *texture = wrapTexture(&self->backend, name, rgba->w, rgba->h, true);
  SDL_DestroySurface(rgba);
  return texture;
}
static void deviceInitialize(Class *clazz) {
  ((RenderDeviceInterface *) clazz->interface)->createTexture = deviceCreateTexture;
  ((RenderDeviceInterface *) clazz->interface)->createTextureFromSurface = deviceCreateSurface;
}
static Class *_GlDevice(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosGlDevice", .superclass = _RenderDevice(),
      .instanceSize = sizeof(GlDevice), .interfaceSize = sizeof(RenderDeviceInterface),
      .initialize = deviceInitialize });
  });
  return clazz;
}
#undef _Class

typedef struct {
  Renderer renderer;
  RendererInterface *interface[0];
  RechigrosMvcBackend backend;
  Vector *draws;
  int width, height, drawableWidth, drawableHeight;
} GlRenderer;
static Class *_GlRenderer(void);
#define _Class _GlRenderer
static void rendererDealloc(Object *object) {
  release(((GlRenderer *) object)->draws);
  super(Object, object, dealloc);
}
static void rendererBegin(Renderer *renderer) {
  GlRenderer *self = (GlRenderer *) renderer;
  $(renderer->vertices, removeAll);
  $(renderer->drawArrays, removeAll);
  renderer->scissor = MakeRect(0, 0, self->drawableWidth, self->drawableHeight);
}
static void rendererClip(Renderer *renderer, const SDL_Rect *clip) {
  GlRenderer *self = (GlRenderer *) renderer;
  if (!clip) {
    renderer->scissor = MakeRect(0, 0, self->drawableWidth, self->drawableHeight);
  } else {
    const float sx = self->width ? (float) self->drawableWidth / self->width : 1.f;
    const float sy = self->height ? (float) self->drawableHeight / self->height : 1.f;
    renderer->scissor = MakeRect((int) floorf(clip->x * sx), (int) floorf(clip->y * sy),
        (int) ceilf(clip->w * sx), (int) ceilf(clip->h * sy));
  }
}
static void rendererReset(Renderer *renderer) {
  const Uint8 white[4] = {255, 255, 255, 255};
  renderer->white = release(renderer->white);
  renderer->white = $(renderer->device, createTexture, &(SDL_GPUTextureCreateInfo) {
    .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
    .width = 1, .height = 1, .layer_count_or_depth = 1, .num_levels = 1,
    .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER }, white);
}
static void rendererEnd(Renderer *renderer) {
  GlRenderer *self = (GlRenderer *) renderer;
  $(self->draws, removeAll);
  for (size_t i = 0; i < renderer->drawArrays->count; ++i) {
    const MVC_DrawArrays *draw = VectorElement(renderer->drawArrays, MVC_DrawArrays, i);
    const GlTexture *texture = (GlTexture *) draw->texture;
    const RechigrosMvcDraw output = { .texture = texture ? texture->name : 0,
      .clip = draw->scissor, .first = draw->firstVertex, .count = draw->vertexCount };
    $(self->draws, add, (ident) &output);
  }
  if (self->backend.submit) {
    const RechigrosMvcVertexLayout layout = { .stride = sizeof(MVC_Vertex),
      .position = offsetof(MVC_Vertex, position), .uv = offsetof(MVC_Vertex, uv),
      .color = offsetof(MVC_Vertex, color), .rect = offsetof(MVC_Vertex, rect),
      .shape = offsetof(MVC_Vertex, shape) };
    self->backend.submit(self->backend.user, renderer->vertices->elements,
        renderer->vertices->count, &layout, self->draws->elements, self->draws->count,
        self->width, self->height, self->drawableWidth, self->drawableHeight);
  }
}
static void rendererInitialize(Class *clazz) {
  ((ObjectInterface *) clazz->interface)->dealloc = rendererDealloc;
  RendererInterface *interface = clazz->interface;
  interface->beginFrame = rendererBegin;
  interface->endFrame = rendererEnd;
  interface->setClippingFrame = rendererClip;
  interface->renderDeviceDidReset = rendererReset;
}
static Class *_GlRenderer(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosGlRenderer", .superclass = _Renderer(),
      .instanceSize = sizeof(GlRenderer), .interfaceSize = sizeof(RendererInterface),
      .initialize = rendererInitialize });
  });
  return clazz;
}
#undef _Class

typedef struct MvcNode MvcNode;
typedef struct HostFont HostFont;
struct HostFont {
  HostFont *next;
  Font *font;
  Font **fallbacks;
  size_t fallbackCount;
  float size, density;
  unsigned generation;
};
static void releaseHostFont(HostFont *font) {
  if (font->font->font) TTF_ClearFallbackFonts(font->font->font);
  release(font->font);
  for (size_t i = 0; i < font->fallbackCount; ++i) release(font->fallbacks[i]);
  free(font->fallbacks);
  free(font);
}

struct RechigrosMvcHost {
  SDL_Window *window;
  RechigrosMvcClipboard clipboard;
  GlDevice *device;
  GlRenderer *renderer;
  WindowController *controller;
  View *root;
  MvcNode *nodes;
  HostFont *fonts;
  size_t fallbackCount;
  Vector *orderedNodes;
  MvcNode *lastGeometry;
  char *page;
  unsigned generation;
  unsigned order;
  unsigned geometryOrdinal;
  double now;
  SDL_FPoint pointer;
  bool pointerDown;
  bool foreignPress;
};

typedef enum { NodeControl, NodeGeometry, NodeTextField, NodeText } NodeKind;
struct MvcNode {
  MvcNode *next;
  RechigrosMvcHost *host;
  View *view;
  NodeKind kind;
  char *name;
  char *page;
  unsigned generation;
  unsigned order;
  int layer;
  SDL_FRect frame;
  SDL_FRect clip;
  SDL_FPoint polygon[8];
  size_t pointCount;
  RechigrosMvcInteraction interaction;
  bool changed, submitted, decimal;
  float fontSize;
  uint32_t color;
};

typedef struct { View view; ViewInterface *interface[0]; } HostPageView;
static Class *_HostPageView(void);
#define _Class _HostPageView
static void noRender(View *view, Renderer *renderer) { (void) view; (void) renderer; }
static void noTheme(View *view, const Theme *theme) { (void) view; (void) theme; }
static void pageLayout(View *view) {
  for (size_t i = 0; i < view->subviews->count; ++i) {
    View *child = $(view->subviews, objectAtIndex, i);
    $(child, layoutIfNeeded);
  }
}
static void pageInitialize(Class *clazz) {
  ViewInterface *interface = clazz->interface;
  interface->render = noRender;
  interface->applyThemeIfNeeded = noTheme;
  interface->layoutSubviews = pageLayout;
}
static Class *_HostPageView(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosHostPageView", .superclass = _View(),
      .instanceSize = sizeof(HostPageView), .interfaceSize = sizeof(ViewInterface),
      .initialize = pageInitialize });
  });
  return clazz;
}
#undef _Class

static bool contains(const MvcNode *node, float x, float y) {
  if (x < node->frame.x || y < node->frame.y || x > node->frame.x + node->frame.w
      || y > node->frame.y + node->frame.h) return false;
  if (node->pointCount < 3) return true;
  bool inside = false;
  for (size_t i = 0, j = node->pointCount - 1; i < node->pointCount; j = i++) {
    const SDL_FPoint a = node->polygon[i], b = node->polygon[j];
    if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) inside = !inside;
  }
  return inside;
}

typedef struct { Control control; ControlInterface *interface[0]; MvcNode *node; } PageControl;
static Class *_PageControl(void);
#define _Class _PageControl
static bool controlContains(const View *view, const SDL_Point *point) {
  return contains(((const PageControl *) view)->node, (float) point->x, (float) point->y);
}
static bool controlCapture(Control *control, const SDL_Event *event) {
  MvcNode *node = ((PageControl *) control)->node;
  RechigrosMvcHost *host = node->host;
  if (host->foreignPress) return false;
  switch (event->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (event->button.button == SDL_BUTTON_LEFT && contains(node, event->button.x, event->button.y)) {
        node->interaction.active = true;
        node->interaction.activated = true;
        return true;
      }
      break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event->button.button == SDL_BUTTON_LEFT && node->interaction.active) {
        node->interaction.active = false;
        node->interaction.deactivated = true;
        node->interaction.pressed = contains(node, event->button.x, event->button.y);
        $((View *) control, resignTouchResponder);
        return true;
      }
      break;
    case SDL_EVENT_MOUSE_MOTION:
      return node->interaction.active;
    default: break;
  }
  return false;
}
static void controlInitialize(Class *clazz) {
  ((ViewInterface *) clazz->interface)->containsPoint = controlContains;
  ((ViewInterface *) clazz->interface)->render = noRender;
  ((ControlInterface *) clazz->interface)->captureEvent = controlCapture;
}
static Class *_PageControl(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosPageControl", .superclass = _Control(),
      .instanceSize = sizeof(PageControl), .interfaceSize = sizeof(ControlInterface),
      .initialize = controlInitialize });
  });
  return clazz;
}
#undef _Class

typedef struct { View view; ViewInterface *interface[0]; Vector *vertices; Texture *texture; SDL_FRect clip; } GeometryView;
static Class *_GeometryView(void);
#define _Class _GeometryView
static void geometryDealloc(Object *object) {
  GeometryView *view = (GeometryView *) object;
  release(view->vertices);
  release(view->texture);
  super(Object, object, dealloc);
}
static void geometryRender(View *view, Renderer *renderer) {
  GeometryView *self = (GeometryView *) view;
  const int x = (int) floorf(self->clip.x), y = (int) floorf(self->clip.y);
  const SDL_Rect clip = {x, y, (int) ceilf(self->clip.x + self->clip.w) - x,
    (int) ceilf(self->clip.y + self->clip.h) - y};
  if (clip.w <= 0 || clip.h <= 0 || !self->vertices->count) return;
  $(renderer, setClippingFrame, &clip);
  $(renderer, pushDrawArrays, self->vertices->elements, self->vertices->count, self->texture, NULL);
}
static void geometryInitialize(Class *clazz) {
  ((ObjectInterface *) clazz->interface)->dealloc = geometryDealloc;
  ((ViewInterface *) clazz->interface)->render = geometryRender;
}
static Class *_GeometryView(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosGeometryView", .superclass = _View(),
      .instanceSize = sizeof(GeometryView), .interfaceSize = sizeof(ViewInterface),
      .initialize = geometryInitialize });
  });
  return clazz;
}
#undef _Class

typedef struct { Text text; TextInterface *interface[0]; SDL_FRect clip; } HostText;
static Class *_HostText(void);
#define _Class _HostText
static void hostTextRender(View *view, Renderer *renderer) {
  const SDL_FRect bounds = ((HostText *) view)->clip;
  const int x = (int) floorf(bounds.x), y = (int) floorf(bounds.y);
  const SDL_Rect clip = {x, y, (int) ceilf(bounds.x + bounds.w) - x,
    (int) ceilf(bounds.y + bounds.h) - y};
  if (clip.w <= 0 || clip.h <= 0) return;
  $(renderer, setClippingFrame, &clip);
  super(View, view, render, renderer);
}
static void hostTextInitialize(Class *clazz) {
  ((ViewInterface *) clazz->interface)->render = hostTextRender;
}
static Class *_HostText(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosHostText", .superclass = _Text(),
      .instanceSize = sizeof(HostText), .interfaceSize = sizeof(TextInterface),
      .initialize = hostTextInitialize });
  });
  return clazz;
}
#undef _Class

static SDL_Color unpackColor(uint32_t color) {
  return (SDL_Color) { (Uint8) color, (Uint8) (color >> 8), (Uint8) (color >> 16), (Uint8) (color >> 24) };
}

static MvcNode *findNode(RechigrosMvcHost *host, const char *name, NodeKind kind) {
  for (MvcNode *node = host->nodes; node; node = node->next) {
    if (node->kind == kind && !strcmp(node->name, name) && !strcmp(node->page, host->page)) return node;
  }
  MvcNode *node = calloc(1, sizeof(*node));
  if (!node) return NULL;
  node->host = host;
  node->name = SDL_strdup(name);
  node->page = SDL_strdup(host->page);
  node->kind = kind;
  switch (kind) {
    case NodeControl: {
      PageControl *control = (PageControl *) $((View *) alloc(PageControl), initWithFrame, NULL);
      control->node = node;
      node->view = (View *) control;
      break;
    }
    case NodeGeometry: {
      GeometryView *geometry = $(alloc(GeometryView), initWithFrame, NULL);
      geometry->vertices = $(alloc(Vector), initWithSize, sizeof(MVC_Vertex));
      node->view = (View *) geometry;
      node->view->pointerEvents = ViewPointerEventsNone;
      break;
    }
    case NodeTextField: {
      TextView *field = $((TextView *) alloc(RechigrosTextField), initWithFrame, NULL);
      field->isEditable = true;
      field->delegate.data = node;
      node->view = (View *) field;
      break;
    }
    case NodeText:
      node->view = (View *) $((Text *) alloc(HostText), initWithText, "", NULL);
      ((Text *) node->view)->plainText = true;
      node->view->pointerEvents = ViewPointerEventsNone;
      break;
  }
  node->view->alignment = ViewAlignmentNone;
  $(host->root, addSubview, node->view);
  node->next = host->nodes;
  host->nodes = node;
  return node;
}

static void useNode(RechigrosMvcHost *host, MvcNode *node, SDL_FRect frame, int layer) {
  host->root->visibility = ViewVisibilityVisible;
  node->generation = host->generation;
  node->order = host->order++;
  node->layer = layer;
  node->frame = frame;
  node->view->frame = (SDL_Rect) { (int) floorf(frame.x), (int) floorf(frame.y),
    (int) ceilf(frame.w), (int) ceilf(frame.h) };
  node->view->visibility = ViewVisibilityVisible;
  node->view->needsLayout = true;
}

RechigrosMvcHost *rechigros_mvc_create(SDL_Window *window, const RechigrosMvcBackend *backend) {
  if (!window || !backend) return NULL;
  RechigrosMvcHost *host = calloc(1, sizeof(*host));
  if (!host) return NULL;
  host->window = window;
  host->page = SDL_strdup("");
  host->orderedNodes = $(alloc(Vector), initWithSize, sizeof(MvcNode *));
  host->device = alloc(GlDevice);
  $((Object *) host->device, init);
  host->device->device.window = window;
  host->device->backend = *backend;
  host->renderer = $(alloc(GlRenderer), initWithDevice, (RenderDevice *) host->device);
  host->renderer->backend = *backend;
  host->renderer->draws = $(alloc(Vector), initWithSize, sizeof(RechigrosMvcDraw));
  host->root = (View *) $(alloc(HostPageView), initWithFrame, NULL);
  host->root->autoresizingMask = ViewAutoresizingNone;
  host->controller = $(alloc(WindowController), initWithRenderer, (Renderer *) host->renderer);
  ViewController *controller = $(alloc(ViewController), init);
  $(controller, setView, host->root);
  $(host->controller, setViewController, controller);
  release(controller);
  $(host->root, moveToWindow, window);
  return host;
}

void rechigros_mvc_destroy(RechigrosMvcHost *host) {
  if (!host) return;
  rechigros_mvc_cancel_pointer(host);
  release(host->controller);
  for (MvcNode *node = host->nodes; node;) {
    MvcNode *next = node->next;
    release(node->view);
    SDL_free(node->name);
    SDL_free(node->page);
    free(node);
    node = next;
  }
  release(host->root);
  for (HostFont *font = host->fonts; font;) {
    HostFont *next = font->next;
    releaseHostFont(font);
    font = next;
  }
  release(host->orderedNodes);
  release(host->renderer);
  release(host->device);
  SDL_free(host->page);
  free(host);
}

static bool cacheFont(const void *bytes, size_t length, const char *family) {
  if (!bytes || !length) return false;
  (void) _Font();
  SDL_IOStream *input = SDL_IOFromConstMem(bytes, length);
  TTF_Font *probe = input ? TTF_OpenFontIO(input, true, 20.f) : NULL;
  if (!probe) return false;
  TTF_CloseFont(probe);
  Data *data = $$(Data, dataWithBytes, bytes, length);
  $$(Font, cacheFont, data, family);
  release(data);
  return true;
}
void rechigros_mvc_set_font(RechigrosMvcHost *host, const void *bytes, size_t length) {
  if (!host || !cacheFont(bytes, length, "ReChigros")) return;
  for (HostFont *font = host->fonts; font;) {
    HostFont *next = font->next;
    releaseHostFont(font);
    font = next;
  }
  host->fonts = NULL;
  host->fallbackCount = 0;
}
void rechigros_mvc_add_fallback_font(RechigrosMvcHost *host, const void *bytes, size_t length) {
  if (!host) return;
  char family[64];
  SDL_snprintf(family, sizeof(family), "ReChigrosFallback%zu", host->fallbackCount);
  if (cacheFont(bytes, length, family)) host->fallbackCount++;
}
void rechigros_mvc_set_symbols(RechigrosMvcHost *host, const void *bytes, size_t length) {
  rechigros_mvc_add_fallback_font(host, bytes, length);
}

void rechigros_mvc_clipboard(RechigrosMvcHost *host, const RechigrosMvcClipboard *clipboard) {
  if (host) host->clipboard = clipboard ? *clipboard : (RechigrosMvcClipboard) {0};
}

void rechigros_mvc_begin(RechigrosMvcHost *host, int width, int height,
    int drawableWidth, int drawableHeight, double now) {
  if (!host) return;
  host->generation++;
  host->order = host->geometryOrdinal = 0;
  host->lastGeometry = NULL;
  host->now = now;
  host->renderer->width = width;
  host->renderer->height = height;
  host->renderer->drawableWidth = drawableWidth;
  host->renderer->drawableHeight = drawableHeight;
  host->root->frame = MakeRect(0, 0, width, height);
  for (MvcNode *node = host->nodes; node; node = node->next) {
    node->interaction.activated = node->interaction.deactivated = node->interaction.pressed = false;
    node->changed = node->submitted = false;
  }
}

void rechigros_mvc_page(RechigrosMvcHost *host, const char *name) {
  if (!host || !name || !strcmp(host->page, name)) return;
  rechigros_mvc_cancel_pointer(host);
  SDL_free(host->page);
  host->page = SDL_strdup(name);
  for (MvcNode *node = host->nodes; node; node = node->next) node->view->visibility = ViewVisibilityHidden;
}

bool rechigros_mvc_event(RechigrosMvcHost *host, const SDL_Event *event) {
  if (!host || !event) return false;
  if (event->type == SDL_EVENT_MOUSE_MOTION) host->pointer = (SDL_FPoint) {event->motion.x, event->motion.y};
  if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
    host->pointer = (SDL_FPoint) {event->button.x, event->button.y};
    host->pointerDown = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
  }
  View *keyResponder = $(host->controller, keyResponder);
  bool consumed = $(host->controller, respondToEvent, event);
  if (consumed && keyResponder && event->type == SDL_EVENT_KEY_DOWN
      && (event->key.key == SDLK_RETURN || event->key.key == SDLK_KP_ENTER)) {
    for (MvcNode *node = host->nodes; node; node = node->next) {
      if (node->view == keyResponder) { node->submitted = true; break; }
    }
  }
  if (event->type == SDL_EVENT_MOUSE_BUTTON_UP) host->foreignPress = false;
  return consumed;
}

void rechigros_mvc_cancel_pointer(RechigrosMvcHost *host) {
  if (!host) return;
  host->foreignPress = host->pointerDown;
  SDL_SetPointerProperty(SDL_GetWindowProperties(host->window), "touchResponder", NULL);
  View *responder = $(host->controller, keyResponder);
  if (responder) $(responder, resignKeyResponder);
  for (MvcNode *node = host->nodes; node; node = node->next) node->interaction = (RechigrosMvcInteraction) {0};
}

static int compareNodes(void *unused, const void *a, const void *b) {
  (void) unused;
  const MvcNode *first = *((MvcNode *const *) a), *second = *((MvcNode *const *) b);
  if (first->layer != second->layer) return first->layer < second->layer ? -1 : 1;
  return first->order < second->order ? -1 : first->order != second->order;
}

void rechigros_mvc_render(RechigrosMvcHost *host) {
  if (!host) return;
  size_t count = 0;
  for (MvcNode *node = host->nodes; node; node = node->next) {
    node->view->visibility = node->generation == host->generation && !strcmp(node->page, host->page)
        ? ViewVisibilityVisible : ViewVisibilityHidden;
    if (node->view->visibility == ViewVisibilityVisible) ++count;
  }
  $(host->orderedNodes, removeAll);
  for (MvcNode *node = host->nodes; node; node = node->next) {
    if (node->view->visibility == ViewVisibilityVisible) $(host->orderedNodes, add, &node);
  }
  MvcNode **nodes = host->orderedNodes->elements;
  if (count) SDL_qsort_r(nodes, count, sizeof(*nodes), compareNodes, NULL);
  // Permuting retained references avoids detaching focused controls or reloading fonts.
  Array *children = (Array *) host->root->subviews;
  for (size_t i = 0; i < count; ++i) {
    View *view = nodes[i]->view;
    if (children->elements[i] != view) {
      const ssize_t current = $(children, indexOfObject, view);
      assert(current >= 0);
      children->elements[current] = children->elements[i];
      children->elements[i] = view;
    }
  }
  // Virtualized lists must not retain a new Control for every song ever scrolled past.
  // Keep live capture/focus, and retire controls absent from two complete frames.
  View *focused = $(host->controller, keyResponder), *captured = $(host->controller, touchResponder);
  MvcNode **link = &host->nodes;
  while (*link) {
    MvcNode *node = *link;
    if (node->kind == NodeControl && host->generation - node->generation > 2
        && !node->interaction.active && node->view != focused && node->view != captured) {
      *link = node->next;
      $(node->view, removeFromSuperview);
      release(node->view);
      SDL_free(node->name);
      SDL_free(node->page);
      free(node);
    } else link = &node->next;
  }
  // Reclaim font sizes retained only by finished animations.
  HostFont **fontLink = &host->fonts;
  while (*fontLink) {
    HostFont *font = *fontLink;
    if (host->generation - font->generation > 2 && font->font->object.referenceCount == 1) {
      *fontLink = font->next;
      releaseHostFont(font);
    } else fontLink = &font->next;
  }
  MVC_InvalidateRenderFrames();
  if (!host->renderer->renderer.white) $((Renderer *) host->renderer, renderDeviceDidReset);
  $(host->controller, render);
}

void rechigros_mvc_idle(RechigrosMvcHost *host) {
  if (!host || host->root->visibility == ViewVisibilityHidden) return;
  rechigros_mvc_cancel_pointer(host);
  host->root->visibility = ViewVisibilityHidden;
}

void rechigros_mvc_reset(RechigrosMvcHost *host, const RechigrosMvcBackend *backend) {
  if (!host || !backend) return;
  $(host->controller->viewController, renderDeviceWillReset);
  $((Renderer *) host->renderer, renderDeviceWillReset);
  host->device->backend = *backend;
  host->renderer->backend = *backend;
  $((Renderer *) host->renderer, renderDeviceDidReset);
  $(host->controller->viewController, renderDeviceDidReset);
}

bool rechigros_mvc_wants_text(const RechigrosMvcHost *host) {
  return host && $(host->controller, keyResponder) != NULL;
}
bool rechigros_mvc_wants_pointer(const RechigrosMvcHost *host) {
  return host && $(host->controller, touchResponder) != NULL;
}

RechigrosMvcInteraction rechigros_mvc_control(RechigrosMvcHost *host, const char *name,
    SDL_FRect frame, const SDL_FPoint *polygon, size_t pointCount) {
  if (!host || !name) return (RechigrosMvcInteraction) {0};
  MvcNode *node = findNode(host, name, NodeControl);
  if (!node) return (RechigrosMvcInteraction) {0};
  useNode(host, node, frame, 0);
  node->pointCount = pointCount < lengthof(node->polygon) ? pointCount : lengthof(node->polygon);
  if (node->pointCount) memcpy(node->polygon, polygon, node->pointCount * sizeof(*polygon));
  node->interaction.hovered = contains(node, host->pointer.x, host->pointer.y);
  host->lastGeometry = NULL;
  return node->interaction;
}

void rechigros_mvc_geometry(RechigrosMvcHost *host, int layer, const RechigrosMvcVertex *vertices,
    size_t count, uint64_t texture, SDL_FRect clip) {
  if (!host || !count) return;
  MvcNode *node = host->lastGeometry;
  GeometryView *geometry = node ? (GeometryView *) node->view : NULL;
  if (!node || node->layer != layer || !SDL_RectsEqualFloat(&node->clip, &clip)
      || (geometry->texture ? ((GlTexture *) geometry->texture)->name : 0) != texture) {
    char name[48];
    SDL_snprintf(name, sizeof(name), "geometry:%u", host->geometryOrdinal++);
    node = findNode(host, name, NodeGeometry);
    if (!node) return;
    geometry = (GeometryView *) node->view;
    useNode(host, node, (SDL_FRect) {0, 0, (float) host->renderer->width,
        (float) host->renderer->height}, layer);
    $(geometry->vertices, removeAll);
    geometry->texture = release(geometry->texture);
    geometry->texture = texture ? wrapTexture(&host->renderer->backend, texture, 1, 1, false) : NULL;
    geometry->clip = node->clip = clip;
    host->lastGeometry = node;
  }
  for (size_t i = 0; i < count; ++i) {
    const RechigrosMvcVertex *input = &vertices[i];
    MVC_Vertex output = { .position = {{input->x, input->y}}, .uv = {{input->u, input->v}},
      .color = unpackColor(input->color),
      .rect = {{input->rect[0], input->rect[1], input->rect[2], input->rect[3]}},
      .shape = {{input->shape[0], input->shape[1]}} };
    $(geometry->vertices, add, &output);
  }
}

static float fontDensity(const RechigrosMvcHost *host) {
  const GlRenderer *renderer = host->renderer;
  const float x = renderer->width > 0 ? (float) renderer->drawableWidth / renderer->width : 1.f;
  const float y = renderer->height > 0 ? (float) renderer->drawableHeight / renderer->height : 1.f;
  return max(1.75f, min(x, y));
}
static Font *resolveFont(RechigrosMvcHost *host, float size) {
  const float density = fontDensity(host);
  for (HostFont *entry = host->fonts; entry; entry = entry->next) {
    if (entry->size == size && entry->density == density) {
      entry->generation = host->generation;
      return retain(entry->font);
    }
  }
  HostFont *entry = calloc(1, sizeof(*entry));
  if (!entry) return retain($$(Font, defaultFont));
  entry->size = size;
  entry->density = density;
  entry->generation = host->generation;
  entry->font = $$(Font, fontWithAttributes, &(FontAttributes) {
    .family = "ReChigros", .size = max(1, (int) lroundf(size)), .style = FontStyleRegular }, density);
  if (!entry->font->bitmap.surface && !strcmp(entry->font->family, "ReChigros")) {
    TTF_SetFontSize(entry->font->font, size * density);
  }
  if (host->fallbackCount) {
    entry->fallbacks = calloc(host->fallbackCount, sizeof(*entry->fallbacks));
    for (size_t i = 0; entry->fallbacks && i < host->fallbackCount; ++i) {
      char family[64];
      SDL_snprintf(family, sizeof(family), "ReChigrosFallback%zu", i);
      Font *fallback = $$(Font, fontWithAttributes, &(FontAttributes) {
        .family = family, .size = max(1, (int) lroundf(size)), .style = FontStyleRegular }, density);
      if (fallback->font && entry->font->font) {
        if (!fallback->bitmap.surface) TTF_SetFontSize(fallback->font, size * density);
        if (TTF_AddFallbackFont(entry->font->font, fallback->font)) {
          entry->fallbacks[entry->fallbackCount++] = fallback;
          continue;
        }
      }
      release(fallback);
    }
  }
  entry->next = host->fonts;
  host->fonts = entry;
  return retain(entry->font);
}
bool rechigros_mvc_has_glyph(RechigrosMvcHost *host, uint32_t codepoint, float fontSize) {
  if (!host) return false;
  Font *font = resolveFont(host, fontSize);
  bool found = font->font && TTF_FontHasGlyph(font->font, codepoint);
  for (HostFont *entry = host->fonts; !found && entry; entry = entry->next) {
    if (entry->font != font) continue;
    for (size_t i = 0; !found && i < entry->fallbackCount; ++i) {
      found = TTF_FontHasGlyph(entry->fallbacks[i]->font, codepoint);
    }
  }
  release(font);
  return found;
}

static void textEdited(TextView *field) { ((MvcNode *) field->delegate.data)->changed = true; }

RechigrosMvcTextResult rechigros_mvc_text_field(RechigrosMvcHost *host, const char *name,
    SDL_FRect frame, char *text, size_t capacity, float fontSize, bool decimal,
    bool focus, uint32_t color) {
  if (!host || !name || !text || !capacity) return (RechigrosMvcTextResult) {0};
  MvcNode *node = findNode(host, name, NodeTextField);
  if (!node) return (RechigrosMvcTextResult) {0};
  TextView *field = (TextView *) node->view;
  RechigrosTextField *editor = (RechigrosTextField *) field;
  useNode(host, node, frame, 0);
  host->lastGeometry = NULL;
  node->decimal = decimal;
  editor->maxBytes = capacity - 1;
  editor->decimal = decimal;
  editor->now = host->now;
  editor->clipboard = host->clipboard;
  field->delegate.didEdit = textEdited;
  bool active = $(host->controller, keyResponder) == node->view;
  if (!active && !node->changed && (!field->attributedText || !field->attributedText->chars
      || strcmp(field->attributedText->chars, text))) {
    $(field, setAttributedText, text);
  }
  if (node->fontSize != fontSize || field->text->font->pixelDensity != fontDensity(host)) {
    Font *font = resolveFont(host, fontSize);
    $(field->text, setFont, font);
    release(font);
    node->fontSize = fontSize;
  }
  if (node->color != color) {
    field->text->texture = release(field->text->texture);
    field->text->color = unpackColor(color);
    node->color = color;
  }
  if (focus && !active) {
    $(node->view, becomeKeyResponder);
    editor->anchor = 0;
    field->position = field->attributedText->length;
    active = true;
  }
  if (node->changed && field->attributedText) {
    SDL_strlcpy(text, field->attributedText->chars ? field->attributedText->chars : "", capacity);
  }
  return (RechigrosMvcTextResult) {node->changed, node->submitted, active};
}

void rechigros_mvc_text(RechigrosMvcHost *host, int layer, SDL_FPoint position,
    const char *text, float fontSize, uint32_t color, SDL_FRect clip) {
  if (!host || !text || !*text) return;
  char name[48];
  SDL_snprintf(name, sizeof(name), "text:%u", host->geometryOrdinal++);
  MvcNode *node = findNode(host, name, NodeText);
  if (!node) return;
  Text *label = (Text *) node->view;
  if (node->fontSize != fontSize || label->font->pixelDensity != fontDensity(host)) {
    Font *font = resolveFont(host, fontSize);
    $(label, setFont, font);
    release(font);
    node->fontSize = fontSize;
  }
  $(label, setText, text);
  if (node->color != color) {
    label->texture = release(label->texture);
    label->color = unpackColor(color);
    node->color = color;
  }
  SDL_Size size = $((View *) label, sizeThatFits);
  useNode(host, node, (SDL_FRect) {position.x, position.y, (float) size.w, (float) size.h}, layer);
  ((HostText *) label)->clip = clip;
  host->lastGeometry = NULL;
}

SDL_FPoint rechigros_mvc_measure_text(RechigrosMvcHost *host, const char *text, float fontSize) {
  (void) host;
  Font *font = resolveFont(host, fontSize);
  int width = 0, height = 0;
  $(font, sizeCharacters, text ? text : "", &width, &height);
  release(font);
  return (SDL_FPoint) {(float) width, (float) height};
}
size_t rechigros_mvc_vertex_count(const RechigrosMvcHost *host) {
  return host ? host->renderer->renderer.vertices->count : 0;
}
size_t rechigros_mvc_copy_vertices(const RechigrosMvcHost *host, RechigrosMvcVertex *output, size_t capacity) {
  if (!host || !output) return 0;
  const Vector *vertices = host->renderer->renderer.vertices;
  const size_t count = min(vertices->count, capacity);
  for (size_t i = 0; i < count; ++i) {
    const MVC_Vertex *v = VectorElement(vertices, MVC_Vertex, i);
    output[i] = (RechigrosMvcVertex) { .x = v->position.x, .y = v->position.y,
      .u = v->uv.x, .v = v->uv.y,
      .color = v->color.r | (uint32_t) v->color.g << 8 | (uint32_t) v->color.b << 16 | (uint32_t) v->color.a << 24 };
  }
  return count;
}
size_t rechigros_mvc_control_count(const RechigrosMvcHost *host) {
  size_t count = 0;
  if (host) for (const MvcNode *node = host->nodes; node; node = node->next) {
    if ((node->kind == NodeControl || node->kind == NodeTextField)
        && node->generation == host->generation) ++count;
  }
  return count;
}
