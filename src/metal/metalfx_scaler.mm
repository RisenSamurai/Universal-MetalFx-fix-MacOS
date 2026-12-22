#import "metalfx_scaler.h"
#import "../common/log.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mfx {
namespace {

std::mutex& surface_mutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<VkSurfaceKHR, CAMetalLayer*>& surface_layers() {
    static std::unordered_map<VkSurfaceKHR, CAMetalLayer*> map;
    return map;
}

struct PixelFormatMapping {
    MTLPixelFormat primary = MTLPixelFormatInvalid;
    MTLPixelFormat fallback_unorm = MTLPixelFormatInvalid;
};

PixelFormatMapping map_vk_to_mtl_format(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM:
            return {MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm};
        case VK_FORMAT_B8G8R8A8_SRGB:
            return {MTLPixelFormatBGRA8Unorm_sRGB, MTLPixelFormatBGRA8Unorm};
        case VK_FORMAT_R8G8B8A8_UNORM:
            return {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm};
        case VK_FORMAT_R8G8B8A8_SRGB:
            return {MTLPixelFormatRGBA8Unorm_sRGB, MTLPixelFormatRGBA8Unorm};
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            return {MTLPixelFormatRGB10A2Unorm, MTLPixelFormatRGB10A2Unorm};
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            return {MTLPixelFormatBGR10A2Unorm, MTLPixelFormatBGR10A2Unorm};
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return {MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA16Float};
        default:
            return {MTLPixelFormatInvalid, MTLPixelFormatInvalid};
    }
}

MTLFXSpatialScalerColorProcessingMode to_mtl_color_mode(ColorMode mode) {
    switch (mode) {
        case ColorMode::Linear:
            return MTLFXSpatialScalerColorProcessingModeLinear;
        case ColorMode::HDR:
            return MTLFXSpatialScalerColorProcessingModeHDR;
        case ColorMode::Perceptual:
        case ColorMode::Auto:
        default:
            return MTLFXSpatialScalerColorProcessingModePerceptual;
    }
}

id<MTLTexture> make_compatible_view(id<MTLTexture> tex, MTLPixelFormat target_fmt) {
    if (!tex) return nil;
    if (tex.pixelFormat == target_fmt) return tex;
    id<MTLTexture> view = [tex newTextureViewWithPixelFormat:target_fmt];
    return view ? view : tex;
}

}  // namespace

struct MetalFXScaler {
    id<MTLDevice> device = nil;
    id<MTLFXSpatialScaler> scaler = nil;
    uint32_t render_w = 0;
    uint32_t render_h = 0;
    uint32_t out_w = 0;
    uint32_t out_h = 0;
    uint32_t src_count = 0;
    uint32_t dst_count = 0;
    std::atomic<uint32_t> next_slot{0};
    std::shared_ptr<std::atomic<uint32_t>> error_log_count;
    bool logged_first = false;
    std::vector<id<MTLTexture>> src_textures;
    std::vector<dispatch_semaphore_t> slot_sems;
    std::vector<id<MTLTexture>> dst_textures;
};

bool is_supported_vk_format(VkFormat fmt) {
    return map_vk_to_mtl_format(fmt).primary != MTLPixelFormatInvalid;
}

bool is_srgb_vk_format(VkFormat fmt) {
    return fmt == VK_FORMAT_B8G8R8A8_SRGB || fmt == VK_FORMAT_R8G8B8A8_SRGB;
}

VkFormat non_srgb_equivalent(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_SRGB:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return VK_FORMAT_R8G8B8A8_UNORM;
        default:
            return fmt;
    }
}

