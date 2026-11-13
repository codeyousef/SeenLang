/* Driver probe, not part of any gate: does vkGetPipelineCacheData write the
 * full VkPipelineCacheHeaderVersionOne it measures for an empty cache?
 *
 *   clang -O1 vulkan_pipeline_cache_header_probe.c -lvulkan -o probe
 *   VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json ./probe
 *
 * Mesa lavapipe 26.2.5 (vulkan-swrast 3:26.2.5, llvmpipe on LLVM 23.1.3):
 *   measure r=0 size=32
 *   capture r=0 capacity=32 size=20 header=32
 *   large capture r=0 size=20
 * i.e. a 20-byte truncated header with VK_SUCCESS. GpuVulkanPipeline.cacheBytes
 * rejects such a capture instead of persisting it. */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "probe", 1, "probe", 1, VK_API_VERSION_1_2};
    VkInstanceCreateInfo instanceInfo = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app, 0, 0, 0, 0};
    VkInstance instance;
    if (vkCreateInstance(&instanceInfo, 0, &instance) != VK_SUCCESS) { puts("no instance"); return 1; }
    uint32_t count = 1;
    VkPhysicalDevice physical;
    if (vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || count == 0) { puts("no device"); return 1; }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf("device=%s driver=%u\n", properties.deviceName, properties.driverVersion);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &priority};
    VkDeviceCreateInfo deviceInfo = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &queue, 0, 0, 0, 0, 0};
    VkDevice device;
    if (vkCreateDevice(physical, &deviceInfo, 0, &device) != VK_SUCCESS) { puts("no logical device"); return 1; }
    VkPipelineCacheCreateInfo cacheInfo = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, 0, 0, 0, 0};
    VkPipelineCache cache;
    if (vkCreatePipelineCache(device, &cacheInfo, 0, &cache) != VK_SUCCESS) { puts("no cache"); return 1; }
    size_t size = 0;
    VkResult status = vkGetPipelineCacheData(device, cache, &size, 0);
    printf("measure r=%d size=%zu\n", status, size);
    unsigned char buffer[4096];
    memset(buffer, 0xAA, sizeof buffer);
    size_t capacity = size;
    status = vkGetPipelineCacheData(device, cache, &size, buffer);
    uint32_t header = 0;
    memcpy(&header, buffer, sizeof header);
    printf("capture r=%d capacity=%zu size=%zu header=%u\n", status, capacity, size, header);
    size = sizeof buffer;
    status = vkGetPipelineCacheData(device, cache, &size, buffer);
    printf("large capture r=%d size=%zu\n", status, size);
    vkDestroyPipelineCache(device, cache, 0);
    vkDestroyDevice(device, 0);
    vkDestroyInstance(instance, 0);
    return 0;
}
