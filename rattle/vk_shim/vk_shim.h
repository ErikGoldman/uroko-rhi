// Vulkan as plain C functions, for Rattle to import. Every pointer that Rattle passes is a reference or a slice, every
// Vulkan object is a 64-bit number, and nothing calls back.
//
// The shim is trusted, and makes no decisions: it emits the barriers and submissions that it is given.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  SHIM_OK = 0,
  SHIM_OUT_OF_MEMORY = 1,
  SHIM_DEVICE_LOST = 2,
  SHIM_TIMED_OUT = 3,
  SHIM_NO_LOADER = 4,
  SHIM_NO_DEVICE = 5,
  // The device lacks something of the hardware floor. `shim_message` names it.
  SHIM_MISSING_FEATURE = 6,
  SHIM_FAILED = 7,
  SHIM_OUT_OF_DATE = 8,
  SHIM_SURFACE_LOST = 9,
} ShimStatus;

typedef struct {
  uint32_t sampled_images;
  uint32_t storage_images;
  uint32_t samplers;
} ShimTableSizes;

// A GPU, whether or not it can be opened. `lacks` is empty if it can.
typedef struct {
  uint8_t name[256];
  uint8_t lacks[64];
  uint32_t is_discrete;
} ShimAdapter;

typedef struct {
  uint32_t max_flat_size, max_cube_size, max_volume_size, max_layers;
  uint32_t max_samples, max_anisotropy;
  uint32_t compressed_textures, async_compute, async_transfer;
  // The most that the tables can have.
  ShimTableSizes tables;
} ShimCapabilities;

typedef struct {
  uint64_t buffer;
  uint64_t allocation;
  uint64_t address;
} ShimBuffer;

typedef struct {
  uint64_t image;
  uint64_t view;
  uint64_t allocation;
} ShimImage;

typedef struct {
  // 0 for flat, 1 for a cube and 2 for a volume.
  uint32_t kind;
  uint32_t width, height, depth, mips, layers, samples;
  uint32_t format;
  uint32_t usage;
  uint32_t aspect;
} ShimImageDesc;

typedef struct {
  uint64_t handle;
  // What the caller knows it by, which nothing here reads.
  uint32_t slot;
  // An image's `VkImageAspectFlags`, or 0.
  uint32_t aspect;
} ShimObject;

typedef struct {
  ShimObject buffer;
  uint64_t source_stages, source_access, destination_stages, destination_access;
} ShimBufferBarrier;

typedef struct {
  ShimObject image;
  uint64_t source_stages, source_access, destination_stages, destination_access;
  uint32_t old_layout, new_layout;
  uint32_t first_mip, mips, first_layer, layers;
} ShimImageBarrier;

typedef struct {
  uint64_t view;
  // 0, or the view where the average of the samples goes. It has the same layout.
  uint64_t resolve;
  uint32_t layout, load, store;
  float clear[4];
  uint32_t reserved;
} ShimAttachment;

typedef struct {
  ShimObject buffer, image;
  uint64_t buffer_offset;
  uint32_t mip, layer;
  uint32_t origin[3], size[3];
} ShimImageCopy;

// The numbers are those of Vulkan's enums.
typedef struct {
  uint32_t format;
  uint32_t blends;
  uint32_t source_color, target_color, color_op;
  uint32_t source_alpha, target_alpha, alpha_op;
} ShimColorTarget;

typedef struct {
  uint32_t topology, cull, front, samples;
  // 0 for none.
  uint32_t depth_format;
  uint32_t depth_compare, depth_write;
  float depth_bias, slope_bias;
} ShimPipelineState;

typedef struct {
  uint32_t magnify, minify, between_mips;
  uint32_t address[3];
  uint32_t border;
  uint32_t anisotropy;
  uint32_t compares, compare;
} ShimSamplerDesc;

