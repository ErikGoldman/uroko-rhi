// Windows as plain C functions. Call them all from the thread that opened the first window.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint64_t display, window;
  uint32_t width, height;
} ShimWindow;

typedef enum {
  SHIM_KEY,     // code is GLFW's for the key, and value is a ShimPress.
  SHIM_BUTTON,  // code is the button, from 0, and value is a ShimPress.
  SHIM_TEXT,    // code is a Unicode scalar value.
  SHIM_CURSOR,  // x and y are where it is, from the top left.
  SHIM_SCROLL,  // x and y are how far.
  SHIM_FOCUS,   // value is whether the window has it now.
} ShimEventKind;

typedef enum { SHIM_RELEASED, SHIM_PRESSED, SHIM_REPEATED } ShimPress;

typedef struct {
  double x, y;
  uint32_t kind, code, value;
} ShimEvent;

// The window, or 0 if there is no display.
uint64_t shim_open_window(const uint8_t *title, size_t title_size, uint32_t width, uint32_t height);
void shim_close_window(uint64_t window);
// Handles what has happened to the window, and gives whether it stays open.
bool shim_poll_window(uint64_t window);
// Takes the oldest event that polling found, and gives whether there was one.
bool shim_next_event(uint64_t window, ShimEvent *event);
// Hides the cursor and lets it move without end, or lets it go.
void shim_capture_cursor(uint64_t window, bool captured);
// Its names in Xlib, and its size in pixels.
void shim_describe_window(uint64_t window, ShimWindow *desc);
