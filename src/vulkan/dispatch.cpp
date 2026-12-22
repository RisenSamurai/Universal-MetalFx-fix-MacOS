#include "dispatch.h"

namespace mfx {

DispatchRegistry& DispatchRegistry::instance() {
    static DispatchRegistry reg;
    return reg;
}

void DispatchRegistry::register_instance(std::shared_ptr<InstanceDispatch> id) {
    if (!id || id->instance == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(mutex_);
    instances_[id->instance] = id;
    if (id->key) {
        instance_keys_[id->key] = id;
    }
}

std::shared_ptr<InstanceDispatch> DispatchRegistry::unregister_instance(VkInstance inst) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = instances_.find(inst);
    if (it == instances_.end()) return nullptr;
    auto id = it->second;
    instances_.erase(it);
    if (id && id->key) {
        auto kit = instance_keys_.find(id->key);
        if (kit != instance_keys_.end() && kit->second == id) {
            instance_keys_.erase(kit);
        }
    }
    for (auto pit = phys_dev_instances_.begin(); pit != phys_dev_instances_.end();) {
        if (pit->second == id) {
            pit = phys_dev_instances_.erase(pit);
        } else {
            ++pit;
        }
    }
    return id;
}

std::shared_ptr<InstanceDispatch> DispatchRegistry::get_instance(VkInstance inst) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = instances_.find(inst);
    if (it != instances_.end()) return it->second;
    void* k = dispatch_key(inst);
    if (k) {
        auto kit = instance_keys_.find(k);
        if (kit != instance_keys_.end()) return kit->second;
    }
    return nullptr;
}

void DispatchRegistry::register_physical_device(VkPhysicalDevice phys_dev,
                                                std::shared_ptr<InstanceDispatch> id) {
    if (phys_dev == VK_NULL_HANDLE || !id) return;
    std::lock_guard<std::mutex> lk(mutex_);
    phys_dev_instances_[phys_dev] = std::move(id);
}

std::shared_ptr<InstanceDispatch> DispatchRegistry::get_instance_for_phys_dev(VkPhysicalDevice phys_dev) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = phys_dev_instances_.find(phys_dev);
    if (it != phys_dev_instances_.end()) return it->second;
    void* k = dispatch_key(phys_dev);
    if (k) {
        auto kit = instance_keys_.find(k);
        if (kit != instance_keys_.end()) return kit->second;
    }
    if (instances_.size() == 1) {
        return instances_.begin()->second;
    }
    return nullptr;
}

void DispatchRegistry::register_device(std::shared_ptr<DeviceDispatch> dd) {
    if (!dd || dd->device == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(mutex_);
    devices_[dd->device] = dd;
    if (dd->key) {
        device_keys_[dd->key] = dd;
    }
}

std::shared_ptr<DeviceDispatch> DispatchRegistry::unregister_device(VkDevice dev) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = devices_.find(dev);
    if (it == devices_.end()) return nullptr;
    auto dd = it->second;
    devices_.erase(it);
    if (dd && dd->key) {
        auto kit = device_keys_.find(dd->key);
        if (kit != device_keys_.end() && kit->second == dd) {
            device_keys_.erase(kit);
        }
    }
    for (auto qit = queue_devices_.begin(); qit != queue_devices_.end();) {
        if (qit->second == dd) {
            qit = queue_devices_.erase(qit);
        } else {
            ++qit;
        }
    }
    return dd;
}

std::shared_ptr<DeviceDispatch> DispatchRegistry::get_device(VkDevice dev) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = devices_.find(dev);
    if (it != devices_.end()) return it->second;
    void* k = dispatch_key(dev);
    if (k) {
        auto kit = device_keys_.find(k);
        if (kit != device_keys_.end()) return kit->second;
    }
    return nullptr;
}

void DispatchRegistry::register_queue(VkQueue queue,
                                      uint32_t queue_family,
                                      std::shared_ptr<DeviceDispatch> dd) {
    if (queue == VK_NULL_HANDLE || !dd) return;
    {
        std::lock_guard<std::mutex> qlk(dd->queue_mutex);
        dd->queue_families[queue] = queue_family;
        if (dd->primary_queue == VK_NULL_HANDLE) {
            dd->primary_queue = queue;
        }
    }
    std::lock_guard<std::mutex> lk(mutex_);
    queue_devices_[queue] = std::move(dd);
}

std::shared_ptr<DeviceDispatch> DispatchRegistry::get_device_for_queue(VkQueue queue) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = queue_devices_.find(queue);
    if (it != queue_devices_.end()) return it->second;
    void* k = dispatch_key(queue);
    if (k) {
        auto kit = device_keys_.find(k);
        if (kit != device_keys_.end()) return kit->second;
    }
    if (devices_.size() == 1) {
        return devices_.begin()->second;
    }
    return nullptr;
}

