#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_XLIB_KHR
#define VK_USE_PLATFORM_WAYLAND_KHR
#include "vk_shim.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_mem_alloc.h"

#define COUNT(list) (sizeof(list) / sizeof((list)[0]))
#define QUEUES 3
#define PUSH_CONSTANT_BYTES 128

#define INSTANCE_FUNCTIONS(X)            \
  X(DestroyInstance)                     \
  X(EnumeratePhysicalDevices)            \
  X(GetPhysicalDeviceProperties2)        \
  X(GetPhysicalDeviceFeatures2)          \
  X(GetPhysicalDeviceImageFormatProperties2) \
  X(GetPhysicalDeviceQueueFamilyProperties) \
  X(CreateDevice)                        \
  X(EnumerateDeviceExtensionProperties)  \
  X(DestroySurfaceKHR)                   \
  X(GetPhysicalDeviceSurfaceSupportKHR)  \
  X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
  X(GetPhysicalDeviceSurfaceFormatsKHR)  \
  X(GetDeviceProcAddr)

#define DEVICE_FUNCTIONS(X)       \
  X(DestroyDevice)                \
  X(GetDeviceQueue)               \
  X(DeviceWaitIdle)               \
  X(GetBufferDeviceAddress)       \
  X(CreateImageView)              \
  X(DestroyImageView)             \
  X(CreateSampler)                \
  X(DestroySampler)               \
  X(CreateDescriptorSetLayout)    \
  X(DestroyDescriptorSetLayout)   \
  X(CreateDescriptorPool)         \
  X(DestroyDescriptorPool)        \
  X(AllocateDescriptorSets)       \
  X(UpdateDescriptorSets)         \
  X(CreatePipelineLayout)         \
  X(DestroyPipelineLayout)        \
  X(CreatePipelineCache)          \
  X(DestroyPipelineCache)         \
  X(GetPipelineCacheData)         \
  X(CreateSwapchainKHR)           \
  X(DestroySwapchainKHR)          \
  X(GetSwapchainImagesKHR)        \
  X(AcquireNextImageKHR)          \
  X(QueuePresentKHR)              \
  X(CreateShaderModule)           \
  X(DestroyShaderModule)          \
  X(CreateComputePipelines)       \
  X(CreateGraphicsPipelines)      \
  X(DestroyPipeline)              \
  X(CreateSemaphore)              \
  X(DestroySemaphore)             \
  X(GetSemaphoreCounterValue)     \
  X(WaitSemaphores)               \
  X(CreateCommandPool)            \
  X(DestroyCommandPool)           \
  X(ResetCommandPool)             \
  X(AllocateCommandBuffers)       \
  X(BeginCommandBuffer)           \
  X(EndCommandBuffer)             \
  X(QueueSubmit2)                 \
  X(CmdPipelineBarrier2)          \
  X(CmdBeginRendering)            \
  X(CmdEndRendering)              \
  X(CmdSetViewport)               \
  X(CmdSetScissor)                \
  X(CmdBindPipeline)              \
  X(CmdBindDescriptorSets)        \
  X(CmdBindIndexBuffer)           \
  X(CmdPushConstants)             \
  X(CmdDraw)                      \
  X(CmdDrawIndexed)               \
  X(CmdDrawIndexedIndirectCount)  \
  X(CmdDispatch)                  \
  X(CmdDispatchIndirect)          \
  X(CmdClearColorImage)           \
  X(CmdCopyBuffer)                \
  X(CmdCopyBufferToImage)         \
  X(CmdCopyImageToBuffer)

// Messages come from the driver's threads too.
typedef struct {
  pthread_mutex_t lock;
  char latest[1024];
  uint64_t errors;
} Log;

static Log opening = {.lock = PTHREAD_MUTEX_INITIALIZER};

typedef struct {
  Log log;
  void *loader;
  VkInstance instance;
  VkDebugUtilsMessengerEXT messenger;
  VkPhysicalDevice adapter;
  VkDevice device;
  VmaAllocator allocator;
  uint32_t families[QUEUES];
  VkQueue queues[QUEUES];
  // Two of the queues may be one of Vulkan's, which takes one submission at a time.
  pthread_mutex_t submitting;
  VkDescriptorSetLayout set_layout;
  VkDescriptorPool descriptors;
  VkDescriptorSet tables;
  // An update of a set needs external synchronization, whichever of its descriptors changes.
  pthread_mutex_t updating;
  VkPipelineLayout layout;
  VkPipelineCache cache;
  bool can_present;
  ShimCapabilities can;
  // What stands in the table for a texture that isn't there, if anything does.
  ShimImage poison;
  PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
#define X(name) PFN_vk##name name;
  INSTANCE_FUNCTIONS(X)
  DEVICE_FUNCTIONS(X)
#undef X
} Device;

enum { SAMPLED_IMAGES = 0, STORAGE_IMAGES = 1, SAMPLERS = 2 };

static Device *of(uint64_t device) { return (Device *)(uintptr_t)device; }

static void record(Log *log, const char *text, bool is_error) {
  pthread_mutex_lock(&log->lock);
  snprintf(log->latest, sizeof log->latest, "%s", text);
  log->errors += is_error;
  pthread_mutex_unlock(&log->lock);
}

static uint32_t status_of(VkResult result) {
  switch (result) {
    case VK_SUCCESS: return SHIM_OK;
    case VK_TIMEOUT: return SHIM_TIMED_OUT;
    // The picture is still shown, but no longer fits the window.
    case VK_SUBOPTIMAL_KHR:
    case VK_ERROR_OUT_OF_DATE_KHR: return SHIM_OUT_OF_DATE;
    case VK_ERROR_SURFACE_LOST_KHR: return SHIM_SURFACE_LOST;
    case VK_ERROR_DEVICE_LOST: return SHIM_DEVICE_LOST;
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_OUT_OF_POOL_MEMORY: return SHIM_OUT_OF_MEMORY;
    default: return SHIM_FAILED;
  }
}

static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT types,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *data, void *log) {
  (void)types;
  record(log, data->pMessage, severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT);
  return VK_FALSE;
}

// ---- Opening a device

typedef struct {
  VkPhysicalDeviceFeatures2 base;
  VkPhysicalDeviceVulkan12Features v12;
  VkPhysicalDeviceVulkan13Features v13;
} Features;

static void link_features(Features *features) {
  features->base.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features->base.pNext = &features->v12;
  features->v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  features->v12.pNext = &features->v13;
  features->v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
}

#define HARDWARE_FLOOR(X)                                  \
  X(base.features.multiDrawIndirect)                       \
  X(base.features.shaderInt64)                             \
  X(base.features.drawIndirectFirstInstance)               \
  X(base.features.independentBlend)                        \
  X(base.features.imageCubeArray)                          \
  X(base.features.vertexPipelineStoresAndAtomics)          \
  X(base.features.fragmentStoresAndAtomics)                \
  X(base.features.shaderStorageImageReadWithoutFormat)     \
  X(base.features.shaderStorageImageWriteWithoutFormat)    \
  X(v12.scalarBlockLayout)                                 \
  X(v12.runtimeDescriptorArray)                            \
  X(v12.shaderSampledImageArrayNonUniformIndexing)         \
  X(v12.shaderStorageImageArrayNonUniformIndexing)         \
  X(v12.descriptorBindingPartiallyBound)                   \
  X(v12.descriptorBindingSampledImageUpdateAfterBind)      \
  X(v12.descriptorBindingStorageImageUpdateAfterBind)      \
  X(v12.descriptorBindingUpdateUnusedWhilePending)         \
  X(v12.timelineSemaphore)                                 \
  X(v12.bufferDeviceAddress)                               \
  X(v12.drawIndirectCount)                                 \
  X(v13.synchronization2)                                  \
  X(v13.dynamicRendering)

// The name of a feature that the device lacks, or null.
static const char *missing_feature(const Features *has) {
#define X(name) \
  if (!has->name) return #name;
  HARDWARE_FLOOR(X)
#undef X
  return NULL;
}

static void ask_for_floor(Features *wanted) {
#define X(name) wanted->name = VK_TRUE;
  HARDWARE_FLOOR(X)
#undef X
}

#define MAX_EXTENSIONS 8

static bool has_extension(const VkExtensionProperties *all, uint32_t count, const char *name) {
  for (uint32_t i = 0; i < count; i++) {
    if (!strcmp(all[i].extensionName, name)) return true;
  }
  return false;
}