ColorMode resolve_effective_color_mode(VkFormat fmt,
                                       VkColorSpaceKHR color_space,
                                       ColorMode requested) {
    if (requested != ColorMode::Auto) {
        return requested;
    }
    if (fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
        return ColorMode::HDR;
    }
    if (color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ||
        color_space == VK_COLOR_SPACE_BT709_LINEAR_EXT ||
        color_space == VK_COLOR_SPACE_BT2020_LINEAR_EXT ||
        color_space == VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT) {
        return ColorMode::Linear;
    }
    // SDR (UNORM/sRGB) and 10-bit PQ/HLG are perceptually encoded in [0, 1].
    return ColorMode::Perceptual;
}

void register_surface_layer(VkSurfaceKHR surface, const void* metal_layer) {
    if (surface == VK_NULL_HANDLE || !metal_layer) return;
    @autoreleasepool {
        CAMetalLayer* layer = (__bridge CAMetalLayer*)metal_layer;
        if (![layer isKindOfClass:[CAMetalLayer class]]) return;
        std::lock_guard<std::mutex> lk(surface_mutex());
        auto& layers = surface_layers();
        auto it = layers.find(surface);
        if (it != layers.end() && it->second) {
            CFRelease((__bridge CFTypeRef)it->second);
        }
        CFRetain((__bridge CFTypeRef)layer);
        layers[surface] = layer;
        log_debug("Registered surface=%p -> CAMetalLayer=%p (bounds=%.0fx%.0f contentsScale=%.2f drawable=%.0fx%.0f)",
                  (void*)surface, (__bridge void*)layer,
                  layer.bounds.size.width, layer.bounds.size.height,
                  layer.contentsScale,
                  layer.drawableSize.width, layer.drawableSize.height);
    }
}

void register_surface_view(VkSurfaceKHR surface, const void* ns_view) {
    if (surface == VK_NULL_HANDLE || !ns_view) return;
    @autoreleasepool {
        id obj = (__bridge id)ns_view;
        if ([obj isKindOfClass:[CAMetalLayer class]]) {
            register_surface_layer(surface, ns_view);
            return;
        }
        if ([obj isKindOfClass:[NSView class]]) {
            NSView* view = (NSView*)obj;
            CALayer* l = view.layer;
            if (l && [l isKindOfClass:[CAMetalLayer class]]) {
                register_surface_layer(surface, (__bridge const void*)l);
                return;
            }
            if (l) {
                for (CALayer* sub in [l.sublayers reverseObjectEnumerator]) {
                    if ([sub isKindOfClass:[CAMetalLayer class]]) {
                        register_surface_layer(surface, (__bridge const void*)sub);
                        return;
                    }
                }
            }
        }
    }
}

void unregister_surface(VkSurfaceKHR surface) {
    if (surface == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(surface_mutex());
    auto& layers = surface_layers();
    auto it = layers.find(surface);
    if (it != layers.end()) {
        if (it->second) CFRelease((__bridge CFTypeRef)it->second);
        layers.erase(it);
    }
}

bool has_surface(VkSurfaceKHR surface) {
    std::lock_guard<std::mutex> lk(surface_mutex());
    auto& layers = surface_layers();
    return layers.find(surface) != layers.end();
}

bool get_surface_metrics(VkSurfaceKHR surface, SurfaceMetrics* out_metrics) {
    if (!out_metrics) return false;
    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(surface_mutex());
        auto& layers = surface_layers();
        auto it = layers.find(surface);
        if (it == layers.end() || !it->second) return false;
        layer = it->second;
        CFRetain((__bridge CFTypeRef)layer);
    }
    @autoreleasepool {
        SurfaceMetrics m{};
        m.bounds_w = static_cast<double>(layer.bounds.size.width);
        m.bounds_h = static_cast<double>(layer.bounds.size.height);
        m.contents_scale = std::max(1.0, static_cast<double>(layer.contentsScale));
        m.drawable_w = static_cast<uint32_t>(std::lround(std::max<CGFloat>(0.0, layer.drawableSize.width)));
        m.drawable_h = static_cast<uint32_t>(std::lround(std::max<CGFloat>(0.0, layer.drawableSize.height)));

        double screen_scale = 2.0;
        NSScreen* main_screen = [NSScreen mainScreen];
        if (main_screen && main_screen.backingScaleFactor > 0.0) {
            screen_scale = static_cast<double>(main_screen.backingScaleFactor);
        }
        m.screen_scale = screen_scale;

        CFRelease((__bridge CFTypeRef)layer);
        *out_metrics = m;
        return (m.bounds_w > 0.0 && m.bounds_h > 0.0) || (m.drawable_w > 0 && m.drawable_h > 0);
    }
}

