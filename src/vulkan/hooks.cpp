#include "hooks.h"
#include "swapchain.h"
#include "../common/config.h"
#include "../common/log.h"
#include "../common/telemetry.h"
#include "../metal/metalfx_scaler.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace mfx {
namespace {

inline uint32_t align2_u32(uint32_t v) {
    return std::max<uint32_t>(2u, (v + 1u) & ~1u);
}

bool is_broken_hdr_surface_pair(VkColorSpaceKHR cs) {
    return cs == VK_COLOR_SPACE_HDR10_ST2084_EXT ||
           cs == VK_COLOR_SPACE_HDR10_HLG_EXT;
}

void maybe_scale_surface_caps(VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* caps) {
    const auto& cfg = global_config();
    if (!caps || !cfg.enabled) return;
    if (caps->currentExtent.width == 0xFFFFFFFFu ||
        caps->currentExtent.width < 64 || caps->currentExtent.height < 64) {
        return;
    }
    if (!has_surface(surface)) return;

    const uint32_t true_w = caps->currentExtent.width;
    const uint32_t true_h = caps->currentExtent.height;
    DispatchRegistry::instance().set_surface_native_extent(surface, true_w, true_h);

    if (cfg.render_scale < 0.999f && true_w >= 256 && true_h >= 256) {
        const uint32_t rw = align2_u32(
            static_cast<uint32_t>(std::lround(static_cast<double>(true_w) * cfg.render_scale)));
        const uint32_t rh = align2_u32(
            static_cast<uint32_t>(std::lround(static_cast<double>(true_h) * cfg.render_scale)));
        log_debug("SurfaceCaps scaled: %ux%u -> %ux%u (render_scale=%.2f)",
                  true_w, true_h, rw, rh, cfg.render_scale);
        caps->currentExtent.width = rw;
        caps->currentExtent.height = rh;
        if (caps->minImageExtent.width > rw) caps->minImageExtent.width = rw;
        if (caps->minImageExtent.height > rh) caps->minImageExtent.height = rh;
        if (caps->maxImageExtent.width > rw) caps->maxImageExtent.width = rw;
        if (caps->maxImageExtent.height > rh) caps->maxImageExtent.height = rh;
    }
}

uint32_t choose_graphics_queue_family(const InstanceDispatch* id,
                                      VkPhysicalDevice phys_dev,
                                      const VkDeviceCreateInfo* pCreateInfo) {
    if (!pCreateInfo || pCreateInfo->queueCreateInfoCount == 0 || !pCreateInfo->pQueueCreateInfos) {
        return 0;
    }
    uint32_t fallback = pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex;
    if (!id || !id->get_phys_queue_family_props) return fallback;

    uint32_t count = 0;
    id->get_phys_queue_family_props(phys_dev, &count, nullptr);
    if (count == 0) return fallback;

    std::vector<VkQueueFamilyProperties> props(count);
    id->get_phys_queue_family_props(phys_dev, &count, props.data());
    for (uint32_t i = 0; i < pCreateInfo->queueCreateInfoCount; ++i) {
        uint32_t qf = pCreateInfo->pQueueCreateInfos[i].queueFamilyIndex;
        if (qf < count && (props[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            return qf;
        }
    }
    return fallback;
}

}  // namespace

void ensure_synchronous_submits_env() {
    if (!global_config().enabled) return;
    if (std::getenv("MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS") == nullptr) {
        setenv("MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS", "1", 0);
        log_debug("Exported MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1 for strict MetalFX GPU ordering");
    }
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator) {
    auto id = DispatchRegistry::instance().unregister_instance(instance);
    Telemetry::instance().flush();
    if (id && id->destroy_instance) {
        id->destroy_instance(instance, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices) {
    auto id = DispatchRegistry::instance().get_instance(instance);
    if (!id || !id->enumerate_physical_devices) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = id->enumerate_physical_devices(instance, pPhysicalDeviceCount, pPhysicalDevices);
    if ((res == VK_SUCCESS || res == VK_INCOMPLETE) && pPhysicalDevices && pPhysicalDeviceCount) {
        for (uint32_t i = 0; i < *pPhysicalDeviceCount; ++i) {
            DispatchRegistry::instance().register_physical_device(pPhysicalDevices[i], id);
        }
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateMetalSurfaceEXT(
    VkInstance instance,
    const VkMetalSurfaceCreateInfoEXT* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface) {
    auto id = DispatchRegistry::instance().get_instance(instance);
    if (!id || !id->create_metal_surface) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult res = id->create_metal_surface(instance, pCreateInfo, pAllocator, pSurface);
    if (res == VK_SUCCESS && pSurface && *pSurface != VK_NULL_HANDLE &&
        pCreateInfo && pCreateInfo->pLayer) {
        register_surface_layer(*pSurface, pCreateInfo->pLayer);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateMacOSSurfaceMVK(
    VkInstance instance,
    const VkMacOSSurfaceCreateInfoMVK* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface) {
    auto id = DispatchRegistry::instance().get_instance(instance);
    if (!id || !id->create_macos_surface) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult res = id->create_macos_surface(instance, pCreateInfo, pAllocator, pSurface);
    if (res == VK_SUCCESS && pSurface && *pSurface != VK_NULL_HANDLE &&
        pCreateInfo && pCreateInfo->pView) {
        register_surface_view(*pSurface, pCreateInfo->pView);
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroySurfaceKHR(
    VkInstance instance,
    VkSurfaceKHR surface,
    const VkAllocationCallbacks* pAllocator) {
    unregister_surface(surface);
    DispatchRegistry::instance().erase_surface(surface);
    auto id = DispatchRegistry::instance().get_instance(instance);
    if (id && id->destroy_surface) {
        id->destroy_surface(instance, surface, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* pSurfaceCapabilities) {
    auto id = DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (!id || !id->get_surface_caps) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = id->get_surface_caps(physicalDevice, surface, pSurfaceCapabilities);
    if (res == VK_SUCCESS) {
        maybe_scale_surface_caps(surface, pSurfaceCapabilities);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceCapabilities2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    VkSurfaceCapabilities2KHR* pSurfaceCapabilities) {
    auto id = DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (!id || !id->get_surface_caps2) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = id->get_surface_caps2(physicalDevice, pSurfaceInfo, pSurfaceCapabilities);
    if (res == VK_SUCCESS && pSurfaceInfo && pSurfaceCapabilities) {
        maybe_scale_surface_caps(pSurfaceInfo->surface, &pSurfaceCapabilities->surfaceCapabilities);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormatKHR* pSurfaceFormats) {
    auto id = DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (!id || !id->get_surface_formats) return VK_ERROR_INITIALIZATION_FAILED;
    if (!global_config().fix_hdr_formats || !pSurfaceFormatCount) {
        return id->get_surface_formats(physicalDevice, surface, pSurfaceFormatCount, pSurfaceFormats);
    }

    uint32_t raw_count = 0;
    VkResult res = id->get_surface_formats(physicalDevice, surface, &raw_count, nullptr);
    if (res != VK_SUCCESS || raw_count == 0) {
        *pSurfaceFormatCount = raw_count;
        return res;
    }
    std::vector<VkSurfaceFormatKHR> raw(raw_count);
    res = id->get_surface_formats(physicalDevice, surface, &raw_count, raw.data());
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) return res;

    std::vector<VkSurfaceFormatKHR> filtered;
    filtered.reserve(raw_count);
    for (uint32_t i = 0; i < raw_count; ++i) {
        if (!is_broken_hdr_surface_pair(raw[i].colorSpace)) {
            filtered.push_back(raw[i]);
        }
    }
    if (!pSurfaceFormats) {
        log_debug("SurfaceFormatsKHR filtered HDR10: raw=%u -> filtered=%zu",
                  raw_count, filtered.size());
        *pSurfaceFormatCount = static_cast<uint32_t>(filtered.size());
        return VK_SUCCESS;
    }
    uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount,
                                          static_cast<uint32_t>(filtered.size()));
    std::memcpy(pSurfaceFormats, filtered.data(), to_copy * sizeof(VkSurfaceFormatKHR));
    *pSurfaceFormatCount = to_copy;
    return (to_copy < filtered.size()) ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetPhysicalDeviceSurfaceFormats2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormat2KHR* pSurfaceFormats) {
    auto id = DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (!id || !id->get_surface_formats2) return VK_ERROR_INITIALIZATION_FAILED;
    if (!global_config().fix_hdr_formats || !pSurfaceFormatCount) {
        return id->get_surface_formats2(physicalDevice, pSurfaceInfo, pSurfaceFormatCount, pSurfaceFormats);
    }

    uint32_t raw_count = 0;
    VkResult res = id->get_surface_formats2(physicalDevice, pSurfaceInfo, &raw_count, nullptr);
    if (res != VK_SUCCESS || raw_count == 0) {
        *pSurfaceFormatCount = raw_count;
        return res;
    }
    std::vector<VkSurfaceFormat2KHR> raw(raw_count);
    for (auto& f : raw) {
        f.sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
        f.pNext = nullptr;
    }
    res = id->get_surface_formats2(physicalDevice, pSurfaceInfo, &raw_count, raw.data());
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) return res;

    std::vector<VkSurfaceFormat2KHR> filtered;
    filtered.reserve(raw_count);
    for (uint32_t i = 0; i < raw_count; ++i) {
        if (!is_broken_hdr_surface_pair(raw[i].surfaceFormat.colorSpace)) {
            filtered.push_back(raw[i]);
        }
    }
    if (!pSurfaceFormats) {
        log_debug("SurfaceFormats2KHR filtered HDR10: raw=%u -> filtered=%zu",
                  raw_count, filtered.size());
        *pSurfaceFormatCount = static_cast<uint32_t>(filtered.size());
        return VK_SUCCESS;
    }
    uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount,
                                          static_cast<uint32_t>(filtered.size()));
    for (uint32_t i = 0; i < to_copy; ++i) {
        pSurfaceFormats[i].surfaceFormat = filtered[i].surfaceFormat;
    }
    *pSurfaceFormatCount = to_copy;
    return (to_copy < filtered.size()) ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult create_device_common(VkPhysicalDevice physicalDevice,
                              const VkDeviceCreateInfo* pCreateInfo,
                              const VkAllocationCallbacks* pAllocator,
                              VkDevice* pDevice,
                              PFN_vkCreateDevice next_create_device,
                              PFN_vkGetDeviceProcAddr next_gdpa,
                              PFN_vkSetDeviceLoaderData set_loader_data) {
    if (!next_create_device) return VK_ERROR_INITIALIZATION_FAILED;

    auto id = DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    const auto& cfg = global_config();

    bool enable_metal_objects = false;
    VkDeviceCreateInfo mod_ci{};
    std::vector<const char*> dev_exts;
    VkExportMetalObjectCreateInfoEXT exp_dev_info{};
    VkExportMetalObjectCreateInfoEXT exp_queue_info{};
    const VkDeviceCreateInfo* ci_to_use = pCreateInfo;

    if (cfg.enabled && pCreateInfo && id && id->enum_dev_exts) {
        uint32_t ext_cnt = 0;
        if (id->enum_dev_exts(physicalDevice, nullptr, &ext_cnt, nullptr) == VK_SUCCESS && ext_cnt > 0) {
            std::vector<VkExtensionProperties> props(ext_cnt);
            if (id->enum_dev_exts(physicalDevice, nullptr, &ext_cnt, props.data()) == VK_SUCCESS) {
                for (const auto& ep : props) {
                    if (std::strcmp(ep.extensionName, VK_EXT_METAL_OBJECTS_EXTENSION_NAME) == 0) {
                        enable_metal_objects = true;
                        break;
                    }
                }
            }
        }
        if (enable_metal_objects) {
            mod_ci = *pCreateInfo;
            bool already = false;
            for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
                dev_exts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
                if (std::strcmp(pCreateInfo->ppEnabledExtensionNames[i],
                                VK_EXT_METAL_OBJECTS_EXTENSION_NAME) == 0) {
                    already = true;
                }
            }
            if (!already) {
                dev_exts.push_back(VK_EXT_METAL_OBJECTS_EXTENSION_NAME);
            }
            mod_ci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
            mod_ci.ppEnabledExtensionNames = dev_exts.data();

            exp_queue_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
            exp_queue_info.pNext = mod_ci.pNext;
            exp_queue_info.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_COMMAND_QUEUE_BIT_EXT;

            exp_dev_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
            exp_dev_info.pNext = &exp_queue_info;
            exp_dev_info.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_DEVICE_BIT_EXT;

            mod_ci.pNext = &exp_dev_info;
            ci_to_use = &mod_ci;
        } else {
            log_warn("Backend does not advertise VK_EXT_metal_objects; MetalFX disabled for this VkDevice");
        }
    }

    VkResult res = next_create_device(physicalDevice, ci_to_use, pAllocator, pDevice);
    if (res != VK_SUCCESS || !pDevice || *pDevice == VK_NULL_HANDLE) {
        return res;
    }

    auto dd = std::make_shared<DeviceDispatch>();
    dd->physical_device = physicalDevice;
    dd->instance_dispatch = id;
    dd->has_metal_objects = enable_metal_objects;
    dd->set_device_loader_data = set_loader_data;

    PFN_vkGetDeviceProcAddr gdpa = next_gdpa;
    if (!gdpa && id && id->gipa) {
        gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(id->gipa(id->instance, "vkGetDeviceProcAddr"));
    }
    populate_device_dispatch(*dd, *pDevice, gdpa);

    dd->graphics_queue_family = choose_graphics_queue_family(id.get(), physicalDevice, pCreateInfo);
    if (dd->get_device_queue && pCreateInfo && pCreateInfo->queueCreateInfoCount > 0) {
        VkQueue q = VK_NULL_HANDLE;
        dd->get_device_queue(*pDevice, dd->graphics_queue_family, 0, &q);
        if (q != VK_NULL_HANDLE) {
            if (dd->set_device_loader_data) {
                dd->set_device_loader_data(*pDevice, q);
            }
            dd->primary_queue = q;
            DispatchRegistry::instance().register_queue(q, dd->graphics_queue_family, dd);
        }
    }

    if (dd->has_metal_objects && dd->export_metal_objects) {
        VkExportMetalDeviceInfoEXT dev_out{};
        dev_out.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
        VkExportMetalObjectsInfoEXT objs{};
        objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
        objs.pNext = &dev_out;
        dd->export_metal_objects(*pDevice, &objs);
        dd->mtl_device = dev_out.mtlDevice;
        log_info("Exported MTLDevice '%s' (%p) | output_scale=%s(%.2f) render_scale=%.2f color=%s max_fif=%u",
                 mtl_device_name(dd->mtl_device).c_str(),
                 dd->mtl_device,
                 cfg.output_scale_mode == OutputScaleMode::Auto ? "auto" : "fixed",
                 cfg.output_scale_mode == OutputScaleMode::Auto
                     ? recommended_output_scale(dd->mtl_device)
                     : cfg.output_scale,
                 cfg.render_scale,
                 color_mode_name(cfg.color_mode),
                 cfg.max_frames_in_flight);
    }

    DispatchRegistry::instance().register_device(dd);
    return res;
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks* pAllocator) {
    auto dd = DispatchRegistry::instance().unregister_device(device);
    if (dd) {
        SwapchainManager::instance().cleanup_device_swapchains(dd);
        Telemetry::instance().flush();
        if (dd->destroy_device) {
            dd->destroy_device(device, pAllocator);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue) {
    auto dd = DispatchRegistry::instance().get_device(device);
    if (!dd || !dd->get_device_queue) return;
    dd->get_device_queue(device, queueFamilyIndex, queueIndex, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE) {
        DispatchRegistry::instance().register_queue(*pQueue, queueFamilyIndex, dd);
    }
}

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue2(
    VkDevice device,
    const VkDeviceQueueInfo2* pQueueInfo,
    VkQueue* pQueue) {
    auto dd = DispatchRegistry::instance().get_device(device);
    if (!dd || !dd->get_device_queue2) return;
    dd->get_device_queue2(device, pQueueInfo, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE && pQueueInfo) {
        DispatchRegistry::instance().register_queue(*pQueue, pQueueInfo->queueFamilyIndex, dd);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    auto dd = DispatchRegistry::instance().get_device(device);
    return SwapchainManager::instance().create_swapchain(dd, pCreateInfo, pAllocator, pSwapchain);
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    auto dd = DispatchRegistry::instance().get_device(device);
    SwapchainManager::instance().destroy_swapchain(dd, swapchain, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetSwapchainImagesKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint32_t* pSwapchainImageCount,
    VkImage* pSwapchainImages) {
    auto dd = DispatchRegistry::instance().get_device(device);
    return SwapchainManager::instance().get_swapchain_images(
        dd, swapchain, pSwapchainImageCount, pSwapchainImages);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t timeout,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t* pImageIndex) {
    auto dd = DispatchRegistry::instance().get_device(device);
    return SwapchainManager::instance().acquire_next_image(
        dd, swapchain, timeout, semaphore, fence, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkAcquireNextImage2KHR(
    VkDevice device,
    const VkAcquireNextImageInfoKHR* pAcquireInfo,
    uint32_t* pImageIndex) {
    auto dd = DispatchRegistry::instance().get_device(device);
    return SwapchainManager::instance().acquire_next_image2(dd, pAcquireInfo, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR* pPresentInfo) {
    auto dd = DispatchRegistry::instance().get_device_for_queue(queue);
    return SwapchainManager::instance().queue_present(dd, queue, pPresentInfo);
}

PFN_vkVoidFunction lookup_instance_hook(const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkDestroyInstance);
    if (std::strcmp(name, "vkEnumeratePhysicalDevices") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkEnumeratePhysicalDevices);
    if (std::strcmp(name, "vkCreateMetalSurfaceEXT") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkCreateMetalSurfaceEXT);
    if (std::strcmp(name, "vkCreateMacOSSurfaceMVK") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkCreateMacOSSurfaceMVK);
    if (std::strcmp(name, "vkDestroySurfaceKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkDestroySurfaceKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetPhysicalDeviceSurfaceFormatsKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceFormats2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetPhysicalDeviceSurfaceFormats2KHR);
    return nullptr;
}

PFN_vkVoidFunction lookup_device_hook(const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkDestroyDevice);
    if (std::strcmp(name, "vkGetDeviceQueue") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetDeviceQueue);
    if (std::strcmp(name, "vkGetDeviceQueue2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetDeviceQueue2);
    if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkCreateSwapchainKHR);
    if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkDestroySwapchainKHR);
    if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkGetSwapchainImagesKHR);
    if (std::strcmp(name, "vkAcquireNextImageKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkAcquireNextImageKHR);
    if (std::strcmp(name, "vkAcquireNextImage2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkAcquireNextImage2KHR);
    if (std::strcmp(name, "vkQueuePresentKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(hook_vkQueuePresentKHR);
    return nullptr;
}

}  // namespace mfx