// Adds those of the wanted extensions that the loader has, and gives how many `enabled` has then.
static uint32_t add_available(Device *d, const char **enabled, uint32_t enabled_count) {
  const char *wanted[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME,
                          VK_KHR_XLIB_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
  PFN_vkEnumerateInstanceExtensionProperties list = (PFN_vkEnumerateInstanceExtensionProperties)d->GetInstanceProcAddr(
      NULL, "vkEnumerateInstanceExtensionProperties");
  VkExtensionProperties all[128];
  uint32_t count = COUNT(all);
  VkResult result = list(NULL, &count, all);
  if (result != VK_SUCCESS && result != VK_INCOMPLETE) return enabled_count;
  for (uint32_t i = 0; i < COUNT(wanted); i++) {
    if (has_extension(all, count, wanted[i])) enabled[enabled_count++] = wanted[i];
  }
  return enabled_count;
}

static VkResult make_instance(Device *d, bool validation) {
  PFN_vkCreateInstance create = (PFN_vkCreateInstance)d->GetInstanceProcAddr(NULL, "vkCreateInstance");
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
  const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
  const char *extensions[MAX_EXTENSIONS] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
  uint32_t extension_count = add_available(d, extensions, validation ? 1 : 0);
  VkValidationFeatureEnableEXT checks[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
  VkValidationFeaturesEXT enabled = {.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
                                     .enabledValidationFeatureCount = COUNT(checks),
                                     .pEnabledValidationFeatures = checks};
  VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pNext = validation ? &enabled : NULL,
                               .pApplicationInfo = &app,
                               .enabledLayerCount = validation ? COUNT(layers) : 0,
                               .ppEnabledLayerNames = layers,
                               .enabledExtensionCount = extension_count,
                               .ppEnabledExtensionNames = extensions};
  VkResult result = create(&info, NULL, &d->instance);
  if (result != VK_SUCCESS) return result;
#define X(name) d->name = (PFN_vk##name)d->GetInstanceProcAddr(d->instance, "vk" #name);
  INSTANCE_FUNCTIONS(X)
#undef X
  if (!validation) return VK_SUCCESS;
  PFN_vkCreateDebugUtilsMessengerEXT listen = (PFN_vkCreateDebugUtilsMessengerEXT)d->GetInstanceProcAddr(
      d->instance, "vkCreateDebugUtilsMessengerEXT");
  VkDebugUtilsMessengerCreateInfoEXT listener = {
      .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
      .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
      .pfnUserCallback = on_message,
      .pUserData = &d->log};
  return listen(d->instance, &listener, NULL, &d->messenger);
}

#define MAX_ADAPTERS 16

static uint32_t list_adapters(Device *d, VkPhysicalDevice *adapters) {
  uint32_t count = MAX_ADAPTERS;
  VkResult result = d->EnumeratePhysicalDevices(d->instance, &count, adapters);
  return result == VK_SUCCESS || result == VK_INCOMPLETE ? count : 0;
}

static void describe_adapter(Device *d, VkPhysicalDevice adapter, ShimAdapter *about) {
  VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  d->GetPhysicalDeviceProperties2(adapter, &properties);
  *about = (ShimAdapter){.is_discrete = properties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU};
  snprintf((char *)about->name, sizeof about->name, "%s", properties.properties.deviceName);
  const char *missing = "Vulkan 1.3";
  if (properties.properties.apiVersion >= VK_API_VERSION_1_3) {
    Features has = {0};
    link_features(&has);
    d->GetPhysicalDeviceFeatures2(adapter, &has.base);
    missing = missing_feature(&has);
  }
  if (missing) snprintf((char *)about->lacks, sizeof about->lacks, "%s", missing);
}

static uint32_t choose_adapter(Device *d, uint32_t wanted) {
  VkPhysicalDevice adapters[MAX_ADAPTERS];
  uint32_t count = list_adapters(d, adapters);
  if (count == 0 || (wanted != UINT32_MAX && wanted >= count)) {
    record(&opening, "there is no such Vulkan device", true);
    return SHIM_NO_DEVICE;
  }
  for (uint32_t i = 0; i < count; i++) {
    if (wanted != UINT32_MAX && wanted != i) continue;
    ShimAdapter about;
    describe_adapter(d, adapters[i], &about);
    if (about.lacks[0]) {
      char reason[512];
      snprintf(reason, sizeof reason, "%s lacks %s", (char *)about.name, (char *)about.lacks);
      record(&opening, reason, true);
      continue;
    }
    if (!d->adapter || about.is_discrete) d->adapter = adapters[i];
    if (about.is_discrete) break;
  }
  return d->adapter ? SHIM_OK : SHIM_MISSING_FEATURE;
}

static uint32_t least(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void find_limits(Device *d, const VkPhysicalDeviceFeatures *optional) {
  VkPhysicalDeviceVulkan12Properties v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
  VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &v12};
  d->GetPhysicalDeviceProperties2(d->adapter, &properties);
  const VkPhysicalDeviceLimits *limits = &properties.properties.limits;
  VkSampleCountFlags samples = limits->framebufferColorSampleCounts & limits->framebufferDepthSampleCounts;
  d->can = (ShimCapabilities){
      .max_flat_size = limits->maxImageDimension2D,
      .max_cube_size = limits->maxImageDimensionCube,
      .max_volume_size = limits->maxImageDimension3D,
      .max_layers = limits->maxImageArrayLayers,
      .max_samples = samples & VK_SAMPLE_COUNT_8_BIT ? 8 : samples & VK_SAMPLE_COUNT_4_BIT ? 4 : 1,
      .max_anisotropy = optional->samplerAnisotropy ? (uint32_t)limits->maxSamplerAnisotropy : 1,
      .compressed_textures = optional->textureCompressionBC,
      .async_compute = d->families[1] != d->families[0],
      .async_transfer = d->families[2] != d->families[0],
      .tables = {least(v12.maxDescriptorSetUpdateAfterBindSampledImages,
                       v12.maxPerStageDescriptorUpdateAfterBindSampledImages),
                 least(v12.maxDescriptorSetUpdateAfterBindStorageImages,
                       v12.maxPerStageDescriptorUpdateAfterBindStorageImages),
                 least(v12.maxDescriptorSetUpdateAfterBindSamplers, v12.maxPerStageDescriptorUpdateAfterBindSamplers)}};
  // All of the tables together count against one more limit, of which each can always have a third.
  uint32_t share = v12.maxPerStageUpdateAfterBindResources / 3;
  d->can.tables.sampled_images = least(d->can.tables.sampled_images, share);
  d->can.tables.storage_images = least(d->can.tables.storage_images, share);
  d->can.tables.samplers = least(d->can.tables.samplers, share);
}

// The family with these flags and the fewest others, or `otherwise`.
static uint32_t find_family(const VkQueueFamilyProperties *families, uint32_t count, VkQueueFlags wanted,
                            VkQueueFlags unwanted, uint32_t otherwise) {
  for (uint32_t i = 0; i < count; i++) {
    if ((families[i].queueFlags & wanted) == wanted && !(families[i].queueFlags & unwanted)) return i;
  }
  return otherwise;
}

static bool device_has(Device *d, const char *name) {
  VkExtensionProperties all[512];
  uint32_t count = COUNT(all);
  VkResult result = d->EnumerateDeviceExtensionProperties(d->adapter, NULL, &count, all);
  return (result == VK_SUCCESS || result == VK_INCOMPLETE) && has_extension(all, count, name);
}

static uint32_t make_device(Device *d) {
  VkQueueFamilyProperties families[16];
  uint32_t count = COUNT(families);
  d->GetPhysicalDeviceQueueFamilyProperties(d->adapter, &count, families);
  uint32_t graphics = find_family(families, count, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 0, UINT32_MAX);
  if (graphics == UINT32_MAX) return SHIM_NO_DEVICE;
  d->families[0] = graphics;
  d->families[1] = find_family(families, count, VK_QUEUE_COMPUTE_BIT, VK_QUEUE_GRAPHICS_BIT, graphics);
  d->families[2] =
      find_family(families, count, VK_QUEUE_TRANSFER_BIT, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, graphics);

  float priority = 1;
  VkDeviceQueueCreateInfo queues[QUEUES];
  uint32_t distinct = 0;
  for (uint32_t i = 0; i < QUEUES; i++) {
    bool seen = false;
    for (uint32_t j = 0; j < i; j++) seen |= d->families[j] == d->families[i];
    if (seen) continue;
    queues[distinct++] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                                   .queueFamilyIndex = d->families[i],
                                                   .queueCount = 1,
                                                   .pQueuePriorities = &priority};
  }
  d->can_present = device_has(d, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  Features wanted = {0};
  link_features(&wanted);
  ask_for_floor(&wanted);
  Features has = {0};
  link_features(&has);
  d->GetPhysicalDeviceFeatures2(d->adapter, &has.base);
  wanted.base.features.samplerAnisotropy = has.base.features.samplerAnisotropy;
  wanted.base.features.textureCompressionBC = has.base.features.textureCompressionBC;
  find_limits(d, &wanted.base.features);
  const char *swapchain[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  VkDeviceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .pNext = &wanted.base,
                             .enabledExtensionCount = d->can_present ? 1 : 0,
                             .ppEnabledExtensionNames = swapchain,
                             .queueCreateInfoCount = distinct,
                             .pQueueCreateInfos = queues};
  VkResult result = d->CreateDevice(d->adapter, &info, NULL, &d->device);
  if (result != VK_SUCCESS) return status_of(result);
#define X(name) d->name = (PFN_vk##name)d->GetDeviceProcAddr(d->device, "vk" #name);
  DEVICE_FUNCTIONS(X)
#undef X
  for (uint32_t i = 0; i < QUEUES; i++) d->GetDeviceQueue(d->device, d->families[i], 0, &d->queues[i]);

  VmaVulkanFunctions functions = {.vkGetInstanceProcAddr = d->GetInstanceProcAddr,
                                  .vkGetDeviceProcAddr = d->GetDeviceProcAddr};
  VmaAllocatorCreateInfo allocator = {.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT,
                                      .physicalDevice = d->adapter,
                                      .device = d->device,
                                      .instance = d->instance,
                                      .pVulkanFunctions = &functions,
                                      .vulkanApiVersion = VK_API_VERSION_1_3};
  return status_of(vmaCreateAllocator(&allocator, &d->allocator));
}

static uint32_t make_set(Device *d, const ShimTableSizes *sizes) {
  VkDescriptorPoolSize counts[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sizes->sampled_images},
                                   {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sizes->storage_images},
                                   {VK_DESCRIPTOR_TYPE_SAMPLER, sizes->samplers}};
  VkDescriptorSetLayoutBinding bindings[COUNT(counts)];
  VkDescriptorBindingFlags flags[COUNT(counts)];
  for (uint32_t i = 0; i < COUNT(counts); i++) {
    bindings[i] = (VkDescriptorSetLayoutBinding){.binding = i,
                                                 .descriptorType = counts[i].type,
                                                 .descriptorCount = counts[i].descriptorCount,
                                                 .stageFlags = VK_SHADER_STAGE_ALL};
    flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
               VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
  }
  VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
      .bindingCount = COUNT(counts),
      .pBindingFlags = flags};
  VkDescriptorSetLayoutCreateInfo set_layout = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .pNext = &binding_flags,
      .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
      .bindingCount = COUNT(counts),
      .pBindings = bindings};
  VkResult result = d->CreateDescriptorSetLayout(d->device, &set_layout, NULL, &d->set_layout);
  if (result != VK_SUCCESS) return status_of(result);
  VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                     .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                     .maxSets = 1,
                                     .poolSizeCount = COUNT(counts),
                                     .pPoolSizes = counts};
  result = d->CreateDescriptorPool(d->device, &pool, NULL, &d->descriptors);
  if (result != VK_SUCCESS) return status_of(result);
  VkDescriptorSetAllocateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                     .descriptorPool = d->descriptors,
                                     .descriptorSetCount = 1,
                                     .pSetLayouts = &d->set_layout};
  result = d->AllocateDescriptorSets(d->device, &set, &d->tables);
  if (result != VK_SUCCESS) return status_of(result);
  VkPushConstantRange push = {.stageFlags = VK_SHADER_STAGE_ALL, .size = PUSH_CONSTANT_BYTES};
  VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pSetLayouts = &d->set_layout,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &push};
  return status_of(d->CreatePipelineLayout(d->device, &layout, NULL, &d->layout));
}

