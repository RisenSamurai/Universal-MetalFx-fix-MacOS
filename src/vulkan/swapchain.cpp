#include "swapchain.h"
#include "../common/config.h"
#include "../common/log.h"
#include "../common/telemetry.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mfx {
namespace {

inline uint32_t align2_u32(uint32_t v) {
    return std::max<uint32_t>(2u, (v + 1u) & ~1u);
}

uint32_t find_device_local_mem_type(const DeviceDispatch& dd, uint32_t type_bits) {
    auto id = dd.instance_dispatch;
    if (!id || !id->get_phys_mem_props || dd.physical_device == VK_NULL_HANDLE) return 0;

    VkPhysicalDeviceMemoryProperties mp{};
    id->get_phys_mem_props(dd.physical_device, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            return i;
        }
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (type_bits & (1u << i)) return i;
    }
    return 0;
}

bool create_exported_vk_image(const DeviceDispatch& dd,
                              VkFormat format,
                              uint32_t w,
                              uint32_t h,
                              uint32_t array_layers,
                              VkImageUsageFlags usage,
                              VkSharingMode sharing_mode,
                              uint32_t qf_count,
                              const uint32_t* qf_indices,
                              VkImage* out_img,
                              VkDeviceMemory* out_mem,
                              void** out_mtl_tex) {
    VkExportMetalObjectCreateInfoEXT exp_tex{};
    exp_tex.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
    exp_tex.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &exp_tex;
    ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = array_layers ? array_layers : 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = sharing_mode;
    ici.queueFamilyIndexCount = qf_count;
    ici.pQueueFamilyIndices = qf_indices;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    if (dd.create_image(dd.device, &ici, nullptr, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) {
        return false;
    }

    VkMemoryRequirements req{};
    dd.get_image_memory_requirements(dd.device, img, &req);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_device_local_mem_type(dd, req.memoryTypeBits);

    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (dd.allocate_memory(dd.device, &mai, nullptr, &mem) != VK_SUCCESS || mem == VK_NULL_HANDLE) {
        dd.destroy_image(dd.device, img, nullptr);
        return false;
    }

    if (dd.bind_image_memory(dd.device, img, mem, 0) != VK_SUCCESS) {
        dd.destroy_image(dd.device, img, nullptr);
        dd.free_memory(dd.device, mem, nullptr);
        return false;
    }

    VkExportMetalTextureInfoEXT tinfo{};
    tinfo.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT;
    tinfo.image = img;
    tinfo.plane = VK_IMAGE_ASPECT_COLOR_BIT;
    VkExportMetalObjectsInfoEXT objs{};
    objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    objs.pNext = &tinfo;
    dd.export_metal_objects(dd.device, &objs);
    if (!tinfo.mtlTexture) {
        dd.destroy_image(dd.device, img, nullptr);
        dd.free_memory(dd.device, mem, nullptr);
        return false;
    }

    *out_img = img;
    *out_mem = mem;
    *out_mtl_tex = tinfo.mtlTexture;
    return true;
}

bool device_can_run_metalfx(const DeviceDispatch& dd) {
    return dd.has_metal_objects && dd.mtl_device && dd.export_metal_objects &&
           dd.create_image && dd.destroy_image && dd.get_image_memory_requirements &&
           dd.allocate_memory && dd.free_memory && dd.bind_image_memory &&
           dd.create_command_pool && dd.destroy_command_pool &&
           dd.allocate_command_buffers && dd.reset_command_buffer &&
           dd.begin_command_buffer && dd.end_command_buffer &&
           dd.cmd_pipeline_barrier && dd.cmd_copy_image && dd.cmd_blit_image &&
           dd.create_semaphore && dd.destroy_semaphore &&
           dd.create_fence && dd.destroy_fence &&
           dd.reset_fences && dd.wait_for_fences &&
           dd.queue_submit && dd.queue_present &&
           dd.get_swapchain_images && dd.acquire_next_image;
}

void compute_target_extent(const DeviceDispatch& dd,
                           VkSurfaceKHR surface,
                           uint32_t render_w,
                           uint32_t render_h,
                           uint32_t* out_target_w,
                           uint32_t* out_target_h,
                           bool* out_needs_layer_scale,
                           double* out_bounds_w,
                           double* out_bounds_h) {
    const auto& cfg = global_config();
    float eff_scale = (cfg.output_scale_mode == OutputScaleMode::Auto)
                          ? recommended_output_scale(dd.mtl_device)
                          : cfg.output_scale;

    SurfaceMetrics sm{};
    const bool have_metrics = get_surface_metrics(surface, &sm);
    uint32_t native_w = 0, native_h = 0;
    const bool have_native = DispatchRegistry::instance().get_surface_native_extent(surface, &native_w, &native_h);

    uint32_t target_w = render_w;
    uint32_t target_h = render_h;
    bool needs_layer_scale = false;
    double bounds_w = 0.0;
    double bounds_h = 0.0;

    if (have_metrics && sm.bounds_w >= 32.0 && sm.bounds_h >= 32.0) {
        bounds_w = sm.bounds_w;
        bounds_h = sm.bounds_h;
        const bool already_hidpi = (sm.contents_scale > 1.05);
        if (already_hidpi && !cfg.output_scale_explicit) {
            // Native macOS Retina app: keep native physical Retina extent (upscales when render_scale < 1.0).
            if (have_native && native_w >= 64 && native_h >= 64) {
                target_w = native_w;
                target_h = native_h;
            } else {
                target_w = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(sm.bounds_w * sm.contents_scale)));
                target_h = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(sm.bounds_h * sm.contents_scale)));
            }
            needs_layer_scale = false;
        } else {
            // Wine (1x CAMetalLayer) or explicit output_scale override:
            // Match exact bounds * eff_scale (without forcing even rounding that disagrees with CoreAnimation
            // by 1px and triggers VK_SUBOPTIMAL_KHR swapchain recreation loops in DXVK).
            target_w = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(sm.bounds_w * eff_scale)));
            target_h = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(sm.bounds_h * eff_scale)));
            needs_layer_scale = (target_w != sm.drawable_w || target_h != sm.drawable_h);
        }
    } else if (have_native && native_w >= 64 && native_h >= 64) {
        target_w = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(native_w) * eff_scale)));
        target_h = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(native_h) * eff_scale)));
        needs_layer_scale = true;
    } else {
        target_w = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(render_w) * eff_scale)));
        target_h = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(render_h) * eff_scale)));
        needs_layer_scale = true;
    }

    *out_target_w = target_w;
    *out_target_h = target_h;
    *out_needs_layer_scale = needs_layer_scale;
    *out_bounds_w = bounds_w;
    *out_bounds_h = bounds_h;
}

}  // namespace

