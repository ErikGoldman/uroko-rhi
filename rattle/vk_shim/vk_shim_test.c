// Copies a buffer on whatever Vulkan device there is.
#include "vk_shim.h"

#include <stdio.h>
#include <string.h>

#define EXPECT(condition)                                       \
  if (!(condition)) {                                           \
    uint8_t text[512];                                          \
    size_t length = shim_message(device, text, sizeof text);    \
    printf("line %d: %s (%.*s)\n", __LINE__, #condition, (int)length, (char *)text); \
    return 1;                                                   \
  }

int main(void) {
  ShimTableSizes sizes = {1024, 256, 16};
  uint32_t status;
  uint64_t device = 0;
  ShimAdapter adapters[4];
  EXPECT(shim_adapters(adapters, 4, &status) > 0 && status == SHIM_OK);
  device = shim_open(UINT32_MAX, false, NULL, 0, &status);
  EXPECT(status == SHIM_OK);
  EXPECT(shim_make_tables(device, &sizes, true) == SHIM_OK);

  ShimBuffer from, to;
  EXPECT(shim_create_buffer(device, 16, true, &from) == SHIM_OK);
  EXPECT(shim_create_buffer(device, 16, true, &to) == SHIM_OK);
  EXPECT(from.address != 0);
  const uint8_t sent[4] = {1, 2, 3, 4};
  EXPECT(shim_write_buffer(device, from.allocation, 4, sent, sizeof sent) == SHIM_OK);

  uint64_t pool, list, timeline;
  EXPECT(shim_create_pool(device, 0, &pool) == SHIM_OK);
  EXPECT(shim_create_timeline(device, &timeline) == SHIM_OK);
  EXPECT(shim_begin_list(device, pool, 0, &list) == SHIM_OK);
  shim_copy_buffer(device, list, from.buffer, 4, to.buffer, 0, sizeof sent);
  EXPECT(shim_end_list(device, list) == SHIM_OK);
  ShimSemaphorePoint done = {{.handle = timeline}, 1, 0x10000 /* all commands */};
  EXPECT(shim_submit(device, 0, &list, 1, NULL, 0, &done, 1) == SHIM_OK);
  EXPECT(shim_wait_timeline(device, timeline, 1, 5000000000) == SHIM_OK);
  uint64_t value = 0;
  EXPECT(shim_timeline_value(device, timeline, &value) == SHIM_OK && value == 1);

  uint8_t received[4] = {0};
  EXPECT(shim_read_buffer(device, to.allocation, 0, received, sizeof received) == SHIM_OK);
  EXPECT(memcmp(sent, received, sizeof sent) == 0);

  // A frame loop resets its pools forever, so they mustn't grow.
  uint64_t again;
  EXPECT(shim_reset_pool(device, pool) == SHIM_OK);
  EXPECT(shim_begin_list(device, pool, 0, &again) == SHIM_OK);
  EXPECT(again == list);
  EXPECT(shim_end_list(device, again) == SHIM_OK);

  shim_destroy_pool(device, pool);
  shim_destroy_timeline(device, timeline);
  shim_destroy_buffer(device, from.buffer, from.allocation);
  shim_destroy_buffer(device, to.buffer, to.allocation);
  shim_close(device);
  return 0;
}