static uint32_t make_cache(Device *d, const uint8_t *bytes, size_t size) {
  VkPipelineCacheCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = size, .pInitialData = bytes};
  return status_of(d->CreatePipelineCache(d->device, &info, NULL, &d->cache));
}

// A device with no more than an instance.
static Device *begin_device(bool validation, uint32_t *status) {
  *status = SHIM_OUT_OF_MEMORY;
  Device *d = calloc(1, sizeof *d);
  if (!d) return NULL;
  pthread_mutex_init(&d->log.lock, NULL);
  pthread_mutex_init(&d->submitting, NULL);
  pthread_mutex_init(&d->updating, NULL);
  d->loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!d->loader) {
    record(&opening, dlerror(), true);
    *status = SHIM_NO_LOADER;
    return d;
  }
  d->GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(d->loader, "vkGetInstanceProcAddr");
  VkResult made = make_instance(d, validation);
  if (made == VK_ERROR_LAYER_NOT_PRESENT) record(&opening, "the validation layer isn't installed", true);
  *status = status_of(made);
  return d;
}

size_t shim_adapters(ShimAdapter *all, size_t count, uint32_t *status) {
  Device *d = begin_device(false, status);
  if (!d) return 0;
  VkPhysicalDevice adapters[MAX_ADAPTERS];
  uint32_t found = *status == SHIM_OK ? list_adapters(d, adapters) : 0;
  for (uint32_t i = 0; i < found && i < count; i++) describe_adapter(d, adapters[i], &all[i]);
  shim_close((uintptr_t)d);
  return found;
}

uint64_t shim_open(uint32_t adapter, bool validation, const uint8_t *cache, size_t cache_size, uint32_t *status) {
  Device *d = begin_device(validation, status);
  if (!d) return 0;
  if (*status == SHIM_OK) *status = choose_adapter(d, adapter);
  if (*status == SHIM_OK) *status = make_device(d);
  if (*status == SHIM_OK) *status = make_cache(d, cache, cache_size);
  if (*status == SHIM_OK) return (uintptr_t)d;
  shim_close((uintptr_t)d);
  return 0;
}

void shim_describe_device(uint64_t device, ShimCapabilities *can) { *can = of(device)->can; }

void shim_device_adapter(uint64_t device, ShimAdapter *about) { describe_adapter(of(device), of(device)->adapter, about); }

void shim_close(uint64_t device) {
  Device *d = of(device);
  if (d->device) {
    d->DeviceWaitIdle(d->device);
    if (d->poison.image) shim_destroy_image(device, d->poison.image, d->poison.view, d->poison.allocation);
    d->DestroyPipelineLayout(d->device, d->layout, NULL);
    d->DestroyDescriptorPool(d->device, d->descriptors, NULL);
    d->DestroyDescriptorSetLayout(d->device, d->set_layout, NULL);
    d->DestroyPipelineCache(d->device, d->cache, NULL);
    if (d->allocator) vmaDestroyAllocator(d->allocator);
    d->DestroyDevice(d->device, NULL);
  }
  if (d->messenger) {
    PFN_vkDestroyDebugUtilsMessengerEXT stop = (PFN_vkDestroyDebugUtilsMessengerEXT)d->GetInstanceProcAddr(
        d->instance, "vkDestroyDebugUtilsMessengerEXT");
    stop(d->instance, d->messenger, NULL);
  }
  if (d->instance) d->DestroyInstance(d->instance, NULL);
  if (d->loader) dlclose(d->loader);
  free(d);
}

size_t shim_message(uint64_t device, uint8_t *text, size_t size) {
  Log *log = device ? &of(device)->log : &opening;
  pthread_mutex_lock(&log->lock);
  size_t length = strlen(log->latest);
  if (length > size) length = size;
  memcpy(text, log->latest, length);
  pthread_mutex_unlock(&log->lock);
  return length;
}

uint64_t shim_validation_errors(uint64_t device) {
  Log *log = &of(device)->log;
  pthread_mutex_lock(&log->lock);
  uint64_t errors = log->errors;
  pthread_mutex_unlock(&log->lock);
  return errors;
}

// ---- Resources

// Resources are shared between the queues' families, so that none has to be handed over.
static uint32_t sharing_families(const Device *d, uint32_t *families) {
  uint32_t count = 0;
  for (uint32_t i = 0; i < QUEUES; i++) {
    bool seen = false;
    for (uint32_t j = 0; j < count; j++) seen |= families[j] == d->families[i];
    if (!seen) families[count++] = d->families[i];
  }
  return count;
}

