// The frame of ../src/passes.rt as an expert would write it by hand: each barrier is known in advance, nothing is
// checked, and between the start of a frame and its submission there are only Vulkan's own calls.
//
// What isn't measured, such as opening the device and making its objects, is the shim's, so that both programs draw with
// the same objects on the same device. Hence the include: the shim keeps Vulkan's handles to itself.
//
// usage: plain_vulkan TURN CAST_SHADOW PLACE SHADE COVER EXPOSE BOXES TEXTURES FRAMES PICTURE.ppm
#include "vk_shim/vk_shim.c"

#include <math.h>
#include <time.h>

enum { WIDTH = 640, HEIGHT = 360, SHADOW_SIDE = 2048, TEXTURE_SIDE = 64, TEXTURE_MIPS = 7 };
enum { FRAMES_IN_MEMORY = 3, WARM_UP = 200 };
enum { BOX_INDICES = 36, FLOOR_INDICES = 6, VERTICES = 24 };
enum { SHADOW_SAMPLER = 0, SAMPLER = 1 };

// ---- The layouts of world.slang

typedef struct {
  float position[4], normal[4], uv[4];
} Vertex;

typedef struct {
  float place[4], turn[2];
  uint32_t texture, padding;
} Instance;

typedef struct {
  float view[4][4], light[4][4], sun[4];
  uint64_t vertices, instances, textures;
  float seconds;
  uint32_t count, shadow_map, shadow_sampler, sampler, bright;
  // The tables' places of the textures, where `textures` points.
  uint32_t texture_slots[];
} Frame;

_Static_assert(offsetof(Frame, texture_slots) == 192, "world.slang has no padding");

typedef struct {
  VkCommandPool pool;
  VkCommandBuffer list;
  ShimBuffer constants;
  Frame *mapped;
} InFlight;

typedef struct {
  Device *d;
  uint32_t boxes, textures;
  ShimBuffer vertices, indices, instances, pixels;
  ShimImage shadow_map, bright, depth, output;
  VkPipeline turn, shadow, shade, expose;
  InFlight in_flight[FRAMES_IN_MEMORY];
  VkSemaphore timeline;
} World;

static void expect(bool holds, const char *what) {
  if (holds) return;
  fprintf(stderr, "failed: %s: %s\n", what, opening.latest);
  exit(1);
}

#define TRY(call) expect((call) == 0, #call)

// ---- Vectors, as ../src/math.rt has them

typedef struct {
  float x, y, z;
} Vector;

