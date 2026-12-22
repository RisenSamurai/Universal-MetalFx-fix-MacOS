#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mfx {

class Telemetry {
public:
    static Telemetry& instance();

    // Starts telemetry if out_dir is non-empty; otherwise stays completely inactive.
    void init(const std::string& out_dir, const std::string& mode_label);

    void record_swapchain(uint32_t render_w,
                          uint32_t render_h,
                          uint32_t out_w,
                          uint32_t out_h,
                          uint32_t real_w,
                          uint32_t real_h,
                          bool metalfx_active);

    void record_present(bool metalfx_upscaled);

    void flush();
    void shutdown();

    bool active() const { return active_.load(std::memory_order_relaxed); }

private:
    Telemetry() = default;
    ~Telemetry();

    struct FrameEntry {
        double timestamp_sec = 0.0;
        double frametime_ms = 0.0;
        uint8_t upscaled = 0;
    };

    static uint64_t now_ns();
    static std::string json_escape(const std::string& s);

    std::atomic<bool> active_{false};
    std::string out_dir_;
    std::string mode_label_;
    uint64_t start_ns_ = 0;

    std::mutex frame_mutex_;
    uint64_t last_present_ns_ = 0;
    std::vector<FrameEntry> frames_;
    size_t flushed_frames_ = 0;

    std::atomic<uint64_t> swapchains_created_{0};
    std::atomic<uint64_t> metalfx_frames_{0};
    std::atomic<uint32_t> last_render_w_{0};
    std::atomic<uint32_t> last_render_h_{0};
    std::atomic<uint32_t> last_out_w_{0};
    std::atomic<uint32_t> last_out_h_{0};
    std::atomic<uint32_t> last_real_w_{0};
    std::atomic<uint32_t> last_real_h_{0};
    std::atomic<bool> last_metalfx_active_{false};

    std::mutex flush_mutex_;
    std::atomic<bool> flusher_running_{false};
    std::thread flusher_thread_;
    std::once_flag init_once_;
};

}  // namespace mfx