uint32_t shim_create_buffer(uint64_t device, uint64_t size, bool host_visible, ShimBuffer *made) {
  Device *d = of(device);
  uint32_t families[QUEUES];
  uint32_t count = sharing_families(d, families);
  VkBufferCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = count > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
      .queueFamilyIndexCount = count,
      .pQueueFamilyIndices = families};
  VmaAllocationCreateInfo place = {.usage = VMA_MEMORY_USAGE_AUTO};
  if (host_visible) {
    place.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  }
  VkBuffer buffer;
  VmaAllocation allocation;
  VkResult result = vmaCreateBuffer(d->allocator, &info, &place, &buffer, &allocation, NULL);
  if (result != VK_SUCCESS) return status_of(result);
  VkBufferDeviceAddressInfo address = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
  *made = (ShimBuffer){(uint64_t)buffer, (uint64_t)allocation, d->GetBufferDeviceAddress(d->device, &address)};
  return SHIM_OK;
}

void shim_destroy_buffer(uint64_t device, uint64_t buffer, uint64_t allocation) {
  vmaDestroyBuffer(of(device)->allocator, (VkBuffer)buffer, (VmaAllocation)allocation);
}

uint32_t shim_write_buffer(uint64_t device, uint64_t allocation, uint64_t offset, const uint8_t *bytes, size_t size) {
  if (size == 0) return SHIM_OK;
  return status_of(
      vmaCopyMemoryToAllocation(of(device)->allocator, bytes, (VmaAllocation)allocation, offset, size));
}

uint32_t shim_read_buffer(uint64_t device, uint64_t allocation, uint64_t offset, uint8_t *bytes, size_t size) {
  if (size == 0) return SHIM_OK;
  return status_of(
      vmaCopyAllocationToMemory(of(device)->allocator, (VmaAllocation)allocation, offset, bytes, size));
}

static VkResult make_view(Device *d, VkImage image, VkImageViewType type, uint32_t format, VkImageSubresourceRange range,
                          uint64_t *view) {
  VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = image,
                                .viewType = type,
                                .format = format,
                                .subresourceRange = range};
  VkImageView made;
  VkResult result = d->CreateImageView(d->device, &info, NULL, &made);
  if (result == VK_SUCCESS) *view = (uint64_t)made;
  return result;
}

// How shaders see all of an image.
static VkImageViewType whole_view(const ShimImageDesc *desc) {
  if (desc->kind == 2) return VK_IMAGE_VIEW_TYPE_3D;
  if (desc->kind == 1) return desc->layers > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
  return desc->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
}

static bool can_make(Device *d, const VkImageCreateInfo *image) {
  VkPhysicalDeviceImageFormatInfo2 info = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                           .format = image->format,
                                           .type = image->imageType,
                                           .tiling = image->tiling,
                                           .usage = image->usage,
                                           .flags = image->flags};
  VkImageFormatProperties2 can = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
  if (d->GetPhysicalDeviceImageFormatProperties2(d->adapter, &info, &can) != VK_SUCCESS) return false;
  const VkImageFormatProperties *most = &can.imageFormatProperties;
  return image->extent.width <= most->maxExtent.width && image->extent.height <= most->maxExtent.height &&
         image->extent.depth <= most->maxExtent.depth && image->mipLevels <= most->maxMipLevels &&
         image->arrayLayers <= most->maxArrayLayers && (image->samples & most->sampleCounts);
}

uint32_t shim_create_image(uint64_t device, const ShimImageDesc *desc, ShimImage *made) {
  Device *d = of(device);
  uint32_t families[QUEUES];
  uint32_t count = sharing_families(d, families);
  VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .flags = desc->kind == 1 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = desc->kind == 2 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                            .format = desc->format,
                            .extent = {desc->width, desc->height, desc->depth},
                            .mipLevels = desc->mips,
                            .arrayLayers = desc->layers,
                            .samples = (VkSampleCountFlagBits)desc->samples,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = desc->usage,
                            .sharingMode = count > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
                            .queueFamilyIndexCount = count,
                            .pQueueFamilyIndices = families};
  if (!can_make(d, &info)) return SHIM_FAILED;
  VmaAllocationCreateInfo place = {.usage = VMA_MEMORY_USAGE_AUTO};
  VkImage image;
  VmaAllocation allocation;
  VkResult result = vmaCreateImage(d->allocator, &info, &place, &image, &allocation, NULL);
  if (result != VK_SUCCESS) return status_of(result);
  VkImageSubresourceRange all = {desc->aspect, 0, desc->mips, 0, desc->layers};
  uint64_t view;
  result = make_view(d, image, whole_view(desc), desc->format, all, &view);
  if (result != VK_SUCCESS) {
    vmaDestroyImage(d->allocator, image, allocation);
    return status_of(result);
  }
  *made = (ShimImage){(uint64_t)image, view, (uint64_t)allocation};
  return SHIM_OK;
}

void shim_destroy_image(uint64_t device, uint64_t image, uint64_t view, uint64_t allocation) {
  Device *d = of(device);
  d->DestroyImageView(d->device, (VkImageView)view, NULL);
  vmaDestroyImage(d->allocator, (VkImage)image, (VmaAllocation)allocation);
}

uint32_t shim_create_view(uint64_t device, uint64_t image, uint32_t type, uint32_t format, uint32_t aspect, uint32_t mip,
                          uint32_t layer, uint32_t layers, uint64_t *view) {
  return status_of(make_view(of(device), (VkImage)image, (VkImageViewType)type, format,
                             (VkImageSubresourceRange){aspect, mip, 1, layer, layers}, view));
}

void shim_destroy_view(uint64_t device, uint64_t view) {
  of(device)->DestroyImageView(of(device)->device, (VkImageView)view, NULL);
}

static void write_image(Device *d, uint32_t binding, VkDescriptorType type, uint32_t slot, VkDescriptorImageInfo info) {
  VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = d->tables,
                                .dstBinding = binding,
                                .dstArrayElement = slot,
                                .descriptorCount = 1,
                                .descriptorType = type,
                                .pImageInfo = &info};
  pthread_mutex_lock(&d->updating);
  d->UpdateDescriptorSets(d->device, 1, &write, 0, NULL);
  pthread_mutex_unlock(&d->updating);
}

