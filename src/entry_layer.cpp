// MetalFX-Anywhere Target 2: Standard Khronos Vulkan Layer (VK_LAYER_MACOS_metalfx)
// Loaded by libvulkan.1.dylib via VK_ADD_LAYER_PATH + VK_INSTANCE_LAYERS=VK_LAYER_MACOS_metalfx.

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include "common/config.h"
#include "common/log.h"
#include "common/telemetry.h"
#include "vulkan/dispatch.h"
#include "vulkan/hooks.h"

#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <unordered_map>

#define EXPORT_VK extern "C" __attribute__((visibility("default")))

namespace {

constexpr const char* kLayerName = "VK_LAYER_MACOS_metalfx";
constexpr const char* kLayerDescription = "MetalFX-Anywhere Spatial Upscaling Layer for macOS Apple Silicon";

std::once_flag& layer_init_once() {
    static std::once_flag flag;
    return flag;
}

std::mutex& gpdpa_mutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<VkInstance, PFN_GetPhysicalDeviceProcAddr>& next_gpdpa_map() {
    static std::unordered_map<VkInstance, PFN_GetPhysicalDeviceProcAddr> map;
    return map;
}

std::string dirname_of(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? std::string() : path.substr(0, slash);
}

void ensure_layer_init() {
    std::call_once(layer_init_once(), []() {
        Dl_info dli{};
        std::string dylib_dir;
        if (dladdr(reinterpret_cast<const void*>(&ensure_layer_init), &dli) && dli.dli_fname) {
            dylib_dir = dirname_of(dli.dli_fname);
        }
        mfx::init_global_config(dylib_dir);
        const auto& cfg = mfx::global_config();
        mfx::Telemetry::instance().init(cfg.telemetry_dir, "vulkan-layer");
        mfx::ensure_synchronous_submits_env();

        mfx::log_info("Initialized Vulkan Layer '%s' | enabled=%d output_scale=%s(%.2f) render_scale=%.2f color=%s max_fif=%u ini=%s",
                      kLayerName,
                      cfg.enabled ? 1 : 0,
                      cfg.output_scale_mode == mfx::OutputScaleMode::Auto ? "auto" : "fixed",
                      cfg.output_scale,
                      cfg.render_scale,
                      mfx::color_mode_name(cfg.color_mode),
                      cfg.max_frames_in_flight,
                      cfg.loaded_ini_path.empty() ? "<none>" : cfg.loaded_ini_path.c_str());
    });
}

// Run early when the loader dlopens the layer so MoltenVK picks up synchronous submits if loaded after us.
__attribute__((constructor))
void layer_early_constructor() {
    ensure_layer_init();
}

VkLayerInstanceCreateInfo* find_instance_chain_info(const VkInstanceCreateInfo* pCreateInfo,
                                                    VkLayerFunction func) {
    auto* info = const_cast<VkLayerInstanceCreateInfo*>(
        reinterpret_cast<const VkLayerInstanceCreateInfo*>(pCreateInfo ? pCreateInfo->pNext : nullptr));
    while (info) {
        if (info->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && info->function == func) {
            return info;
        }
        info = const_cast<VkLayerInstanceCreateInfo*>(
            reinterpret_cast<const VkLayerInstanceCreateInfo*>(info->pNext));
    }
    return nullptr;
}

VkLayerDeviceCreateInfo* find_device_chain_info(const VkDeviceCreateInfo* pCreateInfo,
                                                VkLayerFunction func) {
    auto* info = const_cast<VkLayerDeviceCreateInfo*>(
        reinterpret_cast<const VkLayerDeviceCreateInfo*>(pCreateInfo ? pCreateInfo->pNext : nullptr));
    while (info) {
        if (info->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && info->function == func) {
            return info;
        }
        info = const_cast<VkLayerDeviceCreateInfo*>(
            reinterpret_cast<const VkLayerDeviceCreateInfo*>(info->pNext));
    }
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    ensure_layer_init();

    auto* chain_info = find_instance_chain_info(pCreateInfo, VK_LAYER_LINK_INFO);
    if (!chain_info || !chain_info->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_GetPhysicalDeviceProcAddr next_gpdpa = chain_info->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;
    chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;

    auto next_create = reinterpret_cast<PFN_vkCreateInstance>(
        next_gipa ? next_gipa(VK_NULL_HANDLE, "vkCreateInstance") : nullptr);
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;

    VkResult res = next_create(pCreateInfo, pAllocator, pInstance);
    if (res == VK_SUCCESS && pInstance && *pInstance != VK_NULL_HANDLE) {
        auto id = std::make_shared<mfx::InstanceDispatch>();
        mfx::populate_instance_dispatch(*id, *pInstance, next_gipa);
        mfx::DispatchRegistry::instance().register_instance(id);
        if (next_gpdpa) {
            std::lock_guard<std::mutex> lk(gpdpa_mutex());
            next_gpdpa_map()[*pInstance] = next_gpdpa;
        }
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL layer_vkDestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator) {
    {
        std::lock_guard<std::mutex> lk(gpdpa_mutex());
        next_gpdpa_map().erase(instance);
    }
    mfx::hook_vkDestroyInstance(instance, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    auto* chain_info = find_device_chain_info(pCreateInfo, VK_LAYER_LINK_INFO);
    if (!chain_info || !chain_info->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = chain_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;

    PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
    if (auto* loader_cb = find_device_chain_info(pCreateInfo, VK_LOADER_DATA_CALLBACK)) {
        set_loader_data = loader_cb->u.pfnSetDeviceLoaderData;
    }

    auto next_create = reinterpret_cast<PFN_vkCreateDevice>(
        next_gipa ? next_gipa(VK_NULL_HANDLE, "vkCreateDevice") : nullptr);
    if (!next_create) {
        auto id = mfx::DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
        if (id) next_create = id->create_device;
    }

    return mfx::create_device_common(
        physicalDevice, pCreateInfo, pAllocator, pDevice, next_create, next_gdpa, set_loader_data);
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkEnumerateInstanceLayerProperties(
    uint32_t* pPropertyCount,
    VkLayerProperties* pProperties) {
    if (!pPropertyCount) return VK_SUCCESS;
    if (!pProperties) {
        *pPropertyCount = 1;
        return VK_SUCCESS;
    }
    if (*pPropertyCount == 0) return VK_INCOMPLETE;

    VkLayerProperties props{};
    std::strncpy(props.layerName, kLayerName, VK_MAX_EXTENSION_NAME_SIZE - 1);
    props.specVersion = VK_MAKE_API_VERSION(0, 1, 3, 0);
    props.implementationVersion = 1;
    std::strncpy(props.description, kLayerDescription, VK_MAX_DESCRIPTION_SIZE - 1);
    pProperties[0] = props;
    *pPropertyCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkEnumerateInstanceExtensionProperties(
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* /*pProperties*/) {
    if (pLayerName && std::strcmp(pLayerName, kLayerName) == 0) {
        if (pPropertyCount) *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    return VK_ERROR_LAYER_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkEnumerateDeviceLayerProperties(
    VkPhysicalDevice /*physicalDevice*/,
    uint32_t* pPropertyCount,
    VkLayerProperties* pProperties) {
    return layer_vkEnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice physicalDevice,
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    if (pLayerName && std::strcmp(pLayerName, kLayerName) == 0) {
        if (pPropertyCount) *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    auto id = mfx::DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (!id || !id->enum_dev_exts) return VK_ERROR_LAYER_NOT_PRESENT;
    return id->enum_dev_exts(physicalDevice, pLayerName, pPropertyCount, pProperties);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layer_vkGetDeviceProcAddr(
    VkDevice device,
    const char* pName) {
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkGetDeviceProcAddr);
    }

    auto dd = mfx::DispatchRegistry::instance().get_device(device);
    if (!dd || !dd->gdpa) return nullptr;

    PFN_vkVoidFunction next_fn = dd->gdpa(device, pName);
    if (!next_fn) return nullptr;

    if (PFN_vkVoidFunction hook = mfx::lookup_device_hook(pName)) {
        return hook;
    }
    return next_fn;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layer_vkGetPhysicalDeviceProcAddr(
    VkInstance instance,
    const char* pName) {
    if (!pName || instance == VK_NULL_HANDLE) return nullptr;

    auto id = mfx::DispatchRegistry::instance().get_instance(instance);
    if (!id || !id->gipa) return nullptr;

    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkCreateDevice);
    if (std::strcmp(pName, "vkEnumerateDeviceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateDeviceLayerProperties);
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateDeviceExtensionProperties);

    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0 ||
        std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0 ||
        std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0 ||
        std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormats2KHR") == 0) {
        if (id->gipa(instance, pName)) {
            return mfx::lookup_instance_hook(pName);
        }
        return nullptr;
    }

    PFN_GetPhysicalDeviceProcAddr next_gpdpa = nullptr;
    {
        std::lock_guard<std::mutex> lk(gpdpa_mutex());
        auto& m = next_gpdpa_map();
        auto it = m.find(instance);
        if (it != m.end()) next_gpdpa = it->second;
    }
    return next_gpdpa ? next_gpdpa(instance, pName) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layer_vkGetInstanceProcAddr(
    VkInstance instance,
    const char* pName) {
    if (!pName) return nullptr;

    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkGetInstanceProcAddr);
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkGetDeviceProcAddr);
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkCreateInstance);
    if (std::strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateInstanceLayerProperties);
    if (std::strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateInstanceExtensionProperties);

    if (instance == VK_NULL_HANDLE) return nullptr;

    auto id = mfx::DispatchRegistry::instance().get_instance(instance);
    if (!id || !id->gipa) return nullptr;

    if (std::strcmp(pName, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkDestroyInstance);
    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkCreateDevice);
    if (std::strcmp(pName, "vkEnumerateDeviceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateDeviceLayerProperties);
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkEnumerateDeviceExtensionProperties);

    PFN_vkVoidFunction next_fn = id->gipa(instance, pName);
    if (!next_fn) return nullptr;

    if (PFN_vkVoidFunction ihook = mfx::lookup_instance_hook(pName))
        return ihook;
    if (PFN_vkVoidFunction dhook = mfx::lookup_device_hook(pName))
        return dhook;
    return next_fn;
}

}  // namespace

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > CURRENT_LOADER_LAYER_INTERFACE_VERSION) {
        pVersionStruct->loaderLayerInterfaceVersion = CURRENT_LOADER_LAYER_INTERFACE_VERSION;
    }
    pVersionStruct->pfnGetInstanceProcAddr = layer_vkGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = layer_vkGetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = layer_vkGetPhysicalDeviceProcAddr;
    return VK_SUCCESS;
}

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return layer_vkGetInstanceProcAddr(instance, pName);
}

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    return layer_vkGetDeviceProcAddr(device, pName);
}
