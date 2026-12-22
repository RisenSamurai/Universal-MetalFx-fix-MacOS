#pragma once

#include "dispatch.h"

namespace mfx {

// Shared Vulkan hook functions used by both Drop-in Proxy and Khronos Vulkan Layer.

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateMetalSurfaceEXT(
    VkInstance instance,
    const VkMetalSurfaceCreateInfoEXT* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateMacOSSurfaceMVK(
    VkInstance instance,
    const VkMacOSSurfaceCreateInfoMVK* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface);

VKAPI_ATTR void VKAPI_CALL hook_vkDestroySurfaceKHR(
    VkInstance instance,
    VkSurfaceKHR surface,
    const VkAllocationCallbacks* pAllocator);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* pSurfaceCapabilities);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceCapabilities2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    VkSurfaceCapabilities2KHR* pSurfaceCapabilities);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormatKHR* pSurfaceFormats);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceFormats2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormat2KHR* pSurfaceFormats);

// Shared helper used by both proxy and layer vkCreateDevice entrypoints.
VkResult create_device_common(VkPhysicalDevice physicalDevice,
                              const VkDeviceCreateInfo* pCreateInfo,
                              const VkAllocationCallbacks* pAllocator,
                              VkDevice* pDevice,
                              PFN_vkCreateDevice next_create_device,
                              PFN_vkGetDeviceProcAddr next_gdpa,
                              PFN_vkSetDeviceLoaderData set_loader_data);

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks* pAllocator);

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue);

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue2(
    VkDevice device,
    const VkDeviceQueueInfo2* pQueueInfo,
    VkQueue* pQueue);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain);

VKAPI_ATTR void VKAPI_CALL hook_vkDestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetSwapchainImagesKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint32_t* pSwapchainImageCount,
    VkImage* pSwapchainImages);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t timeout,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t* pImageIndex);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkAcquireNextImage2KHR(
    VkDevice device,
    const VkAcquireNextImageInfoKHR* pAcquireInfo,
    uint32_t* pImageIndex);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR* pPresentInfo);

// Lookup hooked instance/device functions by name (returns nullptr if not hooked).
PFN_vkVoidFunction lookup_instance_hook(const char* name);
PFN_vkVoidFunction lookup_device_hook(const char* name);

// Ensures MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1 is exported when MetalFX is enabled
// (does not overwrite if user explicitly set it).
void ensure_synchronous_submits_env();

}  // namespace mfx
