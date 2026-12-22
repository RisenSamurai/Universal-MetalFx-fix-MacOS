#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

namespace mfx {
namespace {

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string strip_quotes(const std::string& s) {
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

bool parse_bool(const std::string& v, bool& out) {
    std::string lv = to_lower(trim(v));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") {
        out = true;
        return true;
    }
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_float(const std::string& v, float& out) {
    std::string t = trim(v);
    if (t.empty()) return false;
    char* end = nullptr;
    float parsed = std::strtof(t.c_str(), &end);
    if (end == t.c_str() || (end && *end != '\0')) return false;
    out = parsed;
    return true;
}

bool parse_uint(const std::string& v, uint32_t& out) {
    std::string t = trim(v);
    if (t.empty() || t[0] == '-') return false;
    char* end = nullptr;
    unsigned long parsed = std::strtoul(t.c_str(), &end, 10);
    if (end == t.c_str() || (end && *end != '\0')) return false;
    out = static_cast<uint32_t>(parsed);
    return true;
}

bool file_readable(const std::string& path) {
    if (path.empty()) return false;
    std::ifstream ifs(path);
    return ifs.good();
}

std::string read_file_to_string(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::once_flag& cfg_once() {
    static std::once_flag flag;
    return flag;
}

Config& mutable_global_config() {
    static Config cfg{};
    return cfg;
}

}  // namespace

const char* color_mode_name(ColorMode mode) {
    switch (mode) {
        case ColorMode::Auto: return "auto";
        case ColorMode::Perceptual: return "perceptual";
        case ColorMode::Linear: return "linear";
        case ColorMode::HDR: return "hdr";
    }
    return "auto";
}

bool apply_config_kv(const std::string& raw_key, const std::string& raw_val, Config& cfg) {
    std::string key = to_lower(trim(raw_key));
    std::string val = strip_quotes(trim(raw_val));
    if (key.empty()) return false;

    if (key == "enabled" || key == "metalfx_enabled") {
        bool b = cfg.enabled;
        if (parse_bool(val, b)) {
            cfg.enabled = b;
            return true;
        }
        return false;
    }

    if (key == "output_scale" || key == "metalfx_output_scale") {
        std::string lv = to_lower(val);
        if (lv == "auto") {
            cfg.output_scale_mode = OutputScaleMode::Auto;
            cfg.output_scale_explicit = true;
            return true;
        }
        float f = 0.0f;
        if (parse_float(val, f)) {
            cfg.output_scale_mode = OutputScaleMode::Fixed;
            cfg.output_scale = std::clamp(f, 1.0f, 2.0f);
            cfg.output_scale_explicit = true;
            return true;
        }
        return false;
    }

    if (key == "render_scale" || key == "metalfx_render_scale") {
        float f = 0.0f;
        if (parse_float(val, f)) {
            cfg.render_scale = std::clamp(f, 0.45f, 1.0f);
            return true;
        }
        return false;
    }

    if (key == "color_mode" || key == "metalfx_color_mode") {
        std::string lv = to_lower(val);
        if (lv == "auto") {
            cfg.color_mode = ColorMode::Auto;
            return true;
        }
        if (lv == "perceptual" || lv == "srgb") {
            cfg.color_mode = ColorMode::Perceptual;
            return true;
        }
        if (lv == "linear") {
            cfg.color_mode = ColorMode::Linear;
            return true;
        }
        if (lv == "hdr") {
            cfg.color_mode = ColorMode::HDR;
            return true;
        }
        return false;
    }

    if (key == "max_frames_in_flight" || key == "metalfx_max_frames_in_flight") {
        uint32_t u = 0;
        if (parse_uint(val, u)) {
            cfg.max_frames_in_flight = std::clamp<uint32_t>(u, 1u, 3u);
            return true;
        }
        return false;
    }

    if (key == "fix_hdr_formats" || key == "metalfx_fix_hdr_formats") {
        bool b = cfg.fix_hdr_formats;
        if (parse_bool(val, b)) {
            cfg.fix_hdr_formats = b;
            return true;
        }
        return false;
    }

    if (key == "telemetry_dir" || key == "metalfx_telemetry_dir") {
        cfg.telemetry_dir = val;
        return true;
    }

    if (key == "debug" || key == "metalfx_debug") {
        bool b = cfg.debug;
        if (parse_bool(val, b)) {
            cfg.debug = b;
            return true;
        }
        return false;
    }

    if (key == "real_icd" || key == "metalfx_real_icd") {
        cfg.real_icd = val;
        return true;
    }

    return false;
}

void apply_ini_string(const std::string& ini_content, Config& cfg) {
    std::istringstream iss(ini_content);
    std::string line;
    while (std::getline(iss, line)) {
        // Strip inline comments (# or ;) unless inside quotes.
        bool in_quotes = false;
        char quote_ch = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            char c = line[i];
            if ((c == '"' || c == '\'') && (!in_quotes || c == quote_ch)) {
                in_quotes = !in_quotes;
                quote_ch = c;
            } else if (!in_quotes && (c == '#' || c == ';')) {
                line.resize(i);
                break;
            }
        }
        line = trim(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') continue;  // INI section header

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        apply_config_kv(key, val, cfg);
    }
}

Config load_config(const std::string& dylib_dir,
                   const std::string& explicit_ini_path,
                   bool read_env) {
    Config cfg{};

    std::vector<std::string> candidates;
    if (!explicit_ini_path.empty()) {
        candidates.push_back(explicit_ini_path);
    } else {
        if (read_env) {
            if (const char* env_cfg = std::getenv("METALFX_CONFIG"); env_cfg && env_cfg[0]) {
                candidates.emplace_back(env_cfg);
            }
        }
        candidates.emplace_back("./metalfx.ini");
        if (!dylib_dir.empty()) {
            candidates.emplace_back(dylib_dir + "/metalfx.ini");
        }
        if (const char* home = std::getenv("HOME"); home && home[0]) {
            candidates.emplace_back(std::string(home) + "/.config/metalfx-anywhere/metalfx.ini");
        }
    }

    for (const auto& path : candidates) {
        if (file_readable(path)) {
            apply_ini_string(read_file_to_string(path), cfg);
            cfg.loaded_ini_path = path;
            break;
        }
    }

    if (read_env) {
        static const char* kEnvKeys[] = {
            "METALFX_ENABLED",
            "METALFX_OUTPUT_SCALE",
            "METALFX_RENDER_SCALE",
            "METALFX_COLOR_MODE",
            "METALFX_MAX_FRAMES_IN_FLIGHT",
            "METALFX_FIX_HDR_FORMATS",
            "METALFX_TELEMETRY_DIR",
            "METALFX_DEBUG",
            "METALFX_REAL_ICD",
        };
        for (const char* env_key : kEnvKeys) {
            if (const char* v = std::getenv(env_key)) {
                apply_config_kv(env_key, v, cfg);
            }
        }
    }

    return cfg;
}

void init_global_config(const std::string& dylib_dir) {
    std::call_once(cfg_once(), [&]() {
        mutable_global_config() = load_config(dylib_dir);
    });
}

const Config& global_config() {
    init_global_config("");
    return mutable_global_config();
}

}  // namespace mfx
