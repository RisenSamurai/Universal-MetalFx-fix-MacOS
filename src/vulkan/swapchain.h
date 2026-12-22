#pragma once

#include "dispatch.h"
#include "../metal/metalfx_scaler.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mfx {

struct VirtualSwapchain {
    VkDevice device = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    // Also returned directly as the external VkSwapchainKHR handle so unknown extensions
    // (e.g. vkSetHdrMetadataEXT, vkGetSwapchainStatusKHR) transparently receive a valid driver handle.
    VkSwapchainKHR real_swapchain = VK_NULL_HANDLE;

    MetalFXScaler* mfx = nullptr;

    uint32_t ring_size = 2;
    uint32_t ring_idx = 0;

    std::vector<VkImage> images;
    std::vector<VkDeviceMemory> memories;
    std::vector<VkImage> real_images;

    std::vector<VkImage> upscaled_images;
    std::vector<VkDeviceMemory> upscaled_memories;
    std::vector<VkImageLayout> upscaled_layouts;

    VkCommandPool copy_pool = VK_NULL_HANDLE;
    uint32_t copy_queue_family = 0;
    std::vector<VkCommandBuffer> copy_cmds;
    std::vector<VkFence> copy_fences;
    std::vector<VkSemaphore> real_acquire_sems;
    std::vector<VkSemaphore> real_present_sems;

    uint32_t render_w = 0;
    uint32_t render_h = 0;
    uint32_t out_w = 0;
    uint32_t out_h = 0;
    uint32_t real_w = 0;
    uint32_t real_h = 0;
    double created_bounds_w = 0.0;
    double created_bounds_h = 0.0;

    std::mutex present_mutex;
};

class SwapchainManager {
public:
    static SwapchainManager& instance();

    VkResult create_swapchain(const std::shared_ptr<DeviceDispatch>& dd,
                              const VkSwapchainCreateInfoKHR* pCreateInfo,
                              const VkAllocationCallbacks* pAllocator,
                              VkSwapchainKHR* pSwapchain);

    void destroy_swapchain(const std::shared_ptr<DeviceDispatch>& dd,
                           VkSwapchainKHR swapchain,
                           const VkAllocationCallbacks* pAllocator);

    // Cleans up any virtual swapchains still associated with a device being destroyed.
    void cleanup_device_swapchains(const std::shared_ptr<DeviceDispatch>& dd);

    VkResult get_swapchain_images(const std::shared_ptr<DeviceDispatch>& dd,
                                  VkSwapchainKHR swapchain,
                                  uint32_t* pSwapchainImageCount,
                                  VkImage* pSwapchainImages);

    VkResult acquire_next_image(const std::shared_ptr<DeviceDispatch>& dd,
                                VkSwapchainKHR swapchain,
                                uint64_t timeout,
                                VkSemaphore semaphore,
                                VkFence fence,
                                uint32_t* pImageIndex);

    VkResult acquire_next_image2(const std::shared_ptr<DeviceDispatch>& dd,
                                 const VkAcquireNextImageInfoKHR* pAcquireInfo,
                                 uint32_t* pImageIndex);

    VkResult queue_present(const std::shared_ptr<DeviceDispatch>& dd,
                           VkQueue queue,
                           const VkPresentInfoKHR* pPresentInfo);

private:
    SwapchainManager() = default;

    std::shared_ptr<VirtualSwapchain> find_virtual(VkSwapchainKHR swapchain);

    VkResult acquire_virtual(const std::shared_ptr<DeviceDispatch>& dd,
                             const std::shared_ptr<VirtualSwapchain>& vsc,
                             VkSemaphore semaphore,
                             VkFence fence,
                             uint32_t* pImageIndex);

    VkResult present_virtual_single(const std::shared_ptr<DeviceDispatch>& dd,
                                    const std::shared_ptr<VirtualSwapchain>& vsc,
                                    VkQueue queue,
                                    uint32_t image_index,
                                    uint32_t wait_sem_count,
                                    const VkSemaphore* wait_sems,
                                    bool* out_upscaled);

    void destroy_virtual_resources(const std::shared_ptr<DeviceDispatch>& dd,
                                   VirtualSwapchain& vsc,
                                   const VkAllocationCallbacks* pAllocator,
                                   bool destroy_real_swapchain);

    std::mutex mutex_;
    std::unordered_map<VkSwapchainKHR, std::shared_ptr<VirtualSwapchain>> swapchains_;
};

}  // namespace mfx
