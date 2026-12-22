// MetalFX-Anywhere Target 1: Drop-in libMoltenVK.dylib Proxy
// Loaded directly by Wine (winemac.drv / winevulkan) via DYLD_FALLBACK_LIBRARY_PATH
// or as a Vulkan ICD, forwarding to the real libMoltenVK.dylib while transparently
// injecting Apple MetalFX Spatial scaling.

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include "common/config.h"
#include "common/log.h"
#include "common/telemetry.h"
#include "vulkan/dispatch.h"
#include "vulkan/hooks.h"

#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

#define EXPORT_VK extern "C" __attribute__((visibility("default")))

namespace {

struct ProxyState {
    void* icd_handle = nullptr;
    std::string icd_path;
    PFN_vkGetInstanceProcAddr real_gipa = nullptr;
    PFN_vkGetDeviceProcAddr real_gdpa = nullptr;
    PFN_vkCreateInstance real_create_instance = nullptr;
    std::once_flag init_once;

    static std::string dirname_of(const std::string& path) {
        size_t slash = path.find_last_of('/');
        return (slash == std::string::npos) ? std::string() : path.substr(0, slash);
    }

    static bool is_same_file(const std::string& path, const struct stat& self_st, bool have_self) {
        if (!have_self) return false;
        struct stat st{};
        if (stat(path.c_str(), &st) != 0) return false;
        return st.st_dev == self_st.st_dev && st.st_ino == self_st.st_ino;
    }

    void ensure_init() {
        std::call_once(init_once, [this]() {
            Dl_info dli{};
            std::string self_path;
            std::string dylib_dir;
            struct stat self_st{};
            bool have_self = false;
            if (dladdr(reinterpret_cast<const void*>(&ProxyState::dirname_of), &dli) && dli.dli_fname) {
                self_path = dli.dli_fname;
                dylib_dir = dirname_of(self_path);
                if (stat(self_path.c_str(), &self_st) == 0) {
                    have_self = true;
                }
            }

            mfx::init_global_config(dylib_dir);
            const auto& cfg = mfx::global_config();
            mfx::Telemetry::instance().init(cfg.telemetry_dir, "moltenvk-proxy");

            // Must be set BEFORE dlopen() of real libMoltenVK.dylib so MoltenVK reads it on init.
            mfx::ensure_synchronous_submits_env();

            std::vector<std::string> candidates;
            if (!cfg.real_icd.empty()) {
                candidates.push_back(cfg.real_icd);
            }
            if (!dylib_dir.empty()) {
                candidates.push_back(dylib_dir + "/libMoltenVK.real.dylib");
            }
            candidates.emplace_back("/usr/local/lib/libMoltenVK.dylib");
            candidates.emplace_back("/opt/homebrew/lib/libMoltenVK.dylib");
            candidates.emplace_back("/usr/local/opt/molten-vk/lib/libMoltenVK.dylib");
            candidates.emplace_back("/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib");

            // Auto-discover bundled MoltenVK inside Sikarugir / CrossOver / Whisky
            if (const char* cx_root = std::getenv("CX_ROOT"); cx_root && cx_root[0]) {
                std::string cx(cx_root);
                candidates.push_back(cx + "/../../Frameworks/moltenvkcx/libMoltenVK.dylib");
                candidates.push_back(cx + "/../../Frameworks/libMoltenVK.dylib");
                candidates.push_back(cx + "/lib/libMoltenVK.dylib");
                candidates.push_back(cx + "/lib64/libMoltenVK.dylib");
            }
            candidates.emplace_back("/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/lib64/libMoltenVK.dylib");
            candidates.emplace_back("/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/lib/libMoltenVK.dylib");
            if (const char* home = std::getenv("HOME"); home && home[0]) {
                std::string h(home);
                candidates.push_back(h + "/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/lib64/libMoltenVK.dylib");
                candidates.push_back(h + "/Library/Application Support/com.isaacmarovitz.Whisky/Libraries/Wine/lib/libMoltenVK.dylib");
            }

            for (const auto& cand : candidates) {
                if (cand.empty()) continue;
                struct stat st{};
                if (stat(cand.c_str(), &st) != 0) continue;
                if (is_same_file(cand, self_st, have_self)) {
                    mfx::log_debug("Skipping self proxy candidate: %s", cand.c_str());
                    continue;
                }
                void* h = dlopen(cand.c_str(), RTLD_NOW | RTLD_LOCAL);
                if (h) {
                    icd_handle = h;
                    icd_path = cand;
                    break;
                } else {
                    mfx::log_warn("dlopen('%s') failed: %s", cand.c_str(), dlerror());
                }
            }

            if (!icd_handle) {
                mfx::log_error("FATAL: could not locate real libMoltenVK.dylib. Set METALFX_REAL_ICD=/path/to/libMoltenVK.dylib");
                return;
            }

            real_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                dlsym(icd_handle, "vkGetInstanceProcAddr"));
            real_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                dlsym(icd_handle, "vkGetDeviceProcAddr"));
            if (real_gipa) {
                real_create_instance = reinterpret_cast<PFN_vkCreateInstance>(
                    real_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
            }

            mfx::log_info("Initialized MoltenVK Proxy | real_icd=%s | enabled=%d output_scale=%s(%.2f) render_scale=%.2f color=%s max_fif=%u ini=%s",
                          icd_path.c_str(),
                          cfg.enabled ? 1 : 0,
                          cfg.output_scale_mode == mfx::OutputScaleMode::Auto ? "auto" : "fixed",
                          cfg.output_scale,
                          cfg.render_scale,
                          mfx::color_mode_name(cfg.color_mode),
                          cfg.max_frames_in_flight,
                          cfg.loaded_ini_path.empty() ? "<none>" : cfg.loaded_ini_path.c_str());
        });
    }
};

