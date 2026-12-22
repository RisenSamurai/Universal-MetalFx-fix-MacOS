#include "telemetry.h"
#include "config.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sys/stat.h>

namespace mfx {
namespace {

void ensure_dir_exists(const std::string& path) {
    if (path.empty()) return;
    // Create nested directories if needed.
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if (path[i] == '/' && cur.size() > 1) {
            mkdir(cur.c_str(), 0755);
        }
    }
    mkdir(path.c_str(), 0755);
}

}  // namespace

Telemetry& Telemetry::instance() {
    static Telemetry inst;
    return inst;
}

Telemetry::~Telemetry() {
    shutdown();
}

uint64_t Telemetry::now_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::string Telemetry::json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

void Telemetry::init(const std::string& out_dir, const std::string& mode_label) {
    std::call_once(init_once_, [&]() {
        if (out_dir.empty()) return;
        out_dir_ = out_dir;
        mode_label_ = mode_label;
        start_ns_ = now_ns();
        ensure_dir_exists(out_dir_);
        active_.store(true, std::memory_order_release);

        flusher_running_.store(true, std::memory_order_release);
        flusher_thread_ = std::thread([this]() {
            int ticks = 0;
            while (flusher_running_.load(std::memory_order_acquire)) {
                for (int i = 0; i < 10 && flusher_running_.load(std::memory_order_acquire); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if ((++ticks % 5) == 0 && flusher_running_.load(std::memory_order_acquire)) {
                    flush();
                }
            }
        });
    });
}

void Telemetry::record_swapchain(uint32_t render_w,
                                 uint32_t render_h,
                                 uint32_t out_w,
                                 uint32_t out_h,
                                 uint32_t real_w,
                                 uint32_t real_h,
                                 bool metalfx_active) {
    if (!active_.load(std::memory_order_relaxed)) return;
    swapchains_created_.fetch_add(1, std::memory_order_relaxed);
    last_render_w_.store(render_w, std::memory_order_relaxed);
    last_render_h_.store(render_h, std::memory_order_relaxed);
    last_out_w_.store(out_w, std::memory_order_relaxed);
    last_out_h_.store(out_h, std::memory_order_relaxed);
    last_real_w_.store(real_w, std::memory_order_relaxed);
    last_real_h_.store(real_h, std::memory_order_relaxed);
    last_metalfx_active_.store(metalfx_active, std::memory_order_relaxed);
}

void Telemetry::record_present(bool metalfx_upscaled) {
    if (!active_.load(std::memory_order_relaxed)) return;
    if (metalfx_upscaled) {
        metalfx_frames_.fetch_add(1, std::memory_order_relaxed);
    }
    uint64_t t = now_ns();
    FrameEntry e{};
    e.timestamp_sec = static_cast<double>(t - start_ns_) / 1e9;
    e.upscaled = metalfx_upscaled ? 1 : 0;

    std::lock_guard<std::mutex> lk(frame_mutex_);
    if (last_present_ns_ != 0 && t > last_present_ns_) {
        e.frametime_ms = static_cast<double>(t - last_present_ns_) / 1e6;
    }
    last_present_ns_ = t;
    frames_.push_back(e);
}

void Telemetry::flush() {
    if (!active_.load(std::memory_order_acquire) || out_dir_.empty()) return;
    std::lock_guard<std::mutex> flk(flush_mutex_);

    std::vector<FrameEntry> copy;
    {
        std::lock_guard<std::mutex> lk(frame_mutex_);
        if (frames_.size() > flushed_frames_) {
            std::string csv_path = out_dir_ + "/frametimes.csv";
            bool write_hdr = (flushed_frames_ == 0);
            std::ofstream ofs(csv_path, std::ios::app);
            if (ofs) {
                if (write_hdr) {
                    ofs << "frame_idx,timestamp_sec,frametime_ms,metalfx_upscaled\n";
                }
                ofs << std::fixed << std::setprecision(4);
                for (size_t i = flushed_frames_; i < frames_.size(); ++i) {
                    const auto& f = frames_[i];
                    ofs << i << "," << f.timestamp_sec << "," << f.frametime_ms << ","
                        << static_cast<unsigned>(f.upscaled) << "\n";
                }
                flushed_frames_ = frames_.size();
            }
        }
        copy = frames_;
    }

    std::vector<double> fts;
    fts.reserve(copy.size());
    uint64_t hitches_33 = 0, hitches_50 = 0, hitches_100 = 0;
    for (const auto& f : copy) {
        if (f.frametime_ms > 0.0) {
            fts.push_back(f.frametime_ms);
            if (f.frametime_ms > 33.333) ++hitches_33;
            if (f.frametime_ms > 50.0) ++hitches_50;
            if (f.frametime_ms > 100.0) ++hitches_100;
        }
    }

    double min_ms = 0.0, avg_ms = 0.0, max_ms = 0.0;
    double p50_ms = 0.0, p95_ms = 0.0, p99_ms = 0.0;
    double avg_fps = 0.0, median_fps = 0.0, low_1pct_fps = 0.0;

    if (!fts.empty()) {
        std::sort(fts.begin(), fts.end());
        avg_ms = std::accumulate(fts.begin(), fts.end(), 0.0) / static_cast<double>(fts.size());
        min_ms = fts.front();
        max_ms = fts.back();
        auto pct = [&](double q) -> double {
            size_t idx = static_cast<size_t>(std::ceil(q * static_cast<double>(fts.size())));
            if (idx > 0) --idx;
            if (idx >= fts.size()) idx = fts.size() - 1;
            return fts[idx];
        };
        p50_ms = pct(0.50);
        p95_ms = pct(0.95);
        p99_ms = pct(0.99);
        avg_fps = (avg_ms > 0.0) ? (1000.0 / avg_ms) : 0.0;
        median_fps = (p50_ms > 0.0) ? (1000.0 / p50_ms) : 0.0;
        size_t n1 = std::max<size_t>(1, fts.size() / 100);
        double sum1 = std::accumulate(fts.end() - n1, fts.end(), 0.0);
        low_1pct_fps = (sum1 > 0.0) ? (1000.0 / (sum1 / static_cast<double>(n1))) : 0.0;
    }

    const auto& cfg = global_config();
    double elapsed_sec = static_cast<double>(now_ns() - start_ns_) / 1e9;
    std::string tmp_path = out_dir_ + "/summary.json.tmp";
    std::string final_path = out_dir_ + "/summary.json";
    std::ofstream js(tmp_path);
    if (js) {
        js << std::fixed << std::setprecision(3);
        js << "{\n";
        js << "  \"mode\": \"" << json_escape(mode_label_) << "\",\n";
        js << "  \"elapsed_sec\": " << elapsed_sec << ",\n";
        js << "  \"config\": {\n";
        js << "    \"enabled\": " << (cfg.enabled ? "true" : "false") << ",\n";
        js << "    \"output_scale_mode\": \""
           << (cfg.output_scale_mode == OutputScaleMode::Auto ? "auto" : "fixed") << "\",\n";
        js << "    \"output_scale\": " << cfg.output_scale << ",\n";
        js << "    \"render_scale\": " << cfg.render_scale << ",\n";
        js << "    \"color_mode\": \"" << color_mode_name(cfg.color_mode) << "\",\n";
        js << "    \"max_frames_in_flight\": " << cfg.max_frames_in_flight << ",\n";
        js << "    \"fix_hdr_formats\": " << (cfg.fix_hdr_formats ? "true" : "false") << "\n";
        js << "  },\n";
        js << "  \"swapchain\": {\n";
        js << "    \"created_count\": " << swapchains_created_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"metalfx_active\": " << (last_metalfx_active_.load(std::memory_order_relaxed) ? "true" : "false") << ",\n";
        js << "    \"render_width\": " << last_render_w_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"render_height\": " << last_render_h_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"upscaled_width\": " << last_out_w_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"upscaled_height\": " << last_out_h_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"real_width\": " << last_real_w_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"real_height\": " << last_real_h_.load(std::memory_order_relaxed) << "\n";
        js << "  },\n";
        js << "  \"frames\": {\n";
        js << "    \"total_presented\": " << copy.size() << ",\n";
        js << "    \"metalfx_upscaled\": " << metalfx_frames_.load(std::memory_order_relaxed) << ",\n";
        js << "    \"avg_fps\": " << avg_fps << ",\n";
        js << "    \"median_fps\": " << median_fps << ",\n";
        js << "    \"low_1pct_fps\": " << low_1pct_fps << ",\n";
        js << "    \"frametime_ms\": {\n";
        js << "      \"min\": " << min_ms << ",\n";
        js << "      \"avg\": " << avg_ms << ",\n";
        js << "      \"p50\": " << p50_ms << ",\n";
        js << "      \"p95\": " << p95_ms << ",\n";
        js << "      \"p99\": " << p99_ms << ",\n";
        js << "      \"max\": " << max_ms << "\n";
        js << "    },\n";
        js << "    \"hitches_gt_33ms\": " << hitches_33 << ",\n";
        js << "    \"hitches_gt_50ms\": " << hitches_50 << ",\n";
        js << "    \"hitches_gt_100ms\": " << hitches_100 << "\n";
        js << "  }\n";
        js << "}\n";
        js.close();
        std::rename(tmp_path.c_str(), final_path.c_str());
    }
}

void Telemetry::shutdown() {
    flusher_running_.store(false, std::memory_order_release);
    if (flusher_thread_.joinable()) {
        flusher_thread_.join();
    }
    if (active_.load(std::memory_order_acquire)) {
        flush();
        active_.store(false, std::memory_order_release);
    }
}

}  // namespace mfx
