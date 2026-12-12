#pragma once

#include "MvcHost.h"
#include <ObjectivelyMVC/TextView.h>

typedef struct {
  String *text;
  size_t position, anchor;
} RechigrosTextSnapshot;

typedef struct {
  TextView textView;
  TextViewInterface *interface[0];
  size_t anchor;
  size_t maxBytes;
  bool decimal;
  bool selecting;
  bool wasFocused;
  RechigrosMvcClipboard clipboard;
  float scroll;
  double now;
  String *original;
  Text *preedit;
  RechigrosTextSnapshot undo[64], redo[64];
  size_t undoCount, redoCount;
} RechigrosTextField;

Class *_RechigrosTextField(void);
