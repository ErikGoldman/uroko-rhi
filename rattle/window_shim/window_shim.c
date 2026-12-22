#include "window_shim.h"

#include <stdio.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>

static GLFWwindow *of(uint64_t window) { return (GLFWwindow *)(uintptr_t)window; }

uint64_t shim_open_window(const uint8_t *title, size_t title_size, uint32_t width, uint32_t height) {
  // Initializing again does nothing.
  if (!glfwInit()) return 0;
  glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
  char text[256];
  snprintf(text, sizeof text, "%.*s", (int)(title_size < 255 ? title_size : 255), (const char *)title);
  return (uintptr_t)glfwCreateWindow((int)width, (int)height, text, NULL, NULL);
}

void shim_close_window(uint64_t window) { glfwDestroyWindow(of(window)); }

bool shim_poll_window(uint64_t window) {
  glfwPollEvents();
  return !glfwWindowShouldClose(of(window));
}

void shim_describe_window(uint64_t window, ShimWindow *desc) {
  int width, height;
  glfwGetFramebufferSize(of(window), &width, &height);
  *desc = (ShimWindow){(uintptr_t)glfwGetX11Display(), glfwGetX11Window(of(window)), (uint32_t)width, (uint32_t)height};
}