void DispatchRegistry::set_surface_native_extent(VkSurfaceKHR surface, uint32_t w, uint32_t h) {
    if (surface == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(mutex_);
    surface_native_extents_[surface] = {w, h};
}

bool DispatchRegistry::get_surface_native_extent(VkSurfaceKHR surface, uint32_t* out_w, uint32_t* out_h) {
    if (surface == VK_NULL_HANDLE) return false;
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = surface_native_extents_.find(surface);
    if (it == surface_native_extents_.end()) return false;
    if (out_w) *out_w = it->second.first;
    if (out_h) *out_h = it->second.second;
    return true;
}

void DispatchRegistry::erase_surface(VkSurfaceKHR surface) {
    if (surface == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(mutex_);
    surface_native_extents_.erase(surface);
}

void populate_instance_dispatch(InstanceDispatch& id, VkInstance inst, PFN_vkGetInstanceProcAddr gipa) {
    id.instance = inst;
    id.key = dispatch_key(inst);
    id.gipa = gipa;
    if (!gipa) return;

    auto load = [&](const char* name) { return gipa(inst, name); };
    id.destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(load("vkDestroyInstance"));
    id.enumerate_physical_devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(load("vkEnumeratePhysicalDevices"));
    id.get_phys_mem_props = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(load("vkGetPhysicalDeviceMemoryProperties"));
    id.get_phys_format_props = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(load("vkGetPhysicalDeviceFormatProperties"));
    id.get_phys_queue_family_props = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(load("vkGetPhysicalDeviceQueueFamilyProperties"));
    id.enum_dev_exts = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(load("vkEnumerateDeviceExtensionProperties"));
    id.create_device = reinterpret_cast<PFN_vkCreateDevice>(load("vkCreateDevice"));
    id.create_metal_surface = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(load("vkCreateMetalSurfaceEXT"));
    id.create_macos_surface = reinterpret_cast<PFN_vkCreateMacOSSurfaceMVK>(load("vkCreateMacOSSurfaceMVK"));
    id.destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(load("vkDestroySurfaceKHR"));
    id.get_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(load("vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    id.get_surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(load("vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    id.get_surface_formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(load("vkGetPhysicalDeviceSurfaceFormatsKHR"));
    id.get_surface_formats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>(load("vkGetPhysicalDeviceSurfaceFormats2KHR"));
}

void populate_device_dispatch(DeviceDispatch& dd, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    dd.device = dev;
    dd.key = dispatch_key(dev);
    dd.gdpa = gdpa;
    if (!gdpa) return;

    auto load = [&](const char* name) { return gdpa(dev, name); };
    dd.destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(load("vkDestroyDevice"));
    dd.get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(load("vkGetDeviceQueue"));
    dd.get_device_queue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(load("vkGetDeviceQueue2"));
    dd.export_metal_objects = reinterpret_cast<PFN_vkExportMetalObjectsEXT>(load("vkExportMetalObjectsEXT"));

    dd.create_image = reinterpret_cast<PFN_vkCreateImage>(load("vkCreateImage"));
    dd.destroy_image = reinterpret_cast<PFN_vkDestroyImage>(load("vkDestroyImage"));
    dd.get_image_memory_requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(load("vkGetImageMemoryRequirements"));
    dd.allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(load("vkAllocateMemory"));
    dd.free_memory = reinterpret_cast<PFN_vkFreeMemory>(load("vkFreeMemory"));
    dd.bind_image_memory = reinterpret_cast<PFN_vkBindImageMemory>(load("vkBindImageMemory"));

    dd.create_command_pool = reinterpret_cast<PFN_vkCreateCommandPool>(load("vkCreateCommandPool"));
    dd.destroy_command_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(load("vkDestroyCommandPool"));
    dd.allocate_command_buffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(load("vkAllocateCommandBuffers"));
    dd.reset_command_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(load("vkResetCommandBuffer"));
    dd.begin_command_buffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(load("vkBeginCommandBuffer"));
    dd.end_command_buffer = reinterpret_cast<PFN_vkEndCommandBuffer>(load("vkEndCommandBuffer"));
    dd.cmd_pipeline_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(load("vkCmdPipelineBarrier"));
    dd.cmd_copy_image = reinterpret_cast<PFN_vkCmdCopyImage>(load("vkCmdCopyImage"));
    dd.cmd_blit_image = reinterpret_cast<PFN_vkCmdBlitImage>(load("vkCmdBlitImage"));

    dd.create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(load("vkCreateSemaphore"));
    dd.destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(load("vkDestroySemaphore"));
    dd.create_fence = reinterpret_cast<PFN_vkCreateFence>(load("vkCreateFence"));
    dd.destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(load("vkDestroyFence"));
    dd.reset_fences = reinterpret_cast<PFN_vkResetFences>(load("vkResetFences"));
    dd.wait_for_fences = reinterpret_cast<PFN_vkWaitForFences>(load("vkWaitForFences"));

    dd.queue_submit = reinterpret_cast<PFN_vkQueueSubmit>(load("vkQueueSubmit"));
    dd.queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(load("vkQueuePresentKHR"));
    dd.device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(load("vkDeviceWaitIdle"));

    dd.create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(load("vkCreateSwapchainKHR"));
    dd.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(load("vkDestroySwapchainKHR"));
    dd.get_swapchain_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(load("vkGetSwapchainImagesKHR"));
    dd.acquire_next_image = reinterpret_cast<PFN_vkAcquireNextImageKHR>(load("vkAcquireNextImageKHR"));
    dd.acquire_next_image2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(load("vkAcquireNextImage2KHR"));
}

void* get_or_export_mtl_queue(DeviceDispatch& dd, VkQueue queue) {
    if (!dd.has_metal_objects || !dd.export_metal_objects || queue == VK_NULL_HANDLE) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lk(dd.queue_mutex);
    auto it = dd.mtl_queues.find(queue);
    if (it != dd.mtl_queues.end()) return it->second;

    VkExportMetalCommandQueueInfoEXT qinfo{};
    qinfo.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT;
    qinfo.queue = queue;
    VkExportMetalObjectsInfoEXT objs{};
    objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    objs.pNext = &qinfo;
    dd.export_metal_objects(dd.device, &objs);
    if (qinfo.mtlCommandQueue) {
        dd.mtl_queues[queue] = qinfo.mtlCommandQueue;
    }
    return qinfo.mtlCommandQueue;
}

}  // namespace mfx