void prepare_layer_scale(VkSurfaceKHR surface, uint32_t target_w, uint32_t target_h) {
    if (target_w == 0 || target_h == 0) return;
    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(surface_mutex());
        auto& layers = surface_layers();
        auto it = layers.find(surface);
        if (it == layers.end() || !it->second) return;
        layer = it->second;
    }
    @autoreleasepool {
        void (^apply)(void) = ^{
            @autoreleasepool {
                [CATransaction begin];
                [CATransaction setDisableActions:YES];
                CGFloat bw = layer.bounds.size.width;
                if (bw > 0.0) {
                    CGFloat target_scale = std::max<CGFloat>(1.0, static_cast<CGFloat>(target_w) / bw);
                    layer.contentsScale = target_scale;
                }
                layer.drawableSize = CGSizeMake(static_cast<CGFloat>(target_w),
                                                static_cast<CGFloat>(target_h));
                [CATransaction commit];
                [CATransaction flush];
            }
        };
        apply();
        if (![NSThread isMainThread]) {
            dispatch_async(dispatch_get_main_queue(), apply);
        }
    }
}

float recommended_output_scale(void* mtl_device) {
    if (!mtl_device) return 1.5f;
    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        NSString* name = dev.name;
        if (name) {
            if ([name rangeOfString:@"Ultra" options:NSCaseInsensitiveSearch].location != NSNotFound ||
                [name rangeOfString:@"Max" options:NSCaseInsensitiveSearch].location != NSNotFound ||
                [name rangeOfString:@"Pro" options:NSCaseInsensitiveSearch].location != NSNotFound) {
                return 2.0f;
            }
        }
        return 1.5f;
    }
}