void shim_write_sampled_image(uint64_t device, uint32_t slot, uint64_t view) {
  write_image(of(device), SAMPLED_IMAGES, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slot,
              (VkDescriptorImageInfo){.imageView = (VkImageView)view,
                                      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
}

void shim_poison_sampled_image(uint64_t device, uint32_t slot) {
  if (of(device)->poison.view) shim_write_sampled_image(device, slot, of(device)->poison.view);
}

void shim_write_storage_image(uint64_t device, uint32_t slot, uint64_t view) {
  write_image(of(device), STORAGE_IMAGES, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slot,
              (VkDescriptorImageInfo){.imageView = (VkImageView)view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL});
}

// ---- Samplers

uint32_t shim_create_sampler(uint64_t device, uint32_t slot, const ShimSamplerDesc *desc, uint64_t *sampler) {
  Device *d = of(device);
  VkSamplerCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                              .magFilter = (VkFilter)desc->magnify,
                              .minFilter = (VkFilter)desc->minify,
                              .mipmapMode = (VkSamplerMipmapMode)desc->between_mips,
                              .addressModeU = (VkSamplerAddressMode)desc->address[0],
                              .addressModeV = (VkSamplerAddressMode)desc->address[1],
                              .addressModeW = (VkSamplerAddressMode)desc->address[2],
                              .anisotropyEnable = desc->anisotropy > 1,
                              .maxAnisotropy = (float)desc->anisotropy,
                              .compareEnable = desc->compares,
                              .compareOp = (VkCompareOp)desc->compare,
                              .borderColor = (VkBorderColor)desc->border,
                              .maxLod = VK_LOD_CLAMP_NONE};
  VkSampler made;
  VkResult result = d->CreateSampler(d->device, &info, NULL, &made);
  if (result != VK_SUCCESS) return status_of(result);
  write_image(d, SAMPLERS, VK_DESCRIPTOR_TYPE_SAMPLER, slot, (VkDescriptorImageInfo){.sampler = made});
  *sampler = (uint64_t)made;
  return SHIM_OK;
}

void shim_destroy_sampler(uint64_t device, uint64_t sampler) {
  of(device)->DestroySampler(of(device)->device, (VkSampler)sampler, NULL);
}

size_t shim_pipeline_cache(uint64_t device, uint8_t *bytes, size_t size) {
  Device *d = of(device);
  size_t needed = 0;
  if (d->GetPipelineCacheData(d->device, d->cache, &needed, NULL) != VK_SUCCESS) return 0;
  // Another thread may add to the cache in between. Then this gives a part, which is still valid.
  if (needed > size) return needed;
  VkResult result = d->GetPipelineCacheData(d->device, d->cache, &size, bytes);
  return result == VK_SUCCESS || result == VK_INCOMPLETE ? size : 0;
}

// ---- Surfaces

#define MAX_IMAGES 8

typedef struct {
  VkSurfaceKHR surface;
  VkSwapchainKHR swapchain;
  VkFormat format;
  VkExtent2D extent;
  uint32_t count, current;
  VkImage images[MAX_IMAGES];
  VkImageView views[MAX_IMAGES];
  // The semaphore that each image was acquired with. An image comes back only once its last use is over, so then its
  // semaphore is free, and becomes the spare.
  VkSemaphore acquired[MAX_IMAGES];
  VkSemaphore spare;
  VkSemaphore drawn[MAX_IMAGES];
} Surface;

static Surface *surface_of(uint64_t surface) { return (Surface *)(uintptr_t)surface; }

static VkResult make_native_surface(Device *d, uint32_t system, uint64_t display, uint64_t window,
                                    VkSurfaceKHR *made) {
  if (system == 1) {
    PFN_vkCreateXlibSurfaceKHR create =
        (PFN_vkCreateXlibSurfaceKHR)d->GetInstanceProcAddr(d->instance, "vkCreateXlibSurfaceKHR");
    VkXlibSurfaceCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR,
                                       .dpy = (Display *)(uintptr_t)display,
                                       .window = (Window)window};
    return create ? create(d->instance, &info, NULL, made) : VK_ERROR_EXTENSION_NOT_PRESENT;
  }
  if (system == 2) {
    PFN_vkCreateWaylandSurfaceKHR create =
        (PFN_vkCreateWaylandSurfaceKHR)d->GetInstanceProcAddr(d->instance, "vkCreateWaylandSurfaceKHR");
    VkWaylandSurfaceCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
                                          .display = (struct wl_display *)(uintptr_t)display,
                                          .surface = (struct wl_surface *)(uintptr_t)window};
    return create ? create(d->instance, &info, NULL, made) : VK_ERROR_EXTENSION_NOT_PRESENT;
  }
  PFN_vkCreateHeadlessSurfaceEXT create =
      (PFN_vkCreateHeadlessSurfaceEXT)d->GetInstanceProcAddr(d->instance, "vkCreateHeadlessSurfaceEXT");
  VkHeadlessSurfaceCreateInfoEXT info = {.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
  return create ? create(d->instance, &info, NULL, made) : VK_ERROR_EXTENSION_NOT_PRESENT;
}

// The formats that the RHI has a name for.
static VkFormat choose_format(Device *d, VkSurfaceKHR surface) {
  VkSurfaceFormatKHR all[64];
  uint32_t count = COUNT(all);
  VkResult result = d->GetPhysicalDeviceSurfaceFormatsKHR(d->adapter, surface, &count, all);
  if (result != VK_SUCCESS && result != VK_INCOMPLETE) return VK_FORMAT_UNDEFINED;
  for (uint32_t i = 0; i < count; i++) {
    if (all[i].format == VK_FORMAT_B8G8R8A8_UNORM || all[i].format == VK_FORMAT_R8G8B8A8_UNORM) return all[i].format;
  }
  return VK_FORMAT_UNDEFINED;
}

static uint32_t clamp(uint32_t value, uint32_t low, uint32_t high) {
  return value < low ? low : value > high ? high : value;
}

static void drop_views(Device *d, Surface *s) {
  for (uint32_t i = 0; i < s->count; i++) d->DestroyImageView(d->device, s->views[i], NULL);
  s->count = 0;
}

uint32_t shim_resize_surface(uint64_t device, uint64_t surface, uint32_t width, uint32_t height) {
  Device *d = of(device);
  Surface *s = surface_of(surface);
  VkSurfaceCapabilitiesKHR can;
  VkResult result = d->GetPhysicalDeviceSurfaceCapabilitiesKHR(d->adapter, s->surface, &can);
  if (result != VK_SUCCESS) return status_of(result);
  VkExtent2D extent = can.currentExtent;
  if (extent.width == UINT32_MAX) {
    extent.width = clamp(width, can.minImageExtent.width, can.maxImageExtent.width);
    extent.height = clamp(height, can.minImageExtent.height, can.maxImageExtent.height);
  }
  // A window that is hidden has no size, and can't have a swapchain until it is shown.
  if (extent.width == 0 || extent.height == 0) return SHIM_OUT_OF_DATE;
  uint32_t wanted = can.minImageCount + 1;
  if (can.maxImageCount && wanted > can.maxImageCount) wanted = can.maxImageCount;
  VkSwapchainCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .surface = s->surface,
      .minImageCount = wanted,
      .imageFormat = s->format,
      .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .imageExtent = extent,
      .imageArrayLayers = 1,
      .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .preTransform = can.currentTransform,
      .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
      .presentMode = VK_PRESENT_MODE_FIFO_KHR,
      .clipped = VK_TRUE,
      .oldSwapchain = s->swapchain};
  VkSwapchainKHR made;
  result = d->CreateSwapchainKHR(d->device, &info, NULL, &made);
  if (result != VK_SUCCESS) return status_of(result);
  // The caller has waited for the GPU, but not for the last presentation, which only the queue's idleness ends.
  shim_wait_idle(device);
  drop_views(d, s);
  d->DestroySwapchainKHR(d->device, s->swapchain, NULL);
  s->swapchain = made;
  s->extent = extent;
  uint32_t count = COUNT(s->images);
  result = d->GetSwapchainImagesKHR(d->device, made, &count, s->images);
  if (result != VK_SUCCESS) return result == VK_INCOMPLETE ? SHIM_FAILED : status_of(result);
  for (; s->count < count; s->count++) {
    uint64_t view;
    result = make_view(d, s->images[s->count], VK_IMAGE_VIEW_TYPE_2D, s->format,
                       (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, &view);
    if (result != VK_SUCCESS) return status_of(result);
    s->views[s->count] = (VkImageView)view;
  }
  return SHIM_OK;
}

void shim_destroy_surface(uint64_t device, uint64_t surface) {
  Device *d = of(device);
  Surface *s = surface_of(surface);
  shim_wait_idle(device);
  drop_views(d, s);
  if (s->swapchain) d->DestroySwapchainKHR(d->device, s->swapchain, NULL);
  for (uint32_t i = 0; i < MAX_IMAGES; i++) {
    d->DestroySemaphore(d->device, s->acquired[i], NULL);
    d->DestroySemaphore(d->device, s->drawn[i], NULL);
  }
  d->DestroySemaphore(d->device, s->spare, NULL);
  if (s->surface) d->DestroySurfaceKHR(d->instance, s->surface, NULL);
  free(s);
}

static VkResult make_semaphores(Device *d, Surface *s) {
  VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkResult result = d->CreateSemaphore(d->device, &info, NULL, &s->spare);
  for (uint32_t i = 0; i < MAX_IMAGES && result == VK_SUCCESS; i++) {
    result = d->CreateSemaphore(d->device, &info, NULL, &s->acquired[i]);
    if (result == VK_SUCCESS) result = d->CreateSemaphore(d->device, &info, NULL, &s->drawn[i]);
  }
  return result;
}

uint32_t shim_create_surface(uint64_t device, uint32_t system, uint64_t display, uint64_t window, uint32_t width,
                             uint32_t height, uint64_t *surface) {
  Device *d = of(device);
  if (!d->can_present) return SHIM_FAILED;
  Surface *s = calloc(1, sizeof *s);
  if (!s) return SHIM_OUT_OF_MEMORY;
  uint32_t status = status_of(make_native_surface(d, system, display, window, &s->surface));
  if (status == SHIM_OK) {
    VkBool32 supported = VK_FALSE;
    d->GetPhysicalDeviceSurfaceSupportKHR(d->adapter, d->families[0], s->surface, &supported);
    s->format = choose_format(d, s->surface);
    if (!supported || s->format == VK_FORMAT_UNDEFINED) status = SHIM_FAILED;
  }
  if (status == SHIM_OK) status = status_of(make_semaphores(d, s));
  if (status == SHIM_OK) status = shim_resize_surface(device, (uintptr_t)s, width, height);
  if (status != SHIM_OK) {
    shim_destroy_surface(device, (uintptr_t)s);
    return status;
  }
  *surface = (uintptr_t)s;
  return SHIM_OK;
}

