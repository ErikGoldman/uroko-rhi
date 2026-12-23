#include "window_shim.h"

#include <stdio.h>
#include <stdlib.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>

typedef struct {
  ShimEvent *events;
  size_t next, count, capacity;
} Queue;

static GLFWwindow *of(uint64_t window) { return (GLFWwindow *)(uintptr_t)window; }

static void push(GLFWwindow *window, ShimEvent event) {
  Queue *queue = glfwGetWindowUserPointer(window);
  if (queue->count == queue->capacity) {
    size_t capacity = queue->capacity ? queue->capacity * 2 : 64;
    ShimEvent *events = realloc(queue->events, capacity * sizeof *events);
    if (!events) abort();
    queue->events = events;
    queue->capacity = capacity;
  }
  queue->events[queue->count++] = event;
}

static uint32_t press_of(int action) {
  return action == GLFW_RELEASE ? SHIM_RELEASED : action == GLFW_PRESS ? SHIM_PRESSED : SHIM_REPEATED;
}

static void on_key(GLFWwindow *window, int key, int scancode, int action, int mods) {
  // Keys that GLFW has no code for.
  if (key == GLFW_KEY_UNKNOWN) return;
  push(window, (ShimEvent){.kind = SHIM_KEY, .code = (uint32_t)key, .value = press_of(action)});
}

static void on_button(GLFWwindow *window, int button, int action, int mods) {
  push(window, (ShimEvent){.kind = SHIM_BUTTON, .code = (uint32_t)button, .value = press_of(action)});
}

static void on_text(GLFWwindow *window, unsigned int scalar) {
  push(window, (ShimEvent){.kind = SHIM_TEXT, .code = scalar});
}

static void on_cursor(GLFWwindow *window, double x, double y) {
  push(window, (ShimEvent){.kind = SHIM_CURSOR, .x = x, .y = y});
}

static void on_scroll(GLFWwindow *window, double x, double y) {
  push(window, (ShimEvent){.kind = SHIM_SCROLL, .x = x, .y = y});
}

static void on_focus(GLFWwindow *window, int focused) {
  push(window, (ShimEvent){.kind = SHIM_FOCUS, .value = focused == GLFW_TRUE});
}

uint64_t shim_open_window(const uint8_t *title, size_t title_size, uint32_t width, uint32_t height) {
  // Initializing again does nothing.
  if (!glfwInit()) return 0;
  glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
  char text[256];
  snprintf(text, sizeof text, "%.*s", (int)(title_size < 255 ? title_size : 255), (const char *)title);
  Queue *queue = calloc(1, sizeof *queue);
  if (!queue) return 0;
  GLFWwindow *window = glfwCreateWindow((int)width, (int)height, text, NULL, NULL);
  if (!window) {
    free(queue);
    return 0;
  }
  glfwSetWindowUserPointer(window, queue);
  glfwSetKeyCallback(window, on_key);
  glfwSetMouseButtonCallback(window, on_button);
  glfwSetCharCallback(window, on_text);
  glfwSetCursorPosCallback(window, on_cursor);
  glfwSetScrollCallback(window, on_scroll);
  glfwSetWindowFocusCallback(window, on_focus);
  return (uintptr_t)window;
}

void shim_close_window(uint64_t window) {
  Queue *queue = glfwGetWindowUserPointer(of(window));
  // It may still call back while it goes away.
  glfwDestroyWindow(of(window));
  free(queue->events);
  free(queue);
}

bool shim_poll_window(uint64_t window) {
  glfwPollEvents();
  return !glfwWindowShouldClose(of(window));
}

bool shim_next_event(uint64_t window, ShimEvent *event) {
  Queue *queue = glfwGetWindowUserPointer(of(window));
  if (queue->next == queue->count) {
    queue->next = queue->count = 0;
    return false;
  }
  *event = queue->events[queue->next++];
  return true;
}

void shim_capture_cursor(uint64_t window, bool captured) {
  glfwSetInputMode(of(window), GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

void shim_describe_window(uint64_t window, ShimWindow *desc) {
  int width, height;
  glfwGetFramebufferSize(of(window), &width, &height);
  *desc = (ShimWindow){(uintptr_t)glfwGetX11Display(), glfwGetX11Window(of(window)), (uint32_t)width, (uint32_t)height};
}
