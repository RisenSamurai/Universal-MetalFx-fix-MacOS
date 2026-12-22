#pragma once

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>

#include "../common/config.h"

#include <cstdint>
#include <string>

namespace mfx {

struct MetalFXScaler;

struct SurfaceMetrics {
    double bounds_w = 0.0;
    double bounds_h = 0.0;
    double contents_scale = 1.0;
    double screen_scale = 2.0;
    uint32_t drawable_w = 0;
    uint32_t drawable_h = 0;
};

// Format support helpers (pure C++, testable without GPU).
bool is_supported_vk_format(VkFormat fmt);
bool is_srgb_vk_format(VkFormat fmt);
VkFormat non_srgb_equivalent(VkFormat fmt);
ColorMode resolve_effective_color_mode(VkFormat fmt, VkColorSpaceKHR color_space, ColorMode requested);

// Surface <-> CAMetalLayer registry.
void register_surface_layer(VkSurfaceKHR surface, const void* metal_layer);
void register_surface_view(VkSurfaceKHR surface, const void* ns_view);
void unregister_surface(VkSurfaceKHR surface);
bool has_surface(VkSurfaceKHR surface);

// Query CAMetalLayer bounds, contentsScale, drawableSize, and host screen backingScaleFactor.
bool get_surface_metrics(VkSurfaceKHR surface, SurfaceMetrics* out_metrics);

// Updates CAMetalLayer.contentsScale and drawableSize inside a disabled-actions CATransaction
// (and asynchronously on the main thread when called from a worker thread).
void prepare_layer_scale(VkSurfaceKHR surface, uint32_t target_w, uint32_t target_h);

// Inspect MTLDevice tier for auto output_scale (1.5 for base M1/M2/M3/M4, 2.0 for Pro/Max/Ultra).
float recommended_output_scale(void* mtl_device);
std::string mtl_device_name(void* mtl_device);

// Create/destroy MTLFXSpatialScaler targeting per-ring exported Private MTLTextures.
MetalFXScaler* create_scaler(void* mtl_device,
                             uint32_t render_w,
                             uint32_t render_h,
                             uint32_t out_w,
                             uint32_t out_h,
                             VkFormat vk_format,
                             VkColorSpaceKHR vk_color_space,
                             ColorMode requested_color_mode,
                             uint32_t src_count,
                             void* const* src_mtl_textures,
                             uint32_t dst_count,
                             void* const* dst_mtl_textures);

void destroy_scaler(MetalFXScaler* sc);

// Acquire next input slot (waits until previous MetalFX read of that slot finishes).
uint32_t acquire_slot(MetalFXScaler* sc);

// Release a previously acquired slot without encoding (e.g., on OUT_OF_DATE error path).
void release_slot(MetalFXScaler* sc, uint32_t src_index);

// Encode MTLFXSpatialScaler (src[src_index] -> dst[dst_index]) onto mtl_command_queue.
bool encode_upscale(MetalFXScaler* sc,
                    uint32_t src_index,
                    uint32_t dst_index,
                    void* mtl_command_queue);

}  // namespace mfx
