// Windows as plain C functions. Call them all from the thread that opened the first window.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint64_t display, window;
  uint32_t width, height;
} ShimWindow;

// The window, or 0 if there is no display.
uint64_t shim_open_window(const uint8_t *title, size_t title_size, uint32_t width, uint32_t height);
void shim_close_window(uint64_t window);
// Handles what has happened to the window, and gives whether it stays open.
bool shim_poll_window(uint64_t window);
// Its names in Xlib, and its size in pixels.
void shim_describe_window(uint64_t window, ShimWindow *desc);