SwapchainManager& SwapchainManager::instance() {
    static SwapchainManager mgr;
    return mgr;
}

std::shared_ptr<VirtualSwapchain> SwapchainManager::find_virtual(VkSwapchainKHR swapchain) {
    if (swapchain == VK_NULL_HANDLE) return nullptr;
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = swapchains_.find(swapchain);
    return (it != swapchains_.end()) ? it->second : nullptr;
}

void SwapchainManager::destroy_virtual_resources(const std::shared_ptr<DeviceDispatch>& dd,
                                                 VirtualSwapchain& vsc,
                                                 const VkAllocationCallbacks* pAllocator,
                                                 bool destroy_real_swapchain) {
    if (vsc.mfx) {
        destroy_scaler(vsc.mfx);
        vsc.mfx = nullptr;
    }
    if (dd) {
        for (VkFence f : vsc.copy_fences) {
            if (f != VK_NULL_HANDLE && dd->destroy_fence) {
                dd->destroy_fence(dd->device, f, nullptr);
            }
        }
        for (VkSemaphore s : vsc.real_acquire_sems) {
            if (s != VK_NULL_HANDLE && dd->destroy_semaphore) {
                dd->destroy_semaphore(dd->device, s, nullptr);
            }
        }
        for (VkSemaphore s : vsc.real_present_sems) {
            if (s != VK_NULL_HANDLE && dd->destroy_semaphore) {
                dd->destroy_semaphore(dd->device, s, nullptr);
            }
        }
        if (vsc.copy_pool != VK_NULL_HANDLE && dd->destroy_command_pool) {
            dd->destroy_command_pool(dd->device, vsc.copy_pool, nullptr);
            vsc.copy_pool = VK_NULL_HANDLE;
        }
        for (VkImage img : vsc.upscaled_images) {
            if (img != VK_NULL_HANDLE && dd->destroy_image) {
                dd->destroy_image(dd->device, img, nullptr);
            }
        }
        for (VkDeviceMemory mem : vsc.upscaled_memories) {
            if (mem != VK_NULL_HANDLE && dd->free_memory) {
                dd->free_memory(dd->device, mem, nullptr);
            }
        }
        for (VkImage img : vsc.images) {
            if (img != VK_NULL_HANDLE && dd->destroy_image) {
                dd->destroy_image(dd->device, img, nullptr);
            }
        }
        for (VkDeviceMemory mem : vsc.memories) {
            if (mem != VK_NULL_HANDLE && dd->free_memory) {
                dd->free_memory(dd->device, mem, nullptr);
            }
        }
        if (destroy_real_swapchain && vsc.real_swapchain != VK_NULL_HANDLE && dd->destroy_swapchain) {
            dd->destroy_swapchain(dd->device, vsc.real_swapchain, pAllocator);
            vsc.real_swapchain = VK_NULL_HANDLE;
        }
    }
    vsc.copy_fences.clear();
    vsc.real_acquire_sems.clear();
    vsc.real_present_sems.clear();
    vsc.copy_cmds.clear();
    vsc.upscaled_images.clear();
    vsc.upscaled_memories.clear();
    vsc.upscaled_layouts.clear();
    vsc.images.clear();
    vsc.memories.clear();
    vsc.real_images.clear();
}