std::string mtl_device_name(void* mtl_device) {
    if (!mtl_device) return "unknown";
    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        return dev.name ? std::string(dev.name.UTF8String) : std::string("unknown");
    }
}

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
                             void* const* dst_mtl_textures) {
    if (!mtl_device || !src_mtl_textures || !dst_mtl_textures || src_count == 0 || dst_count == 0) {
        return nullptr;
    }

    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        if (![MTLFXSpatialScalerDescriptor supportsDevice:dev]) {
            log_warn("MTLDevice '%s' does not support MTLFXSpatialScaler",
                     dev.name ? dev.name.UTF8String : "unknown");
            return nullptr;
        }

        PixelFormatMapping fmt_map = map_vk_to_mtl_format(vk_format);
        if (fmt_map.primary == MTLPixelFormatInvalid) {
            log_warn("Unsupported VkFormat=%d for MTLFXSpatialScaler; falling back to native swapchain",
                     static_cast<int>(vk_format));
            return nullptr;
        }

        ColorMode eff_mode = resolve_effective_color_mode(vk_format, vk_color_space, requested_color_mode);
        MTLFXSpatialScalerColorProcessingMode mtl_mode = to_mtl_color_mode(eff_mode);

        MTLFXSpatialScalerDescriptor* desc = [[MTLFXSpatialScalerDescriptor alloc] init];
        desc.inputWidth = render_w;
        desc.inputHeight = render_h;
        desc.outputWidth = out_w;
        desc.outputHeight = out_h;
        desc.colorTextureFormat = fmt_map.primary;
        desc.outputTextureFormat = fmt_map.primary;
        desc.colorProcessingMode = mtl_mode;

        id<MTLFXSpatialScaler> scaler = [desc newSpatialScalerWithDevice:dev];
        if (!scaler && fmt_map.fallback_unorm != fmt_map.primary) {
            log_debug("Retrying MTLFXSpatialScaler with non-sRGB fallback MTLPixelFormat=%u",
                      static_cast<unsigned>(fmt_map.fallback_unorm));
            desc.colorTextureFormat = fmt_map.fallback_unorm;
            desc.outputTextureFormat = fmt_map.fallback_unorm;
            scaler = [desc newSpatialScalerWithDevice:dev];
        }
        if (!scaler && eff_mode != ColorMode::Perceptual &&
            vk_format != VK_FORMAT_R16G16B16A16_SFLOAT) {
            desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            eff_mode = ColorMode::Perceptual;
            scaler = [desc newSpatialScalerWithDevice:dev];
        }
        if (!scaler) {
            log_warn("Failed to create MTLFXSpatialScaler (%ux%u -> %ux%u vkFmt=%d mtlFmt=%u mode=%s)",
                     render_w, render_h, out_w, out_h,
                     static_cast<int>(vk_format),
                     static_cast<unsigned>(desc.colorTextureFormat),
                     color_mode_name(eff_mode));
            return nullptr;
        }

        std::vector<id<MTLTexture>> dst_views;
        dst_views.reserve(dst_count);
        for (uint32_t i = 0; i < dst_count; ++i) {
            id<MTLTexture> dst = make_compatible_view((__bridge id<MTLTexture>)dst_mtl_textures[i],
                                                      scaler.outputTextureFormat);
            if (!dst ||
                dst.storageMode != MTLStorageModePrivate ||
                (dst.usage & scaler.outputTextureUsage) != scaler.outputTextureUsage) {
                log_warn("Incompatible dst MTLTexture[%u] (fmt=%u storage=%lu usage=0x%lx req=0x%lx)",
                         i,
                         dst ? static_cast<unsigned>(dst.pixelFormat) : 0u,
                         dst ? static_cast<unsigned long>(dst.storageMode) : 0ul,
                         dst ? static_cast<unsigned long>(dst.usage) : 0ul,
                         static_cast<unsigned long>(scaler.outputTextureUsage));
                return nullptr;
            }
            dst_views.push_back(dst);
        }

        std::vector<id<MTLTexture>> src_views;
        src_views.reserve(src_count);
        for (uint32_t i = 0; i < src_count; ++i) {
            id<MTLTexture> src = make_compatible_view((__bridge id<MTLTexture>)src_mtl_textures[i],
                                                      scaler.colorTextureFormat);
            if (!src || (src.usage & scaler.colorTextureUsage) != scaler.colorTextureUsage) {
                log_warn("Incompatible src MTLTexture[%u] (fmt=%u usage=0x%lx req=0x%lx)",
                         i,
                         src ? static_cast<unsigned>(src.pixelFormat) : 0u,
                         src ? static_cast<unsigned long>(src.usage) : 0ul,
                         static_cast<unsigned long>(scaler.colorTextureUsage));
                return nullptr;
            }
            src_views.push_back(src);
        }

        auto* sc = new MetalFXScaler();
        sc->device = dev;
        sc->scaler = scaler;
        sc->render_w = render_w;
        sc->render_h = render_h;
        sc->out_w = out_w;
        sc->out_h = out_h;
        sc->src_count = src_count;
        sc->dst_count = dst_count;
        sc->error_log_count = std::make_shared<std::atomic<uint32_t>>(0);
        sc->src_textures = std::move(src_views);
        sc->dst_textures = std::move(dst_views);
        sc->slot_sems.reserve(src_count);
        for (uint32_t i = 0; i < src_count; ++i) {
            sc->slot_sems.push_back(dispatch_semaphore_create(1));
        }

        log_info("Created MTLFXSpatialScaler on '%s': %ux%u -> %ux%u (src=%u dst=%u mtlFmt=%u colorMode=%s)",
                 dev.name ? dev.name.UTF8String : "unknown",
                 render_w, render_h, out_w, out_h,
                 src_count, dst_count,
                 static_cast<unsigned>(scaler.colorTextureFormat),
                 color_mode_name(eff_mode));
        return sc;
    }
}