static float dot(Vector a, Vector b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static Vector cross(Vector a, Vector b) {
  return (Vector){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

static Vector normalized(Vector v) {
  float length = sqrtf(dot(v, v));
  return (Vector){v.x / length, v.y / length, v.z / length};
}

static void set_row(float row[4], Vector axis, Vector eye, float scale) {
  row[0] = axis.x * scale;
  row[1] = axis.y * scale;
  row[2] = axis.z * scale;
  row[3] = -dot(axis, eye) * scale;
}

static void perspective(float rows[4][4], Vector eye, Vector forward, float aspect, float near) {
  const float zoom = 1.5f;
  Vector right = normalized(cross(forward, (Vector){0, 1, 0})), up = cross(right, forward);
  set_row(rows[0], right, eye, zoom / aspect);
  set_row(rows[1], up, eye, -zoom);
  memcpy(rows[2], (float[4]){0, 0, 0, near}, sizeof rows[2]);
  set_row(rows[3], forward, eye, 1);
}

static void orthographic(float rows[4][4], Vector eye, Vector forward, float half) {
  Vector right = normalized(cross(forward, (Vector){0, 1, 0})), up = cross(right, forward);
  float scale = 1 / half;
  set_row(rows[0], right, eye, scale);
  set_row(rows[1], up, eye, -scale);
  set_row(rows[2], forward, eye, scale / 2);
  memcpy(rows[3], (float[4]){0, 0, 0, 1}, sizeof rows[3]);
}

// ---- What is drawn, as ../src/content.rt has it

static void fill_vertices(Vertex *to) {
  static const float faces[6][3][3] = {
      {{0, 1, 0}, {1, 0, 0}, {0, 0, 1}},  {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
      {{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},  {{0, 0, -1}, {1, 0, 0}, {0, 1, 0}}};
  for (int i = 0; i < VERTICES; i++) {
    const float(*face)[3] = faces[i / 4];
    float x = i % 2 ? 1 : -1, y = i % 4 / 2 ? 1 : -1;
    to[i] = (Vertex){.position = {[3] = 1}, .uv = {x * 0.5f + 0.5f, y * 0.5f + 0.5f}};
    for (int axis = 0; axis < 3; axis++) {
      to[i].position[axis] = face[0][axis] + face[1][axis] * x + face[2][axis] * y;
      to[i].normal[axis] = face[0][axis];
    }
  }
}

static void fill_indices(uint16_t *to) {
  static const uint16_t corners[] = {0, 1, 2, 2, 1, 3};
  for (int i = 0; i < BOX_INDICES; i++) to[i] = (uint16_t)(i / 6 * 4 + corners[i % 6]);
}

static uint32_t side_of(uint32_t count) {
  uint32_t side = 1;
  while (side * side < count) side++;
  return side;
}

static float extent(uint32_t count) { return (float)side_of(count) * 1.5f + 3; }

static void fill_instances(Instance *to, uint32_t count, uint32_t textures) {
  uint32_t side = side_of(count);
  float middle = (float)(side - 1) / 2;
  for (uint32_t i = 0; i < count; i++) {
    float x = ((float)(i % side) - middle) * 3, z = ((float)(i / side) - middle) * 3;
    to[i] = (Instance){{x, 0.8f + (float)(i * 7 % 5) * 0.4f, z, 0.7f}, {1, 0}, i % textures, 0};
  }
  float half = extent(count);
  to[count] = (Instance){.place = {0, -half, 0, half}, .turn = {1, 0}};
}

static void fill_texels(uint8_t *to, uint32_t number, uint32_t mip) {
  uint32_t side = TEXTURE_SIDE >> mip;
  uint32_t color[] = {90 + number * 37 % 160, 90 + number * 71 % 160, 90 + number * 113 % 160};
  for (uint32_t i = 0; i < side * side; i++) {
    uint32_t shade = side < 8 ? 3 : (i % side * 8 / side + i / side * 8 / side) % 2 == 0 ? 4 : 2;
    for (int channel = 0; channel < 3; channel++) *to++ = (uint8_t)(color[channel] * shade / 4);
    *to++ = 255;
  }
}

// ---- Setting up, which isn't measured

static uint64_t handle_of(const World *w) { return (uintptr_t)w->d; }

static ShimBuffer make_buffer(const World *w, uint64_t size, bool host_visible) {
  ShimBuffer made;
  TRY(shim_create_buffer(handle_of(w), size, host_visible, &made));
  return made;
}

static void *map(const World *w, ShimBuffer buffer) {
  VmaAllocationInfo info;
  vmaGetAllocationInfo(w->d->allocator, (VmaAllocation)buffer.allocation, &info);
  return info.pMappedData;
}

static ShimImage make_image(const World *w, uint32_t width, uint32_t height, uint32_t mips, VkFormat format) {
  bool is_depth = format == VK_FORMAT_D32_SFLOAT;
  ShimImageDesc desc = {
      .width = width,
      .height = height,
      .depth = 1,
      .mips = mips,
      .layers = 1,
      .samples = 1,
      .format = format,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
               (is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
      .aspect = is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
  ShimImage made;
  TRY(shim_create_image(handle_of(w), &desc, &made));
  return made;
}

typedef struct {
  uint32_t *words;
  size_t count;
} Code;

static Code read_code(const char *path) {
  FILE *file = fopen(path, "rb");
  expect(file, path);
  fseek(file, 0, SEEK_END);
  size_t size = (size_t)ftell(file);
  rewind(file);
  Code code = {malloc(size), size / 4};
  expect(fread(code.words, 1, size, file) == size, path);
  fclose(file);
  return code;
}

static VkPipeline make_graphics(const World *w, Code vertex, Code fragment, VkFormat color, ShimPipelineState state) {
  state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  state.samples = 1;
  ShimColorTarget target = {.format = color};
  uint64_t made;
  TRY(shim_create_graphics_pipeline(handle_of(w), vertex.words, vertex.count, fragment.words, fragment.count, &target,
                                    color != VK_FORMAT_UNDEFINED, &state, &made));
  return (VkPipeline)made;
}

static void make_pipelines(World *w, char **paths) {
  Code turn = read_code(paths[0]), nothing = {0};
  uint64_t made;
  TRY(shim_create_compute_pipeline(handle_of(w), turn.words, turn.count, &made));
  w->turn = (VkPipeline)made;
  ShimPipelineState biased = {.depth_format = VK_FORMAT_D32_SFLOAT,
                              .depth_compare = VK_COMPARE_OP_LESS,
                              .depth_write = 1,
                              .depth_bias = 2,
                              .slope_bias = 2};
  ShimPipelineState nearer = {
      .depth_format = VK_FORMAT_D32_SFLOAT, .depth_compare = VK_COMPARE_OP_GREATER, .depth_write = 1};
  w->shadow = make_graphics(w, read_code(paths[1]), nothing, VK_FORMAT_UNDEFINED, biased);
  w->shade = make_graphics(w, read_code(paths[2]), read_code(paths[3]), VK_FORMAT_R16G16B16A16_SFLOAT, nearer);
  w->expose = make_graphics(w, read_code(paths[4]), read_code(paths[5]), VK_FORMAT_R8G8B8A8_UNORM,
                            (ShimPipelineState){0});
}

static void make_samplers(const World *w) {
  ShimSamplerDesc shadow = {.magnify = VK_FILTER_LINEAR,
                            .minify = VK_FILTER_LINEAR,
                            .between_mips = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                            .address = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE},
                            .anisotropy = 1,
                            .compares = 1,
                            .compare = VK_COMPARE_OP_LESS_OR_EQUAL};
  ShimSamplerDesc smooth = {.magnify = VK_FILTER_LINEAR,
                            .minify = VK_FILTER_LINEAR,
                            .between_mips = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                            .anisotropy = least(8, w->d->can.max_anisotropy)};
  uint64_t unused;
  TRY(shim_create_sampler(handle_of(w), SHADOW_SAMPLER, &shadow, &unused));
  TRY(shim_create_sampler(handle_of(w), SAMPLER, &smooth, &unused));
}

static void change_layout(const World *w, uint64_t list, ShimImage image, VkImageLayout from, VkImageLayout to) {
  ShimImageBarrier barrier = {.image = {.handle = image.image, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
                              .source_stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                              .source_access = VK_ACCESS_2_MEMORY_WRITE_BIT,
                              .destination_stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                              .destination_access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                              .old_layout = from,
                              .new_layout = to,
                              .mips = TEXTURE_MIPS,
                              .layers = 1};
  shim_barriers(handle_of(w), list, NULL, 0, &barrier, 1);
}

static void upload_textures(const World *w, uint64_t list, ShimBuffer staging, uint8_t *mapped, uint64_t offset) {
  for (uint32_t number = 0; number < w->textures; number++) {
    ShimImage texture = make_image(w, TEXTURE_SIDE, TEXTURE_SIDE, TEXTURE_MIPS, VK_FORMAT_R8G8B8A8_SRGB);
    shim_write_sampled_image(handle_of(w), number, texture.view);
    change_layout(w, list, texture, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t mip = 0; mip < TEXTURE_MIPS; mip++) {
      uint32_t side = TEXTURE_SIDE >> mip;
      fill_texels(mapped + offset, number, mip);
      ShimImageCopy copy = {.buffer = {.handle = staging.buffer},
                            .image = {.handle = texture.image, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
                            .buffer_offset = offset,
                            .mip = mip,
                            .size = {side, side, 1}};
      shim_copy_buffer_to_image(handle_of(w), list, &copy);
      // Direct3D wants each copy to start at such an offset, or the driver takes a slower way.
      offset += (side * side * 4 + 511) / 512 * 512;
    }
    change_layout(w, list, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  }
}

static void upload_all(World *w) {
  uint64_t vertex_bytes = VERTICES * sizeof(Vertex), index_bytes = BOX_INDICES * sizeof(uint16_t);
  uint64_t instance_bytes = (w->boxes + 1) * sizeof(Instance);
  w->vertices = make_buffer(w, vertex_bytes, false);
  w->indices = make_buffer(w, index_bytes, false);
  w->instances = make_buffer(w, instance_bytes, false);
  uint64_t indices_at = vertex_bytes, instances_at = indices_at + index_bytes;
  uint64_t texels_at = (instances_at + instance_bytes + 511) / 512 * 512;
  ShimBuffer staging = make_buffer(w, texels_at + (uint64_t)w->textures * TEXTURE_SIDE * TEXTURE_SIDE * 8, true);
  uint8_t *mapped = map(w, staging);
  fill_vertices((Vertex *)mapped);
  fill_indices((uint16_t *)(mapped + indices_at));
  fill_instances((Instance *)(mapped + instances_at), w->boxes, w->textures);

  uint64_t pool, list;
  TRY(shim_create_pool(handle_of(w), 0, &pool));
  TRY(shim_begin_list(handle_of(w), pool, 0, &list));
  shim_copy_buffer(handle_of(w), list, staging.buffer, 0, w->vertices.buffer, 0, vertex_bytes);
  shim_copy_buffer(handle_of(w), list, staging.buffer, indices_at, w->indices.buffer, 0, index_bytes);
  shim_copy_buffer(handle_of(w), list, staging.buffer, instances_at, w->instances.buffer, 0, instance_bytes);
  upload_textures(w, list, staging, mapped, texels_at);
  TRY(shim_end_list(handle_of(w), list));
  TRY(shim_submit(handle_of(w), 0, &list, 1, NULL, 0, NULL, 0));
  TRY(shim_wait_idle(handle_of(w)));
  shim_destroy_pool(handle_of(w), pool);
  shim_destroy_buffer(handle_of(w), staging.buffer, staging.allocation);
}

static void make_in_flight(const World *w, InFlight *made) {
  Device *d = w->d;
  VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .queueFamilyIndex = d->families[0]};
  TRY(d->CreateCommandPool(d->device, &pool, NULL, &made->pool));
  VkCommandBufferAllocateInfo list = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = made->pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                      .commandBufferCount = 1};
  TRY(d->AllocateCommandBuffers(d->device, &list, &made->list));
  made->constants = make_buffer(w, sizeof(Frame) + w->textures * sizeof(uint32_t), true);
  made->mapped = map(w, made->constants);
}

static uint32_t shadow_slot(const World *w) { return w->textures; }
static uint32_t bright_slot(const World *w) { return w->textures + 1; }

static void make_world(World *w, char **shaders) {
  const char *adapter = getenv("RHI_ADAPTER");
  uint32_t status;
  uint64_t device =
      shim_open(adapter ? (uint32_t)atoi(adapter) : UINT32_MAX, getenv("RHI_VALIDATION") != NULL, NULL, 0, &status);
  expect(device, "opening a device");
  w->d = of(device);
  // As many as ../../rattle/rhi_vulkan/src/device.rt makes.
  ShimTableSizes most = w->d->can.tables;
  ShimTableSizes sizes = {least(most.sampled_images, 16384), least(most.storage_images, 16384),
                          least(most.samplers, 1024)};
  TRY(shim_make_tables(device, &sizes, false));
  make_pipelines(w, shaders);
  make_samplers(w);
  upload_all(w);
  w->shadow_map = make_image(w, SHADOW_SIDE, SHADOW_SIDE, 1, VK_FORMAT_D32_SFLOAT);
  w->bright = make_image(w, WIDTH, HEIGHT, 1, VK_FORMAT_R16G16B16A16_SFLOAT);
  w->depth = make_image(w, WIDTH, HEIGHT, 1, VK_FORMAT_D32_SFLOAT);
  w->output = make_image(w, WIDTH, HEIGHT, 1, VK_FORMAT_R8G8B8A8_UNORM);
  w->pixels = make_buffer(w, WIDTH * HEIGHT * 4, true);
  shim_write_sampled_image(device, shadow_slot(w), w->shadow_map.view);
  shim_write_sampled_image(device, bright_slot(w), w->bright.view);
  for (int i = 0; i < FRAMES_IN_MEMORY; i++) make_in_flight(w, &w->in_flight[i]);
  uint64_t timeline;
  TRY(shim_create_timeline(device, &timeline));
  w->timeline = (VkSemaphore)timeline;
}

// ---- The frame

static void write_constants(const World *w, const InFlight *frame, float seconds) {
  Vector sun = normalized((Vector){0.5f, 0.8f, 0.3f}), from_sun = {-sun.x, -sun.y, -sun.z};
  float half = extent(w->boxes) * 1.5f;
  Frame head = {.sun = {sun.x, sun.y, sun.z},
                .vertices = w->vertices.address,
                .instances = w->instances.address,
                .textures = frame->constants.address + sizeof(Frame),
                .seconds = seconds,
                .count = w->boxes,
                .shadow_map = shadow_slot(w),
                .shadow_sampler = SHADOW_SAMPLER,
                .sampler = SAMPLER,
                .bright = bright_slot(w)};
  perspective(head.view, (Vector){0, 9, 34}, normalized((Vector){0, -0.3f, -1}), (float)WIDTH / HEIGHT, 0.1f);
  orthographic(head.light, (Vector){sun.x * half, sun.y * half, sun.z * half}, from_sun, half);
  *frame->mapped = head;
  for (uint32_t i = 0; i < w->textures; i++) frame->mapped->texture_slots[i] = i;
  vmaFlushAllocation(w->d->allocator, (VmaAllocation)frame->constants.allocation, 0, VK_WHOLE_SIZE);
}

typedef struct {
  VkPipelineStageFlags2 stages;
  VkAccessFlags2 access;
  VkImageLayout layout;
} State;

static const State NEW_AFTER_SAMPLING = {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED};
static const State NEW_AFTER_COPY = {VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED};
static const State SAMPLED = {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
static const State COLOR = {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
#define DEPTH_TESTS (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)
static const State NEW_AFTER_DEPTH = {DEPTH_TESTS, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                      VK_IMAGE_LAYOUT_UNDEFINED};
static const State DEPTH = {
    DEPTH_TESTS, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
static const State COPIED = {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};

static VkImageMemoryBarrier2 on_image(ShimImage image, VkImageAspectFlags aspect, State from, State to) {
  return (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                 .srcStageMask = from.stages,
                                 .srcAccessMask = from.access,
                                 .dstStageMask = to.stages,
                                 .dstAccessMask = to.access,
                                 .oldLayout = from.layout,
                                 .newLayout = to.layout,
                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .image = (VkImage)image.image,
                                 .subresourceRange = {aspect, 0, 1, 0, 1}};
}

static VkBufferMemoryBarrier2 on_buffer(ShimBuffer buffer, VkPipelineStageFlags2 from_stages, VkAccessFlags2 from_access,
                                        VkPipelineStageFlags2 to_stages, VkAccessFlags2 to_access) {
  return (VkBufferMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                  .srcStageMask = from_stages,
                                  .srcAccessMask = from_access,
                                  .dstStageMask = to_stages,
                                  .dstAccessMask = to_access,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .buffer = (VkBuffer)buffer.buffer,
                                  .size = VK_WHOLE_SIZE};
}

static void order(const Device *d, VkCommandBuffer list, uint32_t buffers, const VkBufferMemoryBarrier2 *buffer,
                  uint32_t images, const VkImageMemoryBarrier2 *image) {
  VkDependencyInfo info = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                           .bufferMemoryBarrierCount = buffers,
                           .pBufferMemoryBarriers = buffer,
                           .imageMemoryBarrierCount = images,
                           .pImageMemoryBarriers = image};
  d->CmdPipelineBarrier2(list, &info);
}

static VkRenderingAttachmentInfo target(ShimImage image, VkImageLayout layout, VkAttachmentLoadOp load,
                                        VkClearValue clear) {
  return (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                     .imageView = (VkImageView)image.view,
                                     .imageLayout = layout,
                                     .loadOp = load,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                     .clearValue = clear};
}

static void begin_rendering(const Device *d, VkCommandBuffer list, uint32_t width, uint32_t height,
                            const VkRenderingAttachmentInfo *color, const VkRenderingAttachmentInfo *depth) {
  VkRect2D area = {{0, 0}, {width, height}};
  VkViewport viewport = {0, 0, (float)width, (float)height, 0, 1};
  VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = area,
                          .layerCount = 1,
                          .colorAttachmentCount = color ? 1 : 0,
                          .pColorAttachments = color,
                          .pDepthAttachment = depth};
  d->CmdBeginRendering(list, &info);
  d->CmdSetViewport(list, 0, 1, &viewport);
  d->CmdSetScissor(list, 0, 1, &area);
}

// Vulkan keeps the constants from one pipeline to the next, but Mesa's CPU driver crashes if they are only set once.
static void bind(const Device *d, VkCommandBuffer list, VkPipelineBindPoint point, VkPipeline pipeline,
                 uint64_t constants) {
  d->CmdBindPipeline(list, point, pipeline);
  d->CmdPushConstants(list, d->layout, VK_SHADER_STAGE_ALL, 0, sizeof constants, &constants);
}

static void draw_world(const World *w, VkCommandBuffer list, VkPipeline pipeline, uint64_t constants) {
  const Device *d = w->d;
  bind(d, list, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline, constants);
  d->CmdBindIndexBuffer(list, (VkBuffer)w->indices.buffer, 0, VK_INDEX_TYPE_UINT16);
  for (uint32_t box = 0; box < w->boxes; box++) d->CmdDrawIndexed(list, BOX_INDICES, 1, 0, 0, box);
  d->CmdDrawIndexed(list, FLOOR_INDICES, 1, 0, 0, w->boxes);
}

static void record_frame(const World *w, VkCommandBuffer list, uint64_t constants) {
  const Device *d = w->d;
  d->CmdBindDescriptorSets(list, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, 0, 1, &d->tables, 0, NULL);
  d->CmdBindDescriptorSets(list, VK_PIPELINE_BIND_POINT_COMPUTE, d->layout, 0, 1, &d->tables, 0, NULL);

  VkImageMemoryBarrier2 fresh[] = {on_image(w->shadow_map, VK_IMAGE_ASPECT_DEPTH_BIT, NEW_AFTER_SAMPLING, DEPTH),
                                   on_image(w->bright, VK_IMAGE_ASPECT_COLOR_BIT, NEW_AFTER_SAMPLING, COLOR),
                                   on_image(w->depth, VK_IMAGE_ASPECT_DEPTH_BIT, NEW_AFTER_DEPTH, DEPTH),
                                   on_image(w->output, VK_IMAGE_ASPECT_COLOR_BIT, NEW_AFTER_COPY, COLOR)};
  VkBufferMemoryBarrier2 before_turn =
      on_buffer(w->instances, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
  order(d, list, 1, &before_turn, COUNT(fresh), fresh);
  bind(d, list, VK_PIPELINE_BIND_POINT_COMPUTE, w->turn, constants);
  d->CmdDispatch(list, w->boxes / 64 + 1, 1, 1);

  VkBufferMemoryBarrier2 turned =
      on_buffer(w->instances, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
  order(d, list, 1, &turned, 0, NULL);
  VkRenderingAttachmentInfo shadow = target(w->shadow_map, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                            VK_ATTACHMENT_LOAD_OP_CLEAR, (VkClearValue){.depthStencil = {1, 0}});
  begin_rendering(d, list, SHADOW_SIDE, SHADOW_SIDE, NULL, &shadow);
  draw_world(w, list, w->shadow, constants);
  d->CmdEndRendering(list);

  VkImageMemoryBarrier2 cast = on_image(w->shadow_map, VK_IMAGE_ASPECT_DEPTH_BIT, DEPTH, SAMPLED);
  order(d, list, 0, NULL, 1, &cast);
  VkRenderingAttachmentInfo bright =
      target(w->bright, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ATTACHMENT_LOAD_OP_CLEAR,
             (VkClearValue){.color = {{0.3f, 0.6f, 1.2f, 1}}});
  VkRenderingAttachmentInfo depth = target(w->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                           VK_ATTACHMENT_LOAD_OP_CLEAR, (VkClearValue){.depthStencil = {0, 0}});
  begin_rendering(d, list, WIDTH, HEIGHT, &bright, &depth);
  draw_world(w, list, w->shade, constants);
  d->CmdEndRendering(list);

  VkImageMemoryBarrier2 shaded = on_image(w->bright, VK_IMAGE_ASPECT_COLOR_BIT, COLOR, SAMPLED);
  order(d, list, 0, NULL, 1, &shaded);
  VkRenderingAttachmentInfo output = target(w->output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                            VK_ATTACHMENT_LOAD_OP_DONT_CARE, (VkClearValue){0});
  begin_rendering(d, list, WIDTH, HEIGHT, &output, NULL);
  bind(d, list, VK_PIPELINE_BIND_POINT_GRAPHICS, w->expose, constants);
  d->CmdDraw(list, 3, 1, 0, 0);
  d->CmdEndRendering(list);

  VkImageMemoryBarrier2 exposed = on_image(w->output, VK_IMAGE_ASPECT_COLOR_BIT, COLOR, COPIED);
  VkBufferMemoryBarrier2 before_copy =
      on_buffer(w->pixels, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT);
  order(d, list, 1, &before_copy, 1, &exposed);
  VkBufferImageCopy region = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {WIDTH, HEIGHT, 1}};
  d->CmdCopyImageToBuffer(list, (VkImage)w->output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          (VkBuffer)w->pixels.buffer, 1, &region);
  VkBufferMemoryBarrier2 copied = on_buffer(w->pixels, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
  order(d, list, 1, &copied, 0, NULL);
}

// `number` counts from 1, and is what the timeline has once the frame is done.
static void render(const World *w, uint64_t number, float seconds) {
  const Device *d = w->d;
  const InFlight *frame = &w->in_flight[number % FRAMES_IN_MEMORY];
  write_constants(w, frame, seconds);
  VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  TRY(d->BeginCommandBuffer(frame->list, &begin));
  record_frame(w, frame->list, frame->constants.address);
  TRY(d->EndCommandBuffer(frame->list));
  VkCommandBufferSubmitInfo list = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                                    .commandBuffer = frame->list};
  VkSemaphoreSubmitInfo done = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                .semaphore = w->timeline,
                                .value = number,
                                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  VkSubmitInfo2 submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                          .commandBufferInfoCount = 1,
                          .pCommandBufferInfos = &list,
                          .signalSemaphoreInfoCount = 1,
                          .pSignalSemaphoreInfos = &done};
  TRY(d->QueueSubmit2(d->queues[0], 1, &submit, VK_NULL_HANDLE));
}

static void wait_for(const World *w, uint64_t number) {
  VkSemaphoreWaitInfo wait = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                              .semaphoreCount = 1,
                              .pSemaphores = &w->timeline,
                              .pValues = &number};
  TRY(w->d->WaitSemaphores(w->d->device, &wait, UINT64_MAX));
}

// Waits for the oldest frame, and takes over its memory.
static void go_on(const World *w, uint64_t number) {
  uint64_t next = number + 1;
  if (next <= FRAMES_IN_MEMORY) return;
  wait_for(w, next - FRAMES_IN_MEMORY);
  TRY(w->d->ResetCommandPool(w->d->device, w->in_flight[next % FRAMES_IN_MEMORY].pool, 0));
}

// ---- Measuring, as ../src/bench.rt does

static uint64_t now(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (uint64_t)time.tv_sec * 1000000000 + (uint64_t)time.tv_nsec;
}

static int by_size(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static double median_us(uint64_t *times, size_t count) {
  qsort(times, count, sizeof *times, by_size);
  return (double)times[count / 2] / 1000;
}

static void save_picture(const World *w, const char *path) {
  static uint8_t pixels[WIDTH * HEIGHT * 4];
  TRY(shim_read_buffer(handle_of(w), w->pixels.allocation, 0, pixels, sizeof pixels));
  FILE *file = fopen(path, "wb");
  expect(file, path);
  fprintf(file, "P6 %d %d 255\n", WIDTH, HEIGHT);
  for (size_t i = 0; i < COUNT(pixels); i += 4) fwrite(&pixels[i], 1, 3, file);
  fclose(file);
}

int main(int count, char **arguments) {
  if (count != 11) {
    fprintf(stderr, "usage: plain_vulkan SHADERS... BOXES TEXTURES FRAMES PICTURE.ppm\n");
    return 1;
  }
  World w = {.boxes = (uint32_t)atoi(arguments[7]), .textures = (uint32_t)atoi(arguments[8])};
  size_t frames = (size_t)atoi(arguments[9]);
  expect(w.boxes && w.textures && frames, "all of the numbers are above 0");
  make_world(&w, &arguments[1]);
  uint64_t *rendering = calloc(frames, sizeof *rendering), *going_on = calloc(frames, sizeof *going_on);
  uint64_t first = now();
  for (uint64_t frame = 0; frame < WARM_UP + frames; frame++) {
    if (frame == WARM_UP) first = now();
    uint64_t started = now();
    render(&w, frame + 1, (float)frame / 60);
    uint64_t submitted = now();
    go_on(&w, frame + 1);
    if (frame < WARM_UP) continue;
    rendering[frame - WARM_UP] = submitted - started;
    going_on[frame - WARM_UP] = now() - submitted;
  }
  double whole = (double)(now() - first) / 1000 / (double)frames;
  printf("plain %.1f %.1f %.1f\n", median_us(rendering, frames), median_us(going_on, frames), whole);
  TRY(shim_wait_idle(handle_of(&w)));
  save_picture(&w, arguments[10]);
  uint64_t errors = shim_validation_errors(handle_of(&w));
  if (errors) printf("%lu validation errors, the last being: %s\n", errors, w.d->log.latest);
  // The process ends with its device.
  return errors != 0;
}