VkResult SwapchainManager::create_swapchain(const std::shared_ptr<DeviceDispatch>& dd,
                                            const VkSwapchainCreateInfoKHR* pCreateInfo,
                                            const VkAllocationCallbacks* pAllocator,
                                            VkSwapchainKHR* pSwapchain) {
    if (!dd || !dd->create_swapchain) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pCreateInfo || !pSwapchain) {
        return dd->create_swapchain(dd->device, pCreateInfo, pAllocator, pSwapchain);
    }

    const auto& cfg = global_config();
    const uint32_t render_w = pCreateInfo->imageExtent.width;
    const uint32_t render_h = pCreateInfo->imageExtent.height;

    if (cfg.enabled &&
        device_can_run_metalfx(*dd) &&
        has_surface(pCreateInfo->surface) &&
        is_supported_vk_format(pCreateInfo->imageFormat) &&
        render_w >= 64 && render_h >= 64) {

        uint32_t target_w = 0, target_h = 0;
        bool needs_layer_scale = false;
        double bounds_w = 0.0, bounds_h = 0.0;
        compute_target_extent(*dd, pCreateInfo->surface, render_w, render_h,
                              &target_w, &target_h, &needs_layer_scale,
                              &bounds_w, &bounds_h);

        if (target_w >= render_w && target_h >= render_h &&
            (target_w > render_w || target_h > render_h)) {

            if (needs_layer_scale) {
                prepare_layer_scale(pCreateInfo->surface, target_w, target_h);
            }

            // Query real driver surface capabilities: clamp ONLY to [minImageExtent, maxImageExtent],
            // never overwrite Retina target_w/target_h with Wine's 1x currentExtent!
            uint32_t real_w = target_w;
            uint32_t real_h = target_h;
            VkImageUsageFlags real_supported_usage =
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

            auto id = dd->instance_dispatch;
            if (id && id->get_surface_caps) {
                VkSurfaceCapabilitiesKHR real_caps{};
                if (id->get_surface_caps(dd->physical_device, pCreateInfo->surface, &real_caps) == VK_SUCCESS) {
                    if (real_caps.maxImageExtent.width > 0 && real_caps.maxImageExtent.height > 0) {
                        real_w = std::clamp(real_w, real_caps.minImageExtent.width, real_caps.maxImageExtent.width);
                        real_h = std::clamp(real_h, real_caps.minImageExtent.height, real_caps.maxImageExtent.height);
                    }
                    real_supported_usage = real_caps.supportedUsageFlags;
                }
            }

            // MTLFXSpatialScaler supports up to 3x per axis.
            const uint32_t out_w = std::min<uint32_t>(real_w, render_w * 3u);
            const uint32_t out_h = std::min<uint32_t>(real_h, render_h * 3u);
            const bool can_transfer_dst = (real_supported_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;

            if (can_transfer_dst &&
                out_w >= render_w && out_h >= render_h &&
                (out_w > render_w || out_h > render_h)) {

                const uint32_t ring_size = std::clamp<uint32_t>(cfg.max_frames_in_flight, 1u, 3u);
                const uint32_t img_count = std::max<uint32_t>({3u, pCreateInfo->minImageCount, ring_size + 1u});

                auto vsc = std::make_shared<VirtualSwapchain>();
                vsc->device = dd->device;
                vsc->surface = pCreateInfo->surface;
                vsc->ring_size = ring_size;
                vsc->copy_queue_family = dd->graphics_queue_family;
                vsc->render_w = render_w;
                vsc->render_h = render_h;
                vsc->out_w = out_w;
                vsc->out_h = out_h;
                vsc->real_w = real_w;
                vsc->real_h = real_h;
                vsc->created_bounds_w = bounds_w;
                vsc->created_bounds_h = bounds_h;

                bool ok = true;

                // 1. Create REAL MoltenVK swapchain at real_w x real_h.
                // Because external handle == real_swapchain, pCreateInfo->oldSwapchain is already a real handle.
                VkSwapchainCreateInfoKHR real_ci = *pCreateInfo;
                real_ci.imageExtent = {real_w, real_h};
                real_ci.imageUsage = (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) &
                                     real_supported_usage;
                if ((real_ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
                    ok = false;
                }
                if (ok) {
                    VkResult sc_res = dd->create_swapchain(dd->device, &real_ci, pAllocator, &vsc->real_swapchain);
                    if (sc_res != VK_SUCCESS || vsc->real_swapchain == VK_NULL_HANDLE) {
                        log_warn("Real vkCreateSwapchainKHR(%ux%u) failed (res=%d); falling back to native",
                                 real_w, real_h, static_cast<int>(sc_res));
                        ok = false;
                    }
                }

                if (ok) {
                    uint32_t rcount = 0;
                    if (dd->get_swapchain_images(dd->device, vsc->real_swapchain, &rcount, nullptr) != VK_SUCCESS ||
                        rcount == 0) {
                        ok = false;
                    } else {
                        vsc->real_images.resize(rcount);
                        if (dd->get_swapchain_images(dd->device, vsc->real_swapchain, &rcount,
                                                     vsc->real_images.data()) != VK_SUCCESS) {
                            ok = false;
                        }
                    }
                }

                // 2. Create offscreen render-resolution VkImages (handed to game) + export MTLTextures.
                std::vector<void*> src_mtl_textures;
                src_mtl_textures.reserve(img_count);
                VkImageUsageFlags src_usage = pCreateInfo->imageUsage |
                                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                for (uint32_t i = 0; ok && i < img_count; ++i) {
                    VkImage img = VK_NULL_HANDLE;
                    VkDeviceMemory mem = VK_NULL_HANDLE;
                    void* mtl_tex = nullptr;
                    if (!create_exported_vk_image(*dd, pCreateInfo->imageFormat,
                                                  render_w, render_h, pCreateInfo->imageArrayLayers,
                                                  src_usage, pCreateInfo->imageSharingMode,
                                                  pCreateInfo->queueFamilyIndexCount,
                                                  pCreateInfo->pQueueFamilyIndices,
                                                  &img, &mem, &mtl_tex)) {
                        ok = false;
                        break;
                    }
                    vsc->images.push_back(img);
                    vsc->memories.push_back(mem);
                    src_mtl_textures.push_back(mtl_tex);
                }

                // 3. Create per-ring Private upscaled VkImages at out_w x out_h (MetalFX writes directly here).
                // For _SRGB formats when out == real (vkCmdCopyImage), non-sRGB equivalent format allows
                // legal VK_IMAGE_USAGE_STORAGE_BIT under Vulkan Validation Layers with zero-cost Metal view.
                VkFormat up_fmt = pCreateInfo->imageFormat;
                VkImageUsageFlags up_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                             VK_IMAGE_USAGE_SAMPLED_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                if (id && id->get_phys_format_props) {
                    VkFormatProperties fp{};
                    id->get_phys_format_props(dd->physical_device, up_fmt, &fp);
                    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
                        up_usage |= VK_IMAGE_USAGE_STORAGE_BIT;
                    } else if (is_srgb_vk_format(up_fmt) && out_w == real_w && out_h == real_h) {
                        VkFormat unorm_fmt = non_srgb_equivalent(up_fmt);
                        VkFormatProperties ufp{};
                        id->get_phys_format_props(dd->physical_device, unorm_fmt, &ufp);
                        if (ufp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
                            up_fmt = unorm_fmt;
                            up_usage |= VK_IMAGE_USAGE_STORAGE_BIT;
                        }
                    }
                } else if (!is_srgb_vk_format(up_fmt)) {
                    up_usage |= VK_IMAGE_USAGE_STORAGE_BIT;
                }

                std::vector<void*> dst_mtl_textures;
                dst_mtl_textures.reserve(ring_size);
                for (uint32_t i = 0; ok && i < ring_size; ++i) {
                    VkImage img = VK_NULL_HANDLE;
                    VkDeviceMemory mem = VK_NULL_HANDLE;
                    void* mtl_tex = nullptr;
                    if (!create_exported_vk_image(*dd, up_fmt,
                                                  out_w, out_h, 1, up_usage,
                                                  VK_SHARING_MODE_EXCLUSIVE, 0, nullptr,
                                                  &img, &mem, &mtl_tex)) {
                        ok = false;
                        break;
                    }
                    vsc->upscaled_images.push_back(img);
                    vsc->upscaled_memories.push_back(mem);
                    vsc->upscaled_layouts.push_back(VK_IMAGE_LAYOUT_UNDEFINED);
                    dst_mtl_textures.push_back(mtl_tex);
                }

                // 4. Create copy command pool, per-ring command buffers, fences, semaphores.
                if (ok) {
                    VkCommandPoolCreateInfo cpci{};
                    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                    cpci.queueFamilyIndex = vsc->copy_queue_family;
                    if (dd->create_command_pool(dd->device, &cpci, nullptr, &vsc->copy_pool) != VK_SUCCESS) {
                        ok = false;
                    }
                }
                if (ok) {
                    vsc->copy_cmds.resize(ring_size, VK_NULL_HANDLE);
                    VkCommandBufferAllocateInfo cbai{};
                    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                    cbai.commandPool = vsc->copy_pool;
                    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                    cbai.commandBufferCount = ring_size;
                    if (dd->allocate_command_buffers(dd->device, &cbai, vsc->copy_cmds.data()) != VK_SUCCESS) {
                        ok = false;
                    } else if (dd->set_device_loader_data) {
                        for (VkCommandBuffer cb : vsc->copy_cmds) {
                            dd->set_device_loader_data(dd->device, cb);
                        }
                    }
                }
                if (ok) {
                    vsc->copy_fences.resize(ring_size, VK_NULL_HANDLE);
                    vsc->real_acquire_sems.resize(ring_size, VK_NULL_HANDLE);
                    vsc->real_present_sems.resize(ring_size, VK_NULL_HANDLE);
                    for (uint32_t i = 0; i < ring_size; ++i) {
                        VkFenceCreateInfo fci{};
                        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                        VkSemaphoreCreateInfo sci{};
                        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
                        if (dd->create_fence(dd->device, &fci, nullptr, &vsc->copy_fences[i]) != VK_SUCCESS ||
                            dd->create_semaphore(dd->device, &sci, nullptr, &vsc->real_acquire_sems[i]) != VK_SUCCESS ||
                            dd->create_semaphore(dd->device, &sci, nullptr, &vsc->real_present_sems[i]) != VK_SUCCESS) {
                            ok = false;
                            break;
                        }
                    }
                }

                // 5. Create MTLFXSpatialScaler targeting per-ring upscaled Private MTLTextures.
                if (ok) {
                    vsc->mfx = create_scaler(dd->mtl_device,
                                             render_w, render_h,
                                             out_w, out_h,
                                             pCreateInfo->imageFormat,
                                             pCreateInfo->imageColorSpace,
                                             cfg.color_mode,
                                             img_count, src_mtl_textures.data(),
                                             ring_size, dst_mtl_textures.data());
                    if (vsc->mfx) {
                        VkSwapchainKHR handle = vsc->real_swapchain;
                        {
                            std::lock_guard<std::mutex> lk(mutex_);
                            swapchains_[handle] = vsc;
                        }
                        *pSwapchain = handle;
                        Telemetry::instance().record_swapchain(render_w, render_h, out_w, out_h,
                                                               real_w, real_h, true);
                        log_info("vkCreateSwapchainKHR [MetalFX]: render=%ux%u -> mfx=%ux%u -> real=%ux%u "
                                 "fmt=%d cs=%d mode=%d srcImgs=%u ring=%u",
                                 render_w, render_h, out_w, out_h, real_w, real_h,
                                 static_cast<int>(pCreateInfo->imageFormat),
                                 static_cast<int>(pCreateInfo->imageColorSpace),
                                 static_cast<int>(pCreateInfo->presentMode),
                                 img_count, ring_size);
                        return VK_SUCCESS;
                    }
                }

                // Clean up and fall back to native swapchain safely.
                // If real_swapchain was already created using pCreateInfo->oldSwapchain, that oldSwapchain
                // is now retired and must not be reused in the fallback call.
                const bool consumed_old = (vsc->real_swapchain != VK_NULL_HANDLE &&
                                           pCreateInfo->oldSwapchain != VK_NULL_HANDLE);
                destroy_virtual_resources(dd, *vsc, pAllocator, true);
                log_warn("Falling back to native VkSwapchainKHR for %ux%u (target=%ux%u fmt=%d)",
                         render_w, render_h, real_w, real_h, static_cast<int>(pCreateInfo->imageFormat));
                if (consumed_old) {
                    VkSwapchainCreateInfoKHR fallback_ci = *pCreateInfo;
                    fallback_ci.oldSwapchain = VK_NULL_HANDLE;
                    VkResult fres = dd->create_swapchain(dd->device, &fallback_ci, pAllocator, pSwapchain);
                    if (fres == VK_SUCCESS) {
                        Telemetry::instance().record_swapchain(render_w, render_h, render_w, render_h,
                                                               render_w, render_h, false);
                    }
                    return fres;
                }
            }
        } else {
            log_debug("Skipping MetalFX for %ux%u (target=%ux%u): no upscale needed",
                      render_w, render_h, target_w, target_h);
        }
    }

    VkResult res = dd->create_swapchain(dd->device, pCreateInfo, pAllocator, pSwapchain);
    if (res == VK_SUCCESS) {
        Telemetry::instance().record_swapchain(render_w, render_h, render_w, render_h,
                                               render_w, render_h, false);
        log_info("vkCreateSwapchainKHR [Native]: %ux%u fmt=%d cs=%d mode=%d images=%u",
                 render_w, render_h,
                 static_cast<int>(pCreateInfo->imageFormat),
                 static_cast<int>(pCreateInfo->imageColorSpace),
                 static_cast<int>(pCreateInfo->presentMode),
                 pCreateInfo->minImageCount);
    }
    return res;
}