void destroy_scaler(MetalFXScaler* sc) {
    if (!sc) return;
    @autoreleasepool {
        for (uint32_t i = 0; i < sc->slot_sems.size(); ++i) {
            dispatch_semaphore_wait(sc->slot_sems[i],
                                    dispatch_time(DISPATCH_TIME_NOW, 1000LL * 1000LL * 1000LL));
            dispatch_semaphore_signal(sc->slot_sems[i]);
        }
        sc->src_textures.clear();
        sc->dst_textures.clear();
        sc->slot_sems.clear();
        sc->scaler = nil;
        sc->device = nil;
        delete sc;
    }
}

uint32_t acquire_slot(MetalFXScaler* sc) {
    if (!sc || sc->src_count == 0) return 0;
    uint32_t idx = sc->next_slot.fetch_add(1, std::memory_order_relaxed) % sc->src_count;
    dispatch_semaphore_wait(sc->slot_sems[idx],
                            dispatch_time(DISPATCH_TIME_NOW, 2000LL * 1000LL * 1000LL));
    return idx;
}

void release_slot(MetalFXScaler* sc, uint32_t src_index) {
    if (!sc || src_index >= sc->slot_sems.size()) return;
    dispatch_semaphore_signal(sc->slot_sems[src_index]);
}

bool encode_upscale(MetalFXScaler* sc,
                    uint32_t src_index,
                    uint32_t dst_index,
                    void* mtl_command_queue) {
    if (!sc || src_index >= sc->src_count || dst_index >= sc->dst_count || !mtl_command_queue) {
        if (sc && src_index < sc->slot_sems.size()) {
            dispatch_semaphore_signal(sc->slot_sems[src_index]);
        }
        return false;
    }

    @autoreleasepool {
        dispatch_semaphore_t sem = sc->slot_sems[src_index];
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)mtl_command_queue;
        id<MTLTexture> src = sc->src_textures[src_index];
        id<MTLTexture> dst = sc->dst_textures[dst_index];
        if (!queue || !src || !dst || !sc->scaler) {
            dispatch_semaphore_signal(sem);
            return false;
        }

        id<MTLCommandBuffer> cmdBuf = [queue commandBuffer];
        if (!cmdBuf) {
            dispatch_semaphore_signal(sem);
            return false;
        }
        cmdBuf.label = @"MetalFXAnywhereSpatialUpscale";

        sc->scaler.colorTexture = src;
        sc->scaler.inputContentWidth = sc->render_w;
        sc->scaler.inputContentHeight = sc->render_h;
        sc->scaler.outputTexture = dst;
        [sc->scaler encodeToCommandBuffer:cmdBuf];

        if (!sc->logged_first) {
            sc->logged_first = true;
            log_info("MetalFX Spatial upscale active: %lux%lu -> %lux%lu (real VkSwapchainKHR present)",
                     static_cast<unsigned long>(src.width),
                     static_cast<unsigned long>(src.height),
                     static_cast<unsigned long>(dst.width),
                     static_cast<unsigned long>(dst.height));
        }

        auto err_counter = sc->error_log_count;
        [cmdBuf addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull cb) {
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error != nil) {
                if (err_counter && err_counter->fetch_add(1, std::memory_order_relaxed) < 5) {
                    log_error("MetalFX MTLCommandBuffer failed: status=%lu err=%s",
                              static_cast<unsigned long>(cb.status),
                              cb.error ? cb.error.localizedDescription.UTF8String : "nil");
                }
            }
            dispatch_semaphore_signal(sem);
        }];
        [cmdBuf commit];
        return true;
    }
}

}  // namespace mfx