void shim_describe_surface(uint64_t surface, ShimSurfaceImage *desc) {
  const Surface *s = surface_of(surface);
  *desc = (ShimSurfaceImage){.width = s->extent.width, .height = s->extent.height, .format = s->format};
}

uint32_t shim_acquire(uint64_t device, uint64_t surface, ShimSurfaceImage *given) {
  Device *d = of(device);
  Surface *s = surface_of(surface);
  uint32_t index;
  VkResult result = d->AcquireNextImageKHR(d->device, s->swapchain, UINT64_MAX, s->spare, VK_NULL_HANDLE, &index);
  // A suboptimal image is still given, and `shim_present` reports it again.
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return status_of(result);
  VkSemaphore used = s->spare;
  s->spare = s->acquired[index];
  s->acquired[index] = used;
  s->current = index;
  *given = (ShimSurfaceImage){.image = (uint64_t)s->images[index],
                              .view = (uint64_t)s->views[index],
                              .acquired = (uint64_t)used,
                              .drawn = (uint64_t)s->drawn[index],
                              .width = s->extent.width,
                              .height = s->extent.height,
                              .format = s->format};
  return SHIM_OK;
}

uint32_t shim_present(uint64_t device, uint64_t surface) {
  Device *d = of(device);
  Surface *s = surface_of(surface);
  VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                           .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &s->drawn[s->current],
                           .swapchainCount = 1,
                           .pSwapchains = &s->swapchain,
                           .pImageIndices = &s->current};
  pthread_mutex_lock(&d->submitting);
  VkResult result = d->QueuePresentKHR(d->queues[0], &info);
  pthread_mutex_unlock(&d->submitting);
  return status_of(result);
}

// ---- Timelines

uint32_t shim_create_timeline(uint64_t device, uint64_t *timeline) {
  Device *d = of(device);
  VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
  VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
  VkSemaphore made;
  VkResult result = d->CreateSemaphore(d->device, &info, NULL, &made);
  if (result == VK_SUCCESS) *timeline = (uint64_t)made;
  return status_of(result);
}

void shim_destroy_timeline(uint64_t device, uint64_t timeline) {
  of(device)->DestroySemaphore(of(device)->device, (VkSemaphore)timeline, NULL);
}

uint32_t shim_timeline_value(uint64_t device, uint64_t timeline, uint64_t *value) {
  return status_of(of(device)->GetSemaphoreCounterValue(of(device)->device, (VkSemaphore)timeline, value));
}

uint32_t shim_wait_timeline(uint64_t device, uint64_t timeline, uint64_t value, uint64_t timeout_ns) {
  VkSemaphore semaphore = (VkSemaphore)timeline;
  VkSemaphoreWaitInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                              .semaphoreCount = 1,
                              .pSemaphores = &semaphore,
                              .pValues = &value};
  return status_of(of(device)->WaitSemaphores(of(device)->device, &info, timeout_ns));
}

// ---- Pipelines

static VkResult make_module(Device *d, const uint32_t *code, size_t words, VkShaderModule *module) {
  VkShaderModuleCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = words * 4, .pCode = code};
  return d->CreateShaderModule(d->device, &info, NULL, module);
}

static VkPipelineShaderStageCreateInfo stage(VkShaderStageFlagBits which, VkShaderModule module) {
  return (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                           .stage = which,
                                           .module = module,
                                           .pName = "main"};
}

uint32_t shim_create_compute_pipeline(uint64_t device, const uint32_t *code, size_t words, uint64_t *pipeline) {
  Device *d = of(device);
  VkShaderModule module;
  VkResult result = make_module(d, code, words, &module);
  if (result != VK_SUCCESS) return status_of(result);
  VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = stage(VK_SHADER_STAGE_COMPUTE_BIT, module),
                                      .layout = d->layout};
  VkPipeline made;
  result = d->CreateComputePipelines(d->device, d->cache, 1, &info, NULL, &made);
  d->DestroyShaderModule(d->device, module, NULL);
  if (result == VK_SUCCESS) *pipeline = (uint64_t)made;
  return status_of(result);
}

#define MAX_COLORS 8

static VkPipelineColorBlendAttachmentState blend_of(const ShimColorTarget *color) {
  return (VkPipelineColorBlendAttachmentState){.blendEnable = color->blends,
                                               .srcColorBlendFactor = (VkBlendFactor)color->source_color,
                                               .dstColorBlendFactor = (VkBlendFactor)color->target_color,
                                               .colorBlendOp = (VkBlendOp)color->color_op,
                                               .srcAlphaBlendFactor = (VkBlendFactor)color->source_alpha,
                                               .dstAlphaBlendFactor = (VkBlendFactor)color->target_alpha,
                                               .alphaBlendOp = (VkBlendOp)color->alpha_op,
                                               .colorWriteMask = 0xf};
}

static VkResult make_graphics_pipeline(Device *d, VkShaderModule vertex, VkShaderModule fragment,
                                       const ShimColorTarget *colors, uint32_t color_count,
                                       const ShimPipelineState *state, VkPipeline *made) {
  VkPipelineShaderStageCreateInfo stages[] = {stage(VK_SHADER_STAGE_VERTEX_BIT, vertex),
                                              stage(VK_SHADER_STAGE_FRAGMENT_BIT, fragment)};
  VkFormat formats[MAX_COLORS];
  VkPipelineColorBlendAttachmentState blends[MAX_COLORS];
  if (color_count > MAX_COLORS) return VK_ERROR_FEATURE_NOT_PRESENT;
  for (uint32_t i = 0; i < color_count; i++) {
    formats[i] = (VkFormat)colors[i].format;
    blends[i] = blend_of(&colors[i]);
  }
  VkPipelineVertexInputStateCreateInfo no_vertices = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = (VkPrimitiveTopology)state->topology};
  VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                .viewportCount = 1,
                                                .scissorCount = 1};
  VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                   .polygonMode = VK_POLYGON_MODE_FILL,
                                                   .cullMode = (VkCullModeFlags)state->cull,
                                                   .frontFace = (VkFrontFace)state->front,
                                                   .depthBiasEnable = state->depth_bias != 0 || state->slope_bias != 0,
                                                   .depthBiasConstantFactor = state->depth_bias,
                                                   .depthBiasSlopeFactor = state->slope_bias,
                                                   .lineWidth = 1};
  VkPipelineMultisampleStateCreateInfo samples = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                  .rasterizationSamples = (VkSampleCountFlagBits)state->samples};
  VkPipelineDepthStencilStateCreateInfo depth_test = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = state->depth_format != 0,
      .depthWriteEnable = state->depth_write,
      .depthCompareOp = (VkCompareOp)state->depth_compare};
  VkPipelineColorBlendStateCreateInfo blend = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = color_count,
                                               .pAttachments = blends};
  VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                              .dynamicStateCount = COUNT(dynamic_states),
                                              .pDynamicStates = dynamic_states};
  VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                             .colorAttachmentCount = color_count,
                                             .pColorAttachmentFormats = formats,
                                             .depthAttachmentFormat = (VkFormat)state->depth_format};
  VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &rendering,
                                       .stageCount = fragment ? 2 : 1,
                                       .pStages = stages,
                                       .pVertexInputState = &no_vertices,
                                       .pInputAssemblyState = &assembly,
                                       .pViewportState = &viewport,
                                       .pRasterizationState = &raster,
                                       .pMultisampleState = &samples,
                                       .pDepthStencilState = &depth_test,
                                       .pColorBlendState = &blend,
                                       .pDynamicState = &dynamic,
                                       .layout = d->layout};
  return d->CreateGraphicsPipelines(d->device, d->cache, 1, &info, NULL, made);
}

