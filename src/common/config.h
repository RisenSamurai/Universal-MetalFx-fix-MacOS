#pragma once

#include <cstdint>
#include <string>

namespace mfx {

enum class ColorMode : uint8_t {
    Auto = 0,
    Perceptual = 1,
    Linear = 2,
    HDR = 3,
};

enum class OutputScaleMode : uint8_t {
    Fixed = 0,
    Auto = 1,
};

struct Config {
    bool enabled = true;
    OutputScaleMode output_scale_mode = OutputScaleMode::Fixed;
    float output_scale = 1.5f;
    bool output_scale_explicit = false;
    float render_scale = 1.0f;
    ColorMode color_mode = ColorMode::Auto;
    uint32_t max_frames_in_flight = 2;
    bool fix_hdr_formats = false;
    std::string telemetry_dir;
    bool debug = false;
    std::string real_icd;
    std::string loaded_ini_path;
};

// Loads configuration with priority: env (METALFX_*) > metalfx.ini > defaults.
// If explicit_ini_path is non-empty, uses it instead of default search order (useful for tests).
Config load_config(const std::string& dylib_dir = "",
                   const std::string& explicit_ini_path = "",
                   bool read_env = true);

// Parse INI content directly into cfg (exposed for unit tests).
void apply_ini_string(const std::string& ini_content, Config& cfg);

// Parse a single key/value pair into cfg (exposed for unit tests).
bool apply_config_kv(const std::string& raw_key, const std::string& raw_val, Config& cfg);

// Human-readable name helpers.
const char* color_mode_name(ColorMode mode);

// Returns the global loaded configuration (initialized once).
const Config& global_config();

// Initializes global config once with optional dylib directory hint.
void init_global_config(const std::string& dylib_dir);

}  // namespace mfx
