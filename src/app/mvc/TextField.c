#include "TextField.h"

#include <ObjectivelyMVC.h>
#include <Objectively/String.h>

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define _Class _RechigrosTextField

static const char *characters(const RechigrosTextField *self) {
  const String *text = self->textView.attributedText;
  return text && text->chars ? text->chars : "";
}
static size_t previousCharacter(const char *text, size_t position) {
  if (!position) return 0;
  --position;
  while (position && ((unsigned char) text[position] & 0xC0) == 0x80) --position;
  return position;
}
static size_t nextCharacter(const char *text, size_t position) {
  if (!text[position]) return position;
  ++position;
  while (text[position] && ((unsigned char) text[position] & 0xC0) == 0x80) ++position;
  return position;
}
static bool spaceAt(const char *text, size_t position) {
  return (unsigned char) text[position] < 128 && isspace((unsigned char) text[position]);
}
static float prefixWidth(RechigrosTextField *self, size_t position) {
  const char *text = characters(self);
  position = min(position, strlen(text));
  char *prefix = calloc(position + 1, 1);
  if (!prefix) return 0;
  memcpy(prefix, text, position);
  const SDL_Size size = $(self->textView.text, sizeText, prefix);
  free(prefix);
  return (float) size.w;
}
static void clearHistory(RechigrosTextSnapshot *history, size_t *count) {
  while (*count) release(history[--*count].text);
}
static void saveHistory(RechigrosTextField *self, RechigrosTextSnapshot *history, size_t *count) {
  if (*count == 64) {
    release(history[0].text);
    memmove(history, history + 1, 63 * sizeof(*history));
    --*count;
  }
  history[(*count)++] = (RechigrosTextSnapshot) {
    .text = (String *) $((Object *) self->textView.attributedText, copy),
    .position = self->textView.position, .anchor = self->anchor };
}
static void changed(RechigrosTextField *self) {
  TextView *text = (TextView *) self;
  text->completions = release(text->completions);
  $((View *) self, setNeedsLayout);
  if (text->delegate.didEdit) text->delegate.didEdit(text);
  $((View *) self, emitViewEvent, ViewEventChange, NULL);
}
static bool restoreHistory(RechigrosTextField *self, bool redo) {
  RechigrosTextSnapshot *source = redo ? self->redo : self->undo;
  size_t *sourceCount = redo ? &self->redoCount : &self->undoCount;
  if (!*sourceCount) return false;
  saveHistory(self, redo ? self->undo : self->redo, redo ? &self->undoCount : &self->redoCount);
  const RechigrosTextSnapshot state = source[--*sourceCount];
  $(self->textView.attributedText, setCharacters, state.text->chars ? state.text->chars : "");
  self->textView.position = state.position;
  self->anchor = state.anchor;
  release(state.text);
  changed(self);
  return true;
}
static void replaceSelection(RechigrosTextField *self, const char *value) {
  TextView *field = (TextView *) self;
  const size_t first = min(self->anchor, field->position), last = max(self->anchor, field->position);
  const size_t originalLength = field->attributedText->length;
  const size_t available = self->maxBytes - min(self->maxBytes, originalLength - (last - first));
  const size_t length = strlen(value);
  char *filtered = malloc(length + 1);
  if (!filtered) return;
  size_t used = 0;
  for (size_t position = 0; position < length;) {
    const size_t next = nextCharacter(value, position), bytes = next - position;
    const bool accepted = !self->decimal || (bytes == 1 && strchr("0123456789.+-*/", value[position]));
    if (accepted) {
      if (bytes > available - min(available, used)) break;
      memcpy(filtered + used, value + position, bytes);
      used += bytes;
    }
    position = next;
  }
  filtered[used] = 0;
  if (!used && (first == last || length)) { free(filtered); return; }
  saveHistory(self, self->undo, &self->undoCount);
  clearHistory(self->redo, &self->redoCount);
  $(field->attributedText, replaceCharactersInRange,
      (Range) {.location = (ssize_t) first, .length = last - first}, filtered);
  field->position = self->anchor = first + used;
  free(filtered);
  if (self->preedit) $(self->preedit, setText, "");
  changed(self);
}
static void copySelection(RechigrosTextField *self) {
  const size_t first = min(self->anchor, self->textView.position), last = max(self->anchor, self->textView.position);
  if (first == last) return;
  char *selected = calloc(last - first + 1, 1);
  if (!selected) return;
  memcpy(selected, characters(self) + first, last - first);
  if (self->clipboard.write) self->clipboard.write(self->clipboard.user, selected);
  else SDL_SetClipboardText(selected);
  free(selected);
}
static size_t positionAt(RechigrosTextField *self, float x) {
  const SDL_Rect frame = $((View *) self, renderFrame);
  const float target = x - frame.x + self->scroll;
  const char *text = characters(self);
  size_t position = 0;
  float previous = 0;
  while (text[position]) {
    const size_t next = nextCharacter(text, position);
    const float width = prefixWidth(self, next);
    if (target < (previous + width) * 0.5F) return position;
    previous = width;
    position = next;
  }
  return position;
}
static void dealloc(Object *object) {
  RechigrosTextField *self = (RechigrosTextField *) object;
  clearHistory(self->undo, &self->undoCount);
  clearHistory(self->redo, &self->redoCount);
  release(self->original);
  release(self->preedit);
  super(Object, object, dealloc);
}
static TextView *initWithFrame(TextView *text, const SDL_Rect *frame) {
  text = super(TextView, text, initWithFrame, frame);
  if (text) {
    text->text->plainText = true;
    ((View *) text)->clipsSubviews = true;
  }
  return text;
}
static void setAttributedText(TextView *text, const char *value) {
  RechigrosTextField *self = (RechigrosTextField *) text;
  if (strcmp(characters(self), value ? value : "")) {
    super(TextView, text, setAttributedText, value);
    self->anchor = text->position;
    clearHistory(self->undo, &self->undoCount);
    clearHistory(self->redo, &self->redoCount);
  }
}
static void layoutSubviews(View *view) {
  RechigrosTextField *self = (RechigrosTextField *) view;
  Text *text = self->textView.text;
  $(text, setText, characters(self));
  const SDL_Size natural = $(text, sizeText, *characters(self) ? characters(self) : " ");
  const float caret = prefixWidth(self, self->textView.position);
  const float width = max(1, view->frame.w - view->padding.left - view->padding.right);
  if (caret < self->scroll) self->scroll = caret;
  if (caret > self->scroll + width - 1) self->scroll = caret - width + 1;
  self->scroll = max(0.f, self->scroll);
  text->view.frame = MakeRect(view->padding.left - (int) floorf(self->scroll),
      (view->frame.h - natural.h) / 2, max(natural.w, 1), max(natural.h, 1));
  if (self->preedit && self->preedit->text && *self->preedit->text) {
    $(self->preedit, setFont, text->font);
    self->preedit->color = text->color;
    const SDL_Size size = $(self->preedit, sizeText, self->preedit->text);
    self->preedit->view.frame = MakeRect(text->view.frame.x + (int) caret, text->view.frame.y,
        max(size.w, 1), max(size.h, 1));
  }
  MVC_InvalidateRenderFrames();
}
static void render(View *view, Renderer *renderer) {
  RechigrosTextField *self = (RechigrosTextField *) view;
  if (!$((Control *) self, isFocused)) return;
  const SDL_Rect frame = $(view, renderFrame);
  $(renderer, setClippingFrame, &frame);
  const SDL_Rect textFrame = $((View *) self->textView.text, renderFrame);
  const float first = prefixWidth(self, min(self->anchor, self->textView.position));
  const float last = prefixWidth(self, max(self->anchor, self->textView.position));
  if (first != last) {
    $(renderer, drawRectFilled, &(SDL_Rect) {textFrame.x + (int) first, textFrame.y,
        (int) ceilf(last - first), textFrame.h}, &(SDL_Color) {66, 150, 250, 89});
  }
  if (((unsigned) (self->now * 2.0) & 1U) == 0) {
    const int caret = textFrame.x + (int) prefixWidth(self, self->textView.position);
    const SDL_Point line[] = {{caret, textFrame.y}, {caret, textFrame.y + textFrame.h}};
    $(renderer, drawLine, line, &Colors.White);
  }
  if (self->preedit && self->preedit->text && *self->preedit->text) {
    const SDL_Rect composing = $((View *) self->preedit, renderFrame);
    const SDL_Point line[] = {{composing.x, composing.y + composing.h - 1},
      {composing.x + composing.w, composing.y + composing.h - 1}};
    $(renderer, drawLine, line, &Colors.White);
  }
  const float cursor = prefixWidth(self, self->textView.position) - self->scroll + view->padding.left;
  SDL_SetTextInputArea(view->window, &frame, (int) clamp(cursor, 0.f, (float) frame.w));
}
static void becomeKeyResponder(View *view) {
  RechigrosTextField *self = (RechigrosTextField *) view;
  if (!$(view, isKeyResponder)) {
    self->original = release(self->original);
    self->original = (String *) $((Object *) self->textView.attributedText, copy);
  }
  super(View, view, becomeKeyResponder);
}
static void stateDidChange(Control *control) {
  RechigrosTextField *self = (RechigrosTextField *) control;
  const bool focused = $(control, isFocused);
  if (focused && !self->wasFocused) {
    self->original = release(self->original);
    self->original = (String *) $((Object *) self->textView.attributedText, copy);
  } else if (!focused) {
    self->selecting = false;
    if (self->preedit) $(self->preedit, setText, "");
  }
  self->wasFocused = focused;
  super(Control, control, stateDidChange);
}
static bool captureEvent(Control *control, const SDL_Event *event) {
  RechigrosTextField *self = (RechigrosTextField *) control;
  TextView *field = (TextView *) self;
  View *view = (View *) self;
  if (!field->isEditable) return false;
  const bool focused = $(control, isFocused);
  switch (event->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (event->button.button != SDL_BUTTON_LEFT || !$(view, didReceiveEvent, event)) break;
      $(view, becomeKeyResponder);
      field->position = positionAt(self, event->button.x);
      if (!(SDL_GetModState() & SDL_KMOD_SHIFT)) self->anchor = field->position;
      if (event->button.clicks >= 2) {
        const char *text = characters(self);
        self->anchor = field->position;
        while (self->anchor && !spaceAt(text, previousCharacter(text, self->anchor))) self->anchor = previousCharacter(text, self->anchor);
        while (text[field->position] && !spaceAt(text, field->position)) field->position = nextCharacter(text, field->position);
      }
      self->selecting = true;
      $(view, setNeedsLayout);
      return true;
    case SDL_EVENT_MOUSE_MOTION:
      if (self->selecting) {
        field->position = positionAt(self, event->motion.x);
        $(view, setNeedsLayout);
        return true;
      }
      break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (self->selecting && event->button.button == SDL_BUTTON_LEFT) {
        self->selecting = false;
        $(view, resignTouchResponder);
        return true;
      }
      break;
    case SDL_EVENT_TEXT_INPUT:
      if (!focused) break;
      replaceSelection(self, event->text.text ? event->text.text : "");
      return true;
    case SDL_EVENT_TEXT_EDITING:
      if (!focused) break;
      if (!self->preedit) {
        self->preedit = $(alloc(Text), initWithText, "", field->text->font);
        self->preedit->plainText = true;
        self->preedit->view.pointerEvents = ViewPointerEventsNone;
        $(view, addSubview, (View *) self->preedit);
      }
      $(self->preedit, setText, event->edit.text ? event->edit.text : "");
      $(view, setNeedsLayout);
      return true;
    case SDL_EVENT_KEY_DOWN: {
      if (!focused) break;
      const bool command = (event->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
      const bool shift = (event->key.mod & SDL_KMOD_SHIFT) != 0;
      const char *text = characters(self);
      const size_t length = strlen(text), position = field->position;
      if (command && event->key.key == SDLK_A) { self->anchor = 0; field->position = length; }
      else if (command && event->key.key == SDLK_C) copySelection(self);
      else if (command && event->key.key == SDLK_X) { copySelection(self); replaceSelection(self, ""); }
      else if (command && event->key.key == SDLK_V) {
        char *clipboard = self->clipboard.read ? self->clipboard.read(self->clipboard.user) : SDL_GetClipboardText();
        if (clipboard) { replaceSelection(self, clipboard); SDL_free(clipboard); }
      } else if (command && event->key.key == SDLK_Z) restoreHistory(self, shift);
      else if (command && event->key.key == SDLK_Y) restoreHistory(self, true);
      else if (event->key.key == SDLK_ESCAPE) {
        if (self->original) {
          $(field->attributedText, setCharacters, self->original->chars ? self->original->chars : "");
          field->position = self->anchor = field->attributedText->length;
          changed(self);
        }
        $(view, resignKeyResponder);
      } else if (event->key.key == SDLK_RETURN || event->key.key == SDLK_KP_ENTER) $(view, resignKeyResponder);
      else if (event->key.key == SDLK_TAB || event->key.key == SDLK_KP_TAB) { $(view, resignKeyResponder); return false; }
      else if (event->key.key == SDLK_LEFT || event->key.key == SDLK_RIGHT
          || event->key.key == SDLK_HOME || event->key.key == SDLK_END) {
        size_t next = position;
        if (event->key.key == SDLK_HOME) next = 0;
        else if (event->key.key == SDLK_END) next = length;
        else if (!shift && self->anchor != position) next = event->key.key == SDLK_LEFT
            ? min(self->anchor, position) : max(self->anchor, position);
        else if (event->key.key == SDLK_LEFT) {
          next = previousCharacter(text, position);
          if (command) {
            while (next && spaceAt(text, next)) next = previousCharacter(text, next);
            while (next && !spaceAt(text, previousCharacter(text, next))) next = previousCharacter(text, next);
          }
        } else {
          next = nextCharacter(text, position);
          if (command) {
            while (text[next] && !spaceAt(text, next)) next = nextCharacter(text, next);
            while (text[next] && spaceAt(text, next)) next = nextCharacter(text, next);
          }
        }
        field->position = next;
        if (!shift) self->anchor = next;
      } else if (event->key.key == SDLK_BACKSPACE || event->key.key == SDLK_KP_BACKSPACE || event->key.key == SDLK_DELETE) {
        if (self->anchor == position) {
          const bool back = event->key.key != SDLK_DELETE;
          self->anchor = back ? previousCharacter(text, position) : nextCharacter(text, position);
          if (command) {
            if (back) {
              while (self->anchor && spaceAt(text, self->anchor)) self->anchor = previousCharacter(text, self->anchor);
              while (self->anchor && !spaceAt(text, previousCharacter(text, self->anchor))) self->anchor = previousCharacter(text, self->anchor);
            } else {
              while (text[self->anchor] && !spaceAt(text, self->anchor)) self->anchor = nextCharacter(text, self->anchor);
              while (text[self->anchor] && spaceAt(text, self->anchor)) self->anchor = nextCharacter(text, self->anchor);
            }
          }
        }
        replaceSelection(self, "");
      } else return false;
      $(view, setNeedsLayout);
      return true;
    }
    default: break;
  }
  return super(Control, control, captureEvent, event);
}
static void initialize(Class *clazz) {
  ((ObjectInterface *) clazz->interface)->dealloc = dealloc;
  ViewInterface *view = clazz->interface;
  view->layoutSubviews = layoutSubviews;
  view->becomeKeyResponder = becomeKeyResponder;
  view->render = render;
  ((ControlInterface *) clazz->interface)->captureEvent = captureEvent;
  ((ControlInterface *) clazz->interface)->stateDidChange = stateDidChange;
  ((TextViewInterface *) clazz->interface)->initWithFrame = initWithFrame;
  ((TextViewInterface *) clazz->interface)->setAttributedText = setAttributedText;
}
Class *_RechigrosTextField(void) {
  static Class *clazz;
  static Once once;
  do_once(&once, {
    clazz = _initialize(&(ClassDef) { .name = "RechigrosTextField", .superclass = _TextView(),
      .instanceSize = sizeof(RechigrosTextField), .interfaceSize = sizeof(TextViewInterface),
      .initialize = initialize });
  });
  return clazz;
}
#undef _Class