// No fragment shader if it has no words.
uint32_t shim_create_graphics_pipeline(uint64_t device, const uint32_t *vertex, size_t vertex_words,
                                       const uint32_t *fragment, size_t fragment_words,
                                       const ShimColorTarget *colors, size_t color_count,
                                       const ShimPipelineState *state, uint64_t *pipeline) {
  Device *d = of(device);
  VkShaderModule vertex_module = VK_NULL_HANDLE, fragment_module = VK_NULL_HANDLE;
  VkPipeline made;
  VkResult result = make_module(d, vertex, vertex_words, &vertex_module);
  if (result == VK_SUCCESS && fragment_words) result = make_module(d, fragment, fragment_words, &fragment_module);
  if (result == VK_SUCCESS) {
    result = make_graphics_pipeline(d, vertex_module, fragment_module, colors, (uint32_t)color_count, state, &made);
  }
  d->DestroyShaderModule(d->device, vertex_module, NULL);
  d->DestroyShaderModule(d->device, fragment_module, NULL);
  if (result == VK_SUCCESS) *pipeline = (uint64_t)made;
  return status_of(result);
}

void shim_destroy_pipeline(uint64_t device, uint64_t pipeline) {
  of(device)->DestroyPipeline(of(device)->device, (VkPipeline)pipeline, NULL);
}

// ---- Recording

// Resetting a pool leaves its lists allocated, so they are used again.
typedef struct {
  VkCommandPool pool;
  VkCommandBuffer *lists;
  size_t begun, count, capacity;
} Pool;

static Pool *pool_of(uint64_t pool) { return (Pool *)(uintptr_t)pool; }

uint32_t shim_create_pool(uint64_t device, uint32_t queue, uint64_t *pool) {
  Device *d = of(device);
  Pool *made = calloc(1, sizeof *made);
  if (!made) return SHIM_OUT_OF_MEMORY;
  VkCommandPoolCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .queueFamilyIndex = d->families[queue]};
  VkResult result = d->CreateCommandPool(d->device, &info, NULL, &made->pool);
  if (result != VK_SUCCESS) {
    free(made);
    return status_of(result);
  }
  *pool = (uintptr_t)made;
  return SHIM_OK;
}

void shim_destroy_pool(uint64_t device, uint64_t pool) {
  Pool *p = pool_of(pool);
  of(device)->DestroyCommandPool(of(device)->device, p->pool, NULL);
  free(p->lists);
  free(p);
}

uint32_t shim_reset_pool(uint64_t device, uint64_t pool) {
  VkResult result = of(device)->ResetCommandPool(of(device)->device, pool_of(pool)->pool, 0);
  if (result == VK_SUCCESS) pool_of(pool)->begun = 0;
  return status_of(result);
}

static uint32_t add_list(Device *d, Pool *p) {
  if (p->count == p->capacity) {
    size_t capacity = p->capacity ? p->capacity * 2 : 4;
    VkCommandBuffer *lists = realloc(p->lists, capacity * sizeof *lists);
    if (!lists) return SHIM_OUT_OF_MEMORY;
    p->lists = lists;
    p->capacity = capacity;
  }
  VkCommandBufferAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = p->pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
  VkResult result = d->AllocateCommandBuffers(d->device, &allocate, &p->lists[p->count]);
  if (result == VK_SUCCESS) p->count++;
  return status_of(result);
}

static VkCommandBuffer commands(uint64_t list) { return (VkCommandBuffer)(uintptr_t)list; }

uint32_t shim_begin_list(uint64_t device, uint64_t pool, uint32_t queue, uint64_t *list) {
  Device *d = of(device);
  Pool *p = pool_of(pool);
  if (p->begun == p->count) {
    uint32_t status = add_list(d, p);
    if (status != SHIM_OK) return status;
  }
  // Even if it can't begin, it isn't given out again before the pool is reset.
  VkCommandBuffer made = p->lists[p->begun++];
  VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  VkResult result = d->BeginCommandBuffer(made, &begin);
  if (result != VK_SUCCESS) return status_of(result);
  if (queue == 0) {
    d->CmdBindDescriptorSets(made, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, 0, 1, &d->tables, 0, NULL);
  }
  if (queue <= 1) {
    d->CmdBindDescriptorSets(made, VK_PIPELINE_BIND_POINT_COMPUTE, d->layout, 0, 1, &d->tables, 0, NULL);
  }
  *list = (uintptr_t)made;
  return SHIM_OK;
}

uint32_t shim_end_list(uint64_t device, uint64_t list) {
  return status_of(of(device)->EndCommandBuffer(commands(list)));
}

#define BATCH 32

void shim_barriers(uint64_t device, uint64_t list, const ShimBufferBarrier *buffers, size_t buffer_count,
                   const ShimImageBarrier *images, size_t image_count) {
  // Barriers of one call don't order each other, so splitting a long call into batches only strengthens it.
  for (size_t b = 0, i = 0; b < buffer_count || i < image_count;) {
    VkBufferMemoryBarrier2 on_buffers[BATCH];
    VkImageMemoryBarrier2 on_images[BATCH];
    uint32_t some_buffers = 0, some_images = 0;
    for (; b < buffer_count && some_buffers < BATCH; b++) {
      const ShimBufferBarrier *from = &buffers[b];
      on_buffers[some_buffers++] = (VkBufferMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                                            .srcStageMask = from->source_stages,
                                                            .srcAccessMask = from->source_access,
                                                            .dstStageMask = from->destination_stages,
                                                            .dstAccessMask = from->destination_access,
                                                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                            .buffer = (VkBuffer)from->buffer.handle,
                                                            .size = VK_WHOLE_SIZE};
    }
    for (; i < image_count && some_images < BATCH; i++) {
      const ShimImageBarrier *from = &images[i];
      on_images[some_images++] = (VkImageMemoryBarrier2){
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = from->source_stages,
          .srcAccessMask = from->source_access,
          .dstStageMask = from->destination_stages,
          .dstAccessMask = from->destination_access,
          .oldLayout = (VkImageLayout)from->old_layout,
          .newLayout = (VkImageLayout)from->new_layout,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = (VkImage)from->image.handle,
          .subresourceRange = {from->image.aspect, from->first_mip, from->mips, from->first_layer, from->layers}};
    }
    VkDependencyInfo info = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .bufferMemoryBarrierCount = some_buffers,
                             .pBufferMemoryBarriers = on_buffers,
                             .imageMemoryBarrierCount = some_images,
                             .pImageMemoryBarriers = on_images};
    of(device)->CmdPipelineBarrier2(commands(list), &info);
  }
}

static VkRenderingAttachmentInfo attachment(const ShimAttachment *from, bool depth) {
  VkRenderingAttachmentInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = (VkImageView)from->view,
                                    .imageLayout = (VkImageLayout)from->layout,
                                    .loadOp = (VkAttachmentLoadOp)from->load,
                                    .storeOp = (VkAttachmentStoreOp)from->store};
  if (from->resolve) {
    info.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
    info.resolveImageView = (VkImageView)from->resolve;
    info.resolveImageLayout = (VkImageLayout)from->layout;
  }
  if (depth) {
    info.clearValue.depthStencil.depth = from->clear[0];
  } else {
    memcpy(info.clearValue.color.float32, from->clear, sizeof from->clear);
  }
  return info;
}

void shim_begin_rendering(uint64_t device, uint64_t list, uint32_t width, uint32_t height,
                          const ShimAttachment *colors, size_t color_count, const ShimAttachment *depth,
                          size_t depth_count) {
  Device *d = of(device);
  VkRenderingAttachmentInfo on_colors[MAX_COLORS];
  uint32_t count = least((uint32_t)color_count, MAX_COLORS);
  for (uint32_t i = 0; i < count; i++) on_colors[i] = attachment(&colors[i], false);
  VkRenderingAttachmentInfo on_depth;
  if (depth_count) on_depth = attachment(depth, true);
  VkRect2D area = {{0, 0}, {width, height}};
  VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = area,
                          .layerCount = 1,
                          .colorAttachmentCount = count,
                          .pColorAttachments = on_colors,
                          .pDepthAttachment = depth_count ? &on_depth : NULL};
  d->CmdBeginRendering(commands(list), &info);
  shim_set_viewport(device, list, 0, 0, (float)width, (float)height, 0, 1);
  shim_set_scissor(device, list, 0, 0, width, height);
}

void shim_set_viewport(uint64_t device, uint64_t list, float left, float top, float width, float height, float near,
                       float far) {
  VkViewport viewport = {left, top, width, height, near, far};
  of(device)->CmdSetViewport(commands(list), 0, 1, &viewport);
}