ProxyState& proxy_state() {
    static ProxyState st;
    return st;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (!ps.real_create_instance) return VK_ERROR_INITIALIZATION_FAILED;

    VkResult res = ps.real_create_instance(pCreateInfo, pAllocator, pInstance);
    if (res == VK_SUCCESS && pInstance && *pInstance != VK_NULL_HANDLE) {
        auto id = std::make_shared<mfx::InstanceDispatch>();
        mfx::populate_instance_dispatch(*id, *pInstance, ps.real_gipa);
        mfx::DispatchRegistry::instance().register_instance(id);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    auto& ps = proxy_state();
    ps.ensure_init();
    auto id = mfx::DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    PFN_vkCreateDevice next_cd = (id && id->create_device)
                                     ? id->create_device
                                     : reinterpret_cast<PFN_vkCreateDevice>(
                                           ps.icd_handle ? dlsym(ps.icd_handle, "vkCreateDevice") : nullptr);
    return mfx::create_device_common(
        physicalDevice, pCreateInfo, pAllocator, pDevice, next_cd, ps.real_gdpa, nullptr);
}

}  // namespace

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    }
    auto dd = mfx::DispatchRegistry::instance().get_device(device);
    PFN_vkGetDeviceProcAddr gdpa = (dd && dd->gdpa) ? dd->gdpa : ps.real_gdpa;
    if (!gdpa) return nullptr;
    PFN_vkVoidFunction real_fn = gdpa(device, pName);
    if (!real_fn) return nullptr;
    if (PFN_vkVoidFunction hook = mfx::lookup_device_hook(pName)) {
        return hook;
    }
    return real_fn;
}

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (!pName || !ps.real_gipa) return nullptr;

    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateInstance);

    PFN_vkVoidFunction real_fn = ps.real_gipa(instance, pName);
    if (!real_fn) return nullptr;

    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateDevice);
    if (PFN_vkVoidFunction hook = mfx::lookup_instance_hook(pName))
        return hook;
    if (instance != VK_NULL_HANDLE) {
        if (PFN_vkVoidFunction dhook = mfx::lookup_device_hook(pName))
            return dhook;
    }
    return real_fn;
}

// ICD loader entrypoints (allows using proxy as a Vulkan ICD too).
EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return vkGetInstanceProcAddr(instance, pName);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t* pSupportedVersion) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (ps.icd_handle) {
        auto fn = reinterpret_cast<PFN_vkNegotiateLoaderICDInterfaceVersion>(
            dlsym(ps.icd_handle, "vk_icdNegotiateLoaderICDInterfaceVersion"));
        if (fn) return fn(pSupportedVersion);
    }
    if (pSupportedVersion && *pSupportedVersion > 5) {
        *pSupportedVersion = 5;
    }
    return VK_SUCCESS;
}