void SwapchainManager::destroy_swapchain(const std::shared_ptr<DeviceDispatch>& dd,
                                         VkSwapchainKHR swapchain,
                                         const VkAllocationCallbacks* pAllocator) {
    if (swapchain == VK_NULL_HANDLE) return;

    std::shared_ptr<VirtualSwapchain> vsc;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto it = swapchains_.find(swapchain);
        if (it != swapchains_.end()) {
            vsc = it->second;
            swapchains_.erase(it);
        }
    }

    if (vsc) {
        std::lock_guard<std::mutex> plk(vsc->present_mutex);
        if (dd && dd->device_wait_idle) {
            dd->device_wait_idle(dd->device);
        }
        destroy_virtual_resources(dd, *vsc, pAllocator, true);
        return;
    }

    if (dd && dd->destroy_swapchain) {
        dd->destroy_swapchain(dd->device, swapchain, pAllocator);
    }
}

void SwapchainManager::cleanup_device_swapchains(const std::shared_ptr<DeviceDispatch>& dd) {
    if (!dd) return;
    std::vector<std::shared_ptr<VirtualSwapchain>> owned;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (auto it = swapchains_.begin(); it != swapchains_.end();) {
            if (it->second && it->second->device == dd->device) {
                owned.push_back(it->second);
                it = swapchains_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!owned.empty() && dd->device_wait_idle) {
        dd->device_wait_idle(dd->device);
    }
    for (auto& vsc : owned) {
        std::lock_guard<std::mutex> plk(vsc->present_mutex);
        destroy_virtual_resources(dd, *vsc, nullptr, true);
    }
}

VkResult SwapchainManager::get_swapchain_images(const std::shared_ptr<DeviceDispatch>& dd,
                                                VkSwapchainKHR swapchain,
                                                uint32_t* pSwapchainImageCount,
                                                VkImage* pSwapchainImages) {
    auto vsc = find_virtual(swapchain);
    if (vsc) {
        if (!pSwapchainImageCount) return VK_SUCCESS;
        const auto& imgs = vsc->images;
        if (!pSwapchainImages) {
            *pSwapchainImageCount = static_cast<uint32_t>(imgs.size());
            return VK_SUCCESS;
        }
        const uint32_t to_copy = std::min<uint32_t>(*pSwapchainImageCount,
                                                    static_cast<uint32_t>(imgs.size()));
        std::memcpy(pSwapchainImages, imgs.data(), to_copy * sizeof(VkImage));
        *pSwapchainImageCount = to_copy;
        return (to_copy < imgs.size()) ? VK_INCOMPLETE : VK_SUCCESS;
    }
    if (!dd || !dd->get_swapchain_images) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->get_swapchain_images(dd->device, swapchain, pSwapchainImageCount, pSwapchainImages);
}

VkResult SwapchainManager::acquire_virtual(const std::shared_ptr<DeviceDispatch>& dd,
                                           const std::shared_ptr<VirtualSwapchain>& vsc,
                                           VkSemaphore semaphore,
                                           VkFence fence,
                                           uint32_t* pImageIndex) {
    std::lock_guard<std::mutex> plk(vsc->present_mutex);

    // Low-latency frame pacing: wait on copy_fences[ring_idx % ring_size] so CPU never
    // queues more than max_frames_in_flight frames ahead of GPU (prevents WindowServer input lag).
    if (dd && dd->wait_for_fences && vsc->ring_size > 0) {
        const uint32_t r = vsc->ring_idx % vsc->ring_size;
        if (r < vsc->copy_fences.size() && vsc->copy_fences[r] != VK_NULL_HANDLE) {
            dd->wait_for_fences(vsc->device, 1, &vsc->copy_fences[r], VK_TRUE, 2000000000ULL);
        }
    }

    const uint32_t idx = acquire_slot(vsc->mfx);
    if (pImageIndex) *pImageIndex = idx;

    if (dd && dd->queue_submit && dd->primary_queue != VK_NULL_HANDLE &&
        (semaphore != VK_NULL_HANDLE || fence != VK_NULL_HANDLE)) {
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (semaphore != VK_NULL_HANDLE) {
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &semaphore;
        }
        dd->queue_submit(dd->primary_queue, 1, &si, fence);
    }
    return VK_SUCCESS;
}

VkResult SwapchainManager::acquire_next_image(const std::shared_ptr<DeviceDispatch>& dd,
                                              VkSwapchainKHR swapchain,
                                              uint64_t timeout,
                                              VkSemaphore semaphore,
                                              VkFence fence,
                                              uint32_t* pImageIndex) {
    auto vsc = find_virtual(swapchain);
    if (vsc && vsc->mfx) {
        return acquire_virtual(dd, vsc, semaphore, fence, pImageIndex);
    }
    if (!dd || !dd->acquire_next_image) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->acquire_next_image(dd->device, swapchain, timeout, semaphore, fence, pImageIndex);
}

VkResult SwapchainManager::acquire_next_image2(const std::shared_ptr<DeviceDispatch>& dd,
                                               const VkAcquireNextImageInfoKHR* pAcquireInfo,
                                               uint32_t* pImageIndex) {
    if (pAcquireInfo) {
        auto vsc = find_virtual(pAcquireInfo->swapchain);
        if (vsc && vsc->mfx) {
            return acquire_virtual(dd, vsc, pAcquireInfo->semaphore, pAcquireInfo->fence, pImageIndex);
        }
    }
    if (!dd || !dd->acquire_next_image2) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->acquire_next_image2(dd->device, pAcquireInfo, pImageIndex);
}

VkResult SwapchainManager::present_virtual_single(const std::shared_ptr<DeviceDispatch>& dd,
                                                  const std::shared_ptr<VirtualSwapchain>& vsc,
                                                  VkQueue queue,
                                                  uint32_t image_index,
                                                  uint32_t wait_sem_count,
                                                  const VkSemaphore* wait_sems,
                                                  bool* out_upscaled) {
    *out_upscaled = false;
    std::lock_guard<std::mutex> plk(vsc->present_mutex);

    // 1. Consume application's wait semaphores on the present queue.
    if (dd->queue_submit && wait_sem_count > 0 && wait_sems) {
        std::vector<VkPipelineStageFlags> stages(wait_sem_count, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkSubmitInfo wait_si{};
        wait_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        wait_si.waitSemaphoreCount = wait_sem_count;
        wait_si.pWaitSemaphores = wait_sems;
        wait_si.pWaitDstStageMask = stages.data();
        dd->queue_submit(queue, 1, &wait_si, VK_NULL_HANDLE);
    }

    const uint32_t r = (vsc->ring_idx++) % vsc->ring_size;
    dd->wait_for_fences(vsc->device, 1, &vsc->copy_fences[r], VK_TRUE, 2000000000ULL);
    dd->reset_fences(vsc->device, 1, &vsc->copy_fences[r]);

    // 2. Encode Apple MTLFXSpatialScaler (src[image_index] -> upscaled_images[r]) on driver's MTLCommandQueue.
    void* mtl_q = get_or_export_mtl_queue(*dd, queue);
    const bool mfx_ok = encode_upscale(vsc->mfx, image_index, r, mtl_q);

    // 3. Acquire a real MoltenVK swapchain image, copy/blit upscaled_images[r] -> real_images[real_idx],
    //    and invoke native dd->queue_present.
    uint32_t real_idx = 0;
    VkResult acq_res = dd->acquire_next_image(
        vsc->device, vsc->real_swapchain, UINT64_MAX,
        vsc->real_acquire_sems[r], VK_NULL_HANDLE, &real_idx);

    if ((acq_res != VK_SUCCESS && acq_res != VK_SUBOPTIMAL_KHR) || real_idx >= vsc->real_images.size()) {
        // Re-signal fence so the next ring wrap never hangs.
        VkSubmitInfo empty_si{};
        empty_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        dd->queue_submit(queue, 1, &empty_si, vsc->copy_fences[r]);
        return (acq_res == VK_ERROR_OUT_OF_DATE_KHR) ? VK_ERROR_OUT_OF_DATE_KHR : acq_res;
    }

    VkCommandBuffer cmd = vsc->copy_cmds[r];
    dd->reset_command_buffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    dd->begin_command_buffer(cmd, &bi);

    VkImageMemoryBarrier pre[2]{};
    pre[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    pre[0].oldLayout = vsc->upscaled_layouts[r];
    pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].image = vsc->upscaled_images[r];
    pre[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    pre[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[1].srcAccessMask = 0;
    pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].image = vsc->real_images[real_idx];
    pre[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    dd->cmd_pipeline_barrier(cmd,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 2, pre);
    vsc->upscaled_layouts[r] = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    if (vsc->out_w == vsc->real_w && vsc->out_h == vsc->real_h) {
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {vsc->out_w, vsc->out_h, 1};
        dd->cmd_copy_image(cmd,
                           vsc->upscaled_images[r], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           vsc->real_images[real_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1, &region);
    } else {
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(vsc->out_w), static_cast<int32_t>(vsc->out_h), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(vsc->real_w), static_cast<int32_t>(vsc->real_h), 1};
        dd->cmd_blit_image(cmd,
                           vsc->upscaled_images[r], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           vsc->real_images[real_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1, &blit, VK_FILTER_LINEAR);
    }

    VkImageMemoryBarrier post{};
    post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post.dstAccessMask = 0;
    post.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    post.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post.image = vsc->real_images[real_idx];
    post.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    dd->cmd_pipeline_barrier(cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &post);

    dd->end_command_buffer(cmd);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo copy_si{};
    copy_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    copy_si.waitSemaphoreCount = 1;
    copy_si.pWaitSemaphores = &vsc->real_acquire_sems[r];
    copy_si.pWaitDstStageMask = &wait_stage;
    copy_si.commandBufferCount = 1;
    copy_si.pCommandBuffers = &cmd;
    copy_si.signalSemaphoreCount = 1;
    copy_si.pSignalSemaphores = &vsc->real_present_sems[r];
    dd->queue_submit(queue, 1, &copy_si, vsc->copy_fences[r]);

    VkPresentInfoKHR real_pi{};
    real_pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    real_pi.waitSemaphoreCount = 1;
    real_pi.pWaitSemaphores = &vsc->real_present_sems[r];
    real_pi.swapchainCount = 1;
    real_pi.pSwapchains = &vsc->real_swapchain;
    real_pi.pImageIndices = &real_idx;

    VkResult pres_res = dd->queue_present(queue, &real_pi);
    if (mfx_ok && (pres_res == VK_SUCCESS || pres_res == VK_SUBOPTIMAL_KHR)) {
        *out_upscaled = true;
    }

    VkResult final_res = (pres_res == VK_SUCCESS && acq_res == VK_SUBOPTIMAL_KHR)
                             ? VK_SUBOPTIMAL_KHR
                             : pres_res;
    if (final_res == VK_SUBOPTIMAL_KHR && vsc->created_bounds_w > 0.0 && vsc->created_bounds_h > 0.0) {
        SurfaceMetrics cur{};
        if (get_surface_metrics(vsc->surface, &cur) &&
            std::fabs(cur.bounds_w - vsc->created_bounds_w) < 1.0 &&
            std::fabs(cur.bounds_h - vsc->created_bounds_h) < 1.0) {
            // Window logical bounds did not change; re-sync CAMetalLayer scale if winemac.drv reset it,
            // and absorb spurious VK_SUBOPTIMAL_KHR so DXVK doesn't recreate the swapchain every frame.
            if (cur.drawable_w != vsc->real_w || cur.drawable_h != vsc->real_h) {
                log_debug("Re-syncing CAMetalLayer drawableSize (%ux%u -> %ux%u) after spurious SUBOPTIMAL",
                          cur.drawable_w, cur.drawable_h, vsc->real_w, vsc->real_h);
                prepare_layer_scale(vsc->surface, vsc->real_w, vsc->real_h);
            }
            return VK_SUCCESS;
        }
        log_debug("Propagating VK_SUBOPTIMAL_KHR due to real window resize (%.0fx%.0f -> %.0fx%.0f)",
                  vsc->created_bounds_w, vsc->created_bounds_h, cur.bounds_w, cur.bounds_h);
    }
    return final_res;
}

VkResult SwapchainManager::queue_present(const std::shared_ptr<DeviceDispatch>& dd,
                                         VkQueue queue,
                                         const VkPresentInfoKHR* pPresentInfo) {
    if (!dd || !dd->queue_present) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pPresentInfo || pPresentInfo->swapchainCount == 0 ||
        !pPresentInfo->pSwapchains || !pPresentInfo->pImageIndices) {
        return dd->queue_present(queue, pPresentInfo);
    }

    // Fast path: check if any swapchain in this present is virtual.
    bool any_virtual = false;
    std::vector<std::shared_ptr<VirtualSwapchain>> vscs(pPresentInfo->swapchainCount);
    for (uint32_t i = 0; i < pPresentInfo->swapchainCount; ++i) {
        vscs[i] = find_virtual(pPresentInfo->pSwapchains[i]);
        if (vscs[i] && vscs[i]->mfx && vscs[i]->real_swapchain != VK_NULL_HANDLE) {
            any_virtual = true;
        }
    }

    if (!any_virtual) {
        VkResult res = dd->queue_present(queue, pPresentInfo);
        Telemetry::instance().record_present(false);
        return res;
    }

    VkResult overall = VK_SUCCESS;
    bool any_upscaled = false;
    bool wait_sems_consumed = false;

    for (uint32_t i = 0; i < pPresentInfo->swapchainCount; ++i) {
        VkResult r = VK_SUCCESS;
        const uint32_t wcount = wait_sems_consumed ? 0u : pPresentInfo->waitSemaphoreCount;
        const VkSemaphore* wsems = wait_sems_consumed ? nullptr : pPresentInfo->pWaitSemaphores;

        if (vscs[i] && vscs[i]->mfx && vscs[i]->real_swapchain != VK_NULL_HANDLE) {
            bool upscaled = false;
            r = present_virtual_single(dd, vscs[i], queue, pPresentInfo->pImageIndices[i],
                                       wcount, wsems, &upscaled);
            if (upscaled) any_upscaled = true;
            wait_sems_consumed = true;
        } else {
            VkPresentInfoKHR single{};
            single.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            single.waitSemaphoreCount = wcount;
            single.pWaitSemaphores = wsems;
            single.swapchainCount = 1;
            single.pSwapchains = &pPresentInfo->pSwapchains[i];
            single.pImageIndices = &pPresentInfo->pImageIndices[i];
            r = dd->queue_present(queue, &single);
            wait_sems_consumed = true;
        }

        if (pPresentInfo->pResults) {
            pPresentInfo->pResults[i] = r;
        }
        if (r != VK_SUCCESS) {
            if (overall == VK_SUCCESS || r < 0) {
                overall = r;
            }
        }
    }

    Telemetry::instance().record_present(any_upscaled);
    return overall;
}

}  // namespace mfx