// The texture that a surface gave last. A submission waits for `acquired` before it uses the image, and the last one
// that does signals `drawn`.
typedef struct {
  uint64_t image, view;
  uint64_t acquired, drawn;
  uint32_t width, height, format;
  uint32_t reserved;
} ShimSurfaceImage;

typedef struct {
  // A timeline, or a binary semaphore, which ignores the value.
  ShimObject semaphore;
  uint64_t value, stages;
} ShimSemaphorePoint;

// Describes as many of the GPUs as there is room for, and gives how many there are.
size_t shim_adapters(ShimAdapter *all, size_t count, uint32_t *status);

// The device, or 0. `status` is a ShimStatus.
// `adapter` is its place among the GPUs, or UINT32_MAX for the first discrete one that will do, or else the first.
// `cache` is what `shim_pipeline_cache` gave in an earlier run, or empty.
uint64_t shim_open(uint32_t adapter, bool validation, const uint8_t *cache, size_t cache_size, uint32_t *status);
void shim_describe_device(uint64_t device, ShimCapabilities *can);
// The GPU that the device was opened on.
void shim_device_adapter(uint64_t device, ShimAdapter *about);
// Makes the bindless tables, once, before any list or pipeline. With `poison`, each sampled image is a bright color until
// it is written, and again after `shim_poison_sampled_image`.
uint32_t shim_make_tables(uint64_t device, const ShimTableSizes *sizes, bool poison);
void shim_close(uint64_t device);

// Copies the start of the latest message, and gives its length. `shim_open` leaves its reason under device 0.
size_t shim_message(uint64_t device, uint8_t *text, size_t size);
// How many errors validation has reported.
uint64_t shim_validation_errors(uint64_t device);

uint32_t shim_create_buffer(uint64_t device, uint64_t size, bool host_visible, ShimBuffer *made);
void shim_destroy_buffer(uint64_t device, uint64_t buffer, uint64_t allocation);
uint32_t shim_write_buffer(uint64_t device, uint64_t allocation, uint64_t offset, const uint8_t *bytes, size_t size);
uint32_t shim_read_buffer(uint64_t device, uint64_t allocation, uint64_t offset, uint8_t *bytes, size_t size);

uint32_t shim_create_image(uint64_t device, const ShimImageDesc *desc, ShimImage *made);
void shim_destroy_image(uint64_t device, uint64_t image, uint64_t view, uint64_t allocation);
// `type` is a VkImageViewType.
uint32_t shim_create_view(uint64_t device, uint64_t image, uint32_t type, uint32_t format, uint32_t aspect, uint32_t mip,
                          uint32_t layer, uint32_t layers, uint64_t *view);
void shim_destroy_view(uint64_t device, uint64_t view);
void shim_write_sampled_image(uint64_t device, uint32_t slot, uint64_t view);
void shim_poison_sampled_image(uint64_t device, uint32_t slot);
void shim_write_storage_image(uint64_t device, uint32_t slot, uint64_t view);

uint32_t shim_create_sampler(uint64_t device, uint32_t slot, const ShimSamplerDesc *desc, uint64_t *sampler);
void shim_destroy_sampler(uint64_t device, uint64_t sampler);

// `system` is 0 for no window, 1 for Xlib and 2 for Wayland.
uint32_t shim_create_surface(uint64_t device, uint32_t system, uint64_t display, uint64_t window, uint32_t width,
                             uint32_t height, uint64_t *surface);
uint32_t shim_resize_surface(uint64_t device, uint64_t surface, uint32_t width, uint32_t height);
void shim_destroy_surface(uint64_t device, uint64_t surface);
void shim_describe_surface(uint64_t surface, ShimSurfaceImage *desc);
uint32_t shim_acquire(uint64_t device, uint64_t surface, ShimSurfaceImage *given);
uint32_t shim_present(uint64_t device, uint64_t surface);

// Copies the pipeline cache if there is room, and gives its size.
size_t shim_pipeline_cache(uint64_t device, uint8_t *bytes, size_t size);

