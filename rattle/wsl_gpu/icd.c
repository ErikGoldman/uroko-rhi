// A driver for tests, which forwards to Mesa's dzn. That runs Vulkan on Direct3D 12, and so on the GPUs that WSL lends to
// Linux. It has all that the RHI asks of Vulkan 1.3, but says that it is 1.2, which is all that this changes.
#include <dlfcn.h>
#include <string.h>
#include <vulkan/vulkan.h>
typedef PFN_vkVoidFunction (*Get)(VkInstance, const char *);
static Get get, get_physical;
static VkResult (*negotiate)(uint32_t *);
static PFN_vkGetPhysicalDeviceProperties properties;
static PFN_vkGetPhysicalDeviceProperties2 properties2;
static void load(void) {
  if (get) return;
  void *it = dlopen("libvulkan_dzn.so", RTLD_NOW | RTLD_LOCAL);
  if (!it) return;
  negotiate = (VkResult(*)(uint32_t *))dlsym(it, "vk_icdNegotiateLoaderICDInterfaceVersion");
  get_physical = (Get)dlsym(it, "vk_icdGetPhysicalDeviceProcAddr");
  get = (Get)dlsym(it, "vk_icdGetInstanceProcAddr");
}
static VKAPI_ATTR void VKAPI_CALL say_13(VkPhysicalDevice d, VkPhysicalDeviceProperties *p) {
  properties(d, p);
  p->apiVersion = VK_MAKE_API_VERSION(0, 1, 3, VK_API_VERSION_PATCH(p->apiVersion));
}
static VKAPI_ATTR void VKAPI_CALL say_13_2(VkPhysicalDevice d, VkPhysicalDeviceProperties2 *p) {
  properties2(d, p);
  p->properties.apiVersion = VK_MAKE_API_VERSION(0, 1, 3, VK_API_VERSION_PATCH(p->properties.apiVersion));
}
static PFN_vkVoidFunction wrap(PFN_vkVoidFunction it, const char *name) {
  if (!it) return it;
  if (!strcmp(name, "vkGetPhysicalDeviceProperties")) return properties = (void *)it, (PFN_vkVoidFunction)say_13;
  if (!strcmp(name, "vkGetPhysicalDeviceProperties2") || !strcmp(name, "vkGetPhysicalDeviceProperties2KHR"))
    return properties2 = (void *)it, (PFN_vkVoidFunction)say_13_2;
  return it;
}
__attribute__((visibility("default"))) VkResult vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *v) { load(); return negotiate ? negotiate(v) : VK_ERROR_INCOMPATIBLE_DRIVER; }
__attribute__((visibility("default"))) PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance i, const char *n) { load(); return get ? wrap(get(i, n), n) : 0; }
__attribute__((visibility("default"))) PFN_vkVoidFunction vk_icdGetPhysicalDeviceProcAddr(VkInstance i, const char *n) { load(); return get_physical ? wrap(get_physical(i, n), n) : 0; }