void shim_set_scissor(uint64_t device, uint64_t list, uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
  VkRect2D area = {{(int32_t)left, (int32_t)top}, {width, height}};
  of(device)->CmdSetScissor(commands(list), 0, 1, &area);
}

void shim_draw(uint64_t device, uint64_t list, uint32_t first_vertex, uint32_t vertices, uint32_t first_instance,
               uint32_t instances) {
  of(device)->CmdDraw(commands(list), vertices, instances, first_vertex, first_instance);
}

void shim_draw_indexed(uint64_t device, uint64_t list, uint32_t first_index, uint32_t indices, int32_t base,
                       uint32_t first_instance, uint32_t instances) {
  of(device)->CmdDrawIndexed(commands(list), indices, instances, first_index, base, first_instance);
}

void shim_end_rendering(uint64_t device, uint64_t list) { of(device)->CmdEndRendering(commands(list)); }

void shim_bind_pipeline(uint64_t device, uint64_t list, bool compute, uint64_t pipeline) {
  of(device)->CmdBindPipeline(commands(list),
                              compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
                              (VkPipeline)pipeline);
}

void shim_bind_index_buffer(uint64_t device, uint64_t list, uint64_t buffer, uint64_t offset, bool wide) {
  of(device)->CmdBindIndexBuffer(commands(list), (VkBuffer)buffer, offset,
                                 wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
}

void shim_push_constants(uint64_t device, uint64_t list, const uint8_t *bytes, size_t size) {
  if (size == 0) return;
  of(device)->CmdPushConstants(commands(list), of(device)->layout, VK_SHADER_STAGE_ALL, 0, (uint32_t)size, bytes);
}

void shim_draw_indexed_indirect_count(uint64_t device, uint64_t list, uint64_t args, uint64_t args_offset,
                                      uint64_t count, uint64_t count_offset, uint32_t max) {
  of(device)->CmdDrawIndexedIndirectCount(commands(list), (VkBuffer)args, args_offset, (VkBuffer)count, count_offset,
                                          max, sizeof(VkDrawIndexedIndirectCommand));
}

void shim_dispatch(uint64_t device, uint64_t list, uint32_t x, uint32_t y, uint32_t z) {
  of(device)->CmdDispatch(commands(list), x, y, z);
}

void shim_dispatch_indirect(uint64_t device, uint64_t list, uint64_t args, uint64_t offset) {
  of(device)->CmdDispatchIndirect(commands(list), (VkBuffer)args, offset);
}

void shim_copy_buffer(uint64_t device, uint64_t list, uint64_t source, uint64_t source_offset, uint64_t destination,
                      uint64_t destination_offset, uint64_t size) {
  VkBufferCopy region = {source_offset, destination_offset, size};
  of(device)->CmdCopyBuffer(commands(list), (VkBuffer)source, (VkBuffer)destination, 1, &region);
}

static VkBufferImageCopy image_region(const ShimImageCopy *copy) {
  return (VkBufferImageCopy){.bufferOffset = copy->buffer_offset,
                             .imageSubresource = {copy->image.aspect, copy->mip, copy->layer, 1},
                             .imageOffset = {(int32_t)copy->origin[0], (int32_t)copy->origin[1], (int32_t)copy->origin[2]},
                             .imageExtent = {copy->size[0], copy->size[1], copy->size[2]}};
}

void shim_copy_buffer_to_image(uint64_t device, uint64_t list, const ShimImageCopy *copy) {
  VkBufferImageCopy region = image_region(copy);
  of(device)->CmdCopyBufferToImage(commands(list), (VkBuffer)copy->buffer.handle, (VkImage)copy->image.handle,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void shim_copy_image_to_buffer(uint64_t device, uint64_t list, const ShimImageCopy *copy) {
  VkBufferImageCopy region = image_region(copy);
  of(device)->CmdCopyImageToBuffer(commands(list), (VkImage)copy->image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   (VkBuffer)copy->buffer.handle, 1, &region);
}

// ---- Submission

static VkSemaphoreSubmitInfo *points(const ShimSemaphorePoint *from, size_t count) {
  VkSemaphoreSubmitInfo *made = calloc(count + 1, sizeof *made);
  for (size_t i = 0; made && i < count; i++) {
    made[i] = (VkSemaphoreSubmitInfo){.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                      .semaphore = (VkSemaphore)from[i].semaphore.handle,
                                      .value = from[i].value,
                                      .stageMask = from[i].stages};
  }
  return made;
}

uint32_t shim_submit(uint64_t device, uint32_t queue, const uint64_t *lists, size_t list_count,
                     const ShimSemaphorePoint *waits, size_t wait_count, const ShimSemaphorePoint *signals,
                     size_t signal_count) {
  Device *d = of(device);
  VkCommandBufferSubmitInfo *on_lists = calloc(list_count + 1, sizeof *on_lists);
  VkSemaphoreSubmitInfo *on_waits = points(waits, wait_count);
  VkSemaphoreSubmitInfo *on_signals = points(signals, signal_count);
  uint32_t status = SHIM_OUT_OF_MEMORY;
  if (on_lists && on_waits && on_signals) {
    for (size_t i = 0; i < list_count; i++) {
      on_lists[i] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                                                .commandBuffer = commands(lists[i])};
    }
    VkSubmitInfo2 info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                          .waitSemaphoreInfoCount = (uint32_t)wait_count,
                          .pWaitSemaphoreInfos = on_waits,
                          .commandBufferInfoCount = (uint32_t)list_count,
                          .pCommandBufferInfos = on_lists,
                          .signalSemaphoreInfoCount = (uint32_t)signal_count,
                          .pSignalSemaphoreInfos = on_signals};
    pthread_mutex_lock(&d->submitting);
    status = status_of(d->QueueSubmit2(d->queues[queue], 1, &info, VK_NULL_HANDLE));
    pthread_mutex_unlock(&d->submitting);
  }
  free(on_lists);
  free(on_waits);
  free(on_signals);
  return status;
}

uint32_t shim_wait_idle(uint64_t device) {
  Device *d = of(device);
  pthread_mutex_lock(&d->submitting);
  VkResult result = d->DeviceWaitIdle(d->device);
  pthread_mutex_unlock(&d->submitting);
  return status_of(result);
}

// ---- The bindless tables

static void clear_to_poison(Device *d, VkCommandBuffer list) {
  VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageMemoryBarrier2 before = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                  .dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                  .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  .image = (VkImage)d->poison.image,
                                  .subresourceRange = all};
  VkImageMemoryBarrier2 after = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                 .srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                 .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                 .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                                 .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 .image = (VkImage)d->poison.image,
                                 .subresourceRange = all};
  VkDependencyInfo info = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1};
  VkClearColorValue magenta = {.float32 = {1, 0, 1, 1}};
  info.pImageMemoryBarriers = &before;
  d->CmdPipelineBarrier2(list, &info);
  d->CmdClearColorImage(list, (VkImage)d->poison.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &magenta, 1, &all);
  info.pImageMemoryBarriers = &after;
  d->CmdPipelineBarrier2(list, &info);
}

static uint32_t make_poison(Device *d) {
  uint64_t device = (uintptr_t)d, pool = 0, list = 0;
  ShimImageDesc desc = {.width = 1,
                        .height = 1,
                        .depth = 1,
                        .mips = 1,
                        .layers = 1,
                        .samples = 1,
                        .format = VK_FORMAT_R8G8B8A8_UNORM,
                        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
  uint32_t status = shim_create_image(device, &desc, &d->poison);
  if (status == SHIM_OK) status = shim_create_pool(device, 0, &pool);
  if (status == SHIM_OK) status = shim_begin_list(device, pool, 0, &list);
  if (status == SHIM_OK) {
    clear_to_poison(d, commands(list));
    status = shim_end_list(device, list);
  }
  if (status == SHIM_OK) status = shim_submit(device, 0, &list, 1, NULL, 0, NULL, 0);
  if (status == SHIM_OK) status = shim_wait_idle(device);
  if (pool) shim_destroy_pool(device, pool);
  return status;
}

uint32_t shim_make_tables(uint64_t device, const ShimTableSizes *sizes, bool poison) {
  Device *d = of(device);
  uint32_t status = make_set(d, sizes);
  if (status != SHIM_OK || !poison) return status;
  status = make_poison(d);
  for (uint32_t slot = 0; status == SHIM_OK && slot < sizes->sampled_images; slot++) shim_poison_sampled_image(device, slot);
  return status;
}