// Direct exported symbols resolved via dlsym() by Wine's win32u / winemac / winevulkan.
EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                 const VkAllocationCallbacks* pAllocator,
                 VkInstance* pInstance) {
    return proxy_vkCreateInstance(pCreateInfo, pAllocator, pInstance);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    mfx::hook_vkDestroyInstance(instance, pAllocator);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(const char* pLayerName,
                                       uint32_t* pPropertyCount,
                                       VkExtensionProperties* pProperties) {
    auto& ps = proxy_state();
    ps.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        ps.real_gipa ? ps.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties") : nullptr);
    return fn ? fn(pLayerName, pPropertyCount, pProperties) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount,
                                   VkLayerProperties* pProperties) {
    auto& ps = proxy_state();
    ps.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
        ps.real_gipa ? ps.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties") : nullptr);
    return fn ? fn(pPropertyCount, pProperties) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceVersion(uint32_t* pApiVersion) {
    auto& ps = proxy_state();
    ps.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        ps.real_gipa ? ps.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion") : nullptr);
    return fn ? fn(pApiVersion) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumeratePhysicalDevices(VkInstance instance,
                           uint32_t* pPhysicalDeviceCount,
                           VkPhysicalDevice* pPhysicalDevices) {
    return mfx::hook_vkEnumeratePhysicalDevices(instance, pPhysicalDeviceCount, pPhysicalDevices);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physicalDevice,
                                    VkPhysicalDeviceMemoryProperties* pMemoryProperties) {
    auto& ps = proxy_state();
    ps.ensure_init();
    auto id = mfx::DispatchRegistry::instance().get_instance_for_phys_dev(physicalDevice);
    if (id && id->get_phys_mem_props) {
        id->get_phys_mem_props(physicalDevice, pMemoryProperties);
        return;
    }
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        ps.icd_handle ? dlsym(ps.icd_handle, "vkGetPhysicalDeviceMemoryProperties") : nullptr);
    if (fn) fn(physicalDevice, pMemoryProperties);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice physicalDevice,
                                        VkPhysicalDeviceMemoryProperties2* pMemoryProperties) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (!ps.icd_handle) return;
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>(
        dlsym(ps.icd_handle, "vkGetPhysicalDeviceMemoryProperties2KHR"));
    if (!fn) {
        fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>(
            dlsym(ps.icd_handle, "vkGetPhysicalDeviceMemoryProperties2"));
    }
    if (fn) fn(physicalDevice, pMemoryProperties);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice physicalDevice,
                                  VkPhysicalDeviceProperties2* pProperties) {
    auto& ps = proxy_state();
    ps.ensure_init();
    if (!ps.icd_handle) return;
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        dlsym(ps.icd_handle, "vkGetPhysicalDeviceProperties2KHR"));
    if (!fn) {
        fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            dlsym(ps.icd_handle, "vkGetPhysicalDeviceProperties2"));
    }
    if (fn) fn(physicalDevice, pProperties);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMetalSurfaceEXT(VkInstance instance,
                        const VkMetalSurfaceCreateInfoEXT* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface) {
    return mfx::hook_vkCreateMetalSurfaceEXT(instance, pCreateInfo, pAllocator, pSurface);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMacOSSurfaceMVK(VkInstance instance,
                        const VkMacOSSurfaceCreateInfoMVK* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface) {
    return mfx::hook_vkCreateMacOSSurfaceMVK(instance, pCreateInfo, pAllocator, pSurface);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkDestroySurfaceKHR(VkInstance instance,
                    VkSurfaceKHR surface,
                    const VkAllocationCallbacks* pAllocator) {
    mfx::hook_vkDestroySurfaceKHR(instance, surface, pAllocator);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physicalDevice,
                                          VkSurfaceKHR surface,
                                          VkSurfaceCapabilitiesKHR* pSurfaceCapabilities) {
    return mfx::hook_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        physicalDevice, surface, pSurfaceCapabilities);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physicalDevice,
                                           const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
                                           VkSurfaceCapabilities2KHR* pSurfaceCapabilities) {
    return mfx::hook_vkGetPhysicalDeviceSurfaceCapabilities2KHR(
        physicalDevice, pSurfaceInfo, pSurfaceCapabilities);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice physicalDevice,
                                     VkSurfaceKHR surface,
                                     uint32_t* pSurfaceFormatCount,
                                     VkSurfaceFormatKHR* pSurfaceFormats) {
    return mfx::hook_vkGetPhysicalDeviceSurfaceFormatsKHR(
        physicalDevice, surface, pSurfaceFormatCount, pSurfaceFormats);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice physicalDevice,
                                      const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
                                      uint32_t* pSurfaceFormatCount,
                                      VkSurfaceFormat2KHR* pSurfaceFormats) {
    return mfx::hook_vkGetPhysicalDeviceSurfaceFormats2KHR(
        physicalDevice, pSurfaceInfo, pSurfaceFormatCount, pSurfaceFormats);
}
