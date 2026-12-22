#pragma once

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace mfx {

inline void* dispatch_key(const void* handle) {
    if (!handle) return nullptr;
    return *reinterpret_cast<void* const*>(handle);
}

struct InstanceDispatch {
    VkInstance instance = VK_NULL_HANDLE;
    void* key = nullptr;

    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkDestroyInstance destroy_instance = nullptr;
    PFN_vkEnumeratePhysicalDevices enumerate_physical_devices = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties get_phys_mem_props = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties get_phys_format_props = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties get_phys_queue_family_props = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties enum_dev_exts = nullptr;
    PFN_vkCreateDevice create_device = nullptr;

    PFN_vkCreateMetalSurfaceEXT create_metal_surface = nullptr;
    PFN_vkCreateMacOSSurfaceMVK create_macos_surface = nullptr;
    PFN_vkDestroySurfaceKHR destroy_surface = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR get_surface_caps = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR get_surface_caps2 = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR get_surface_formats = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormats2KHR get_surface_formats2 = nullptr;
};

struct DeviceDispatch {
    VkDevice device = VK_NULL_HANDLE;
    void* key = nullptr;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    std::shared_ptr<InstanceDispatch> instance_dispatch;

    VkQueue primary_queue = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;

    bool has_metal_objects = false;
    void* mtl_device = nullptr;

    // Optional Vulkan Loader callback (non-null in Khronos Layer mode).
    PFN_vkSetDeviceLoaderData set_device_loader_data = nullptr;

    std::mutex queue_mutex;
    std::unordered_map<VkQueue, void*> mtl_queues;
    std::unordered_map<VkQueue, uint32_t> queue_families;

    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkDestroyDevice destroy_device = nullptr;
    PFN_vkGetDeviceQueue get_device_queue = nullptr;
    PFN_vkGetDeviceQueue2 get_device_queue2 = nullptr;
    PFN_vkExportMetalObjectsEXT export_metal_objects = nullptr;

    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements get_image_memory_requirements = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkBindImageMemory bind_image_memory = nullptr;

    PFN_vkCreateCommandPool create_command_pool = nullptr;
    PFN_vkDestroyCommandPool destroy_command_pool = nullptr;
    PFN_vkAllocateCommandBuffers allocate_command_buffers = nullptr;
    PFN_vkResetCommandBuffer reset_command_buffer = nullptr;
    PFN_vkBeginCommandBuffer begin_command_buffer = nullptr;
    PFN_vkEndCommandBuffer end_command_buffer = nullptr;
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
    PFN_vkCmdCopyImage cmd_copy_image = nullptr;
    PFN_vkCmdBlitImage cmd_blit_image = nullptr;

    PFN_vkCreateSemaphore create_semaphore = nullptr;
    PFN_vkDestroySemaphore destroy_semaphore = nullptr;
    PFN_vkCreateFence create_fence = nullptr;
    PFN_vkDestroyFence destroy_fence = nullptr;
    PFN_vkResetFences reset_fences = nullptr;
    PFN_vkWaitForFences wait_for_fences = nullptr;

    PFN_vkQueueSubmit queue_submit = nullptr;
    PFN_vkQueuePresentKHR queue_present = nullptr;
    PFN_vkDeviceWaitIdle device_wait_idle = nullptr;

    PFN_vkCreateSwapchainKHR create_swapchain = nullptr;
    PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR get_swapchain_images = nullptr;
    PFN_vkAcquireNextImageKHR acquire_next_image = nullptr;
    PFN_vkAcquireNextImage2KHR acquire_next_image2 = nullptr;
};

class DispatchRegistry {
public:
    static DispatchRegistry& instance();

    void register_instance(std::shared_ptr<InstanceDispatch> id);
    std::shared_ptr<InstanceDispatch> unregister_instance(VkInstance inst);
    std::shared_ptr<InstanceDispatch> get_instance(VkInstance inst);
    std::shared_ptr<InstanceDispatch> get_instance_for_phys_dev(VkPhysicalDevice phys_dev);
    void register_physical_device(VkPhysicalDevice phys_dev, std::shared_ptr<InstanceDispatch> id);

    void register_device(std::shared_ptr<DeviceDispatch> dd);
    std::shared_ptr<DeviceDispatch> unregister_device(VkDevice dev);
    std::shared_ptr<DeviceDispatch> get_device(VkDevice dev);
    std::shared_ptr<DeviceDispatch> get_device_for_queue(VkQueue queue);
    void register_queue(VkQueue queue, uint32_t queue_family, std::shared_ptr<DeviceDispatch> dd);

    void set_surface_native_extent(VkSurfaceKHR surface, uint32_t w, uint32_t h);
    bool get_surface_native_extent(VkSurfaceKHR surface, uint32_t* out_w, uint32_t* out_h);
    void erase_surface(VkSurfaceKHR surface);

private:
    DispatchRegistry() = default;

    std::mutex mutex_;
    std::unordered_map<VkInstance, std::shared_ptr<InstanceDispatch>> instances_;
    std::unordered_map<void*, std::shared_ptr<InstanceDispatch>> instance_keys_;
    std::unordered_map<VkPhysicalDevice, std::shared_ptr<InstanceDispatch>> phys_dev_instances_;

    std::unordered_map<VkDevice, std::shared_ptr<DeviceDispatch>> devices_;
    std::unordered_map<void*, std::shared_ptr<DeviceDispatch>> device_keys_;
    std::unordered_map<VkQueue, std::shared_ptr<DeviceDispatch>> queue_devices_;

    std::unordered_map<VkSurfaceKHR, std::pair<uint32_t, uint32_t>> surface_native_extents_;
};

// Populate dispatch function pointers from GIPA / GDPA.
void populate_instance_dispatch(InstanceDispatch& id, VkInstance inst, PFN_vkGetInstanceProcAddr gipa);
void populate_device_dispatch(DeviceDispatch& dd, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa);

// Export and cache MTLCommandQueue for a VkQueue (via VK_EXT_metal_objects).
void* get_or_export_mtl_queue(DeviceDispatch& dd, VkQueue queue);

}  // namespace mfx