uint32_t shim_create_timeline(uint64_t device, uint64_t *timeline);
void shim_destroy_timeline(uint64_t device, uint64_t timeline);
uint32_t shim_timeline_value(uint64_t device, uint64_t timeline, uint64_t *value);
uint32_t shim_wait_timeline(uint64_t device, uint64_t timeline, uint64_t value, uint64_t timeout_ns);

uint32_t shim_create_compute_pipeline(uint64_t device, const uint32_t *code, size_t words, uint64_t *pipeline);
uint32_t shim_create_graphics_pipeline(uint64_t device, const uint32_t *vertex, size_t vertex_words,
                                       const uint32_t *fragment, size_t fragment_words,
                                       const ShimColorTarget *colors, size_t color_count,
                                       const ShimPipelineState *state, uint64_t *pipeline);
void shim_destroy_pipeline(uint64_t device, uint64_t pipeline);

// `queue` is 0 for graphics, 1 for async compute and 2 for transfer.
uint32_t shim_create_pool(uint64_t device, uint32_t queue, uint64_t *pool);
void shim_destroy_pool(uint64_t device, uint64_t pool);
uint32_t shim_reset_pool(uint64_t device, uint64_t pool);
// Gives a list that is being recorded, with the bindless tables bound.
uint32_t shim_begin_list(uint64_t device, uint64_t pool, uint32_t queue, uint64_t *list);
uint32_t shim_end_list(uint64_t device, uint64_t list);

void shim_barriers(uint64_t device, uint64_t list, const ShimBufferBarrier *buffers, size_t buffer_count,
                   const ShimImageBarrier *images, size_t image_count);
void shim_begin_rendering(uint64_t device, uint64_t list, uint32_t width, uint32_t height,
                          const ShimAttachment *colors, size_t color_count, const ShimAttachment *depth,
                          size_t depth_count);
void shim_end_rendering(uint64_t device, uint64_t list);
void shim_set_viewport(uint64_t device, uint64_t list, float left, float top, float width, float height, float near,
                       float far);
void shim_set_scissor(uint64_t device, uint64_t list, uint32_t left, uint32_t top, uint32_t width, uint32_t height);
void shim_draw(uint64_t device, uint64_t list, uint32_t first_vertex, uint32_t vertices, uint32_t first_instance,
               uint32_t instances);
void shim_draw_indexed(uint64_t device, uint64_t list, uint32_t first_index, uint32_t indices, int32_t base,
                       uint32_t first_instance, uint32_t instances);
void shim_bind_pipeline(uint64_t device, uint64_t list, bool compute, uint64_t pipeline);
void shim_bind_index_buffer(uint64_t device, uint64_t list, uint64_t buffer, uint64_t offset, bool wide);
void shim_push_constants(uint64_t device, uint64_t list, const uint8_t *bytes, size_t size);
void shim_draw_indexed_indirect_count(uint64_t device, uint64_t list, uint64_t args, uint64_t args_offset,
                                      uint64_t count, uint64_t count_offset, uint32_t max);
void shim_dispatch(uint64_t device, uint64_t list, uint32_t x, uint32_t y, uint32_t z);
void shim_dispatch_indirect(uint64_t device, uint64_t list, uint64_t args, uint64_t offset);
void shim_copy_buffer(uint64_t device, uint64_t list, uint64_t source, uint64_t source_offset, uint64_t destination,
                      uint64_t destination_offset, uint64_t size);
void shim_copy_buffer_to_image(uint64_t device, uint64_t list, const ShimImageCopy *copy);
void shim_copy_image_to_buffer(uint64_t device, uint64_t list, const ShimImageCopy *copy);

uint32_t shim_submit(uint64_t device, uint32_t queue, const uint64_t *lists, size_t list_count,
                     const ShimSemaphorePoint *waits, size_t wait_count, const ShimSemaphorePoint *signals,
                     size_t signal_count);
uint32_t shim_wait_idle(uint64_t device);

#ifdef __cplusplus
}
#endif
