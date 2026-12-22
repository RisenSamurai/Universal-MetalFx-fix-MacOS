#include "../src/common/config.h"
#include "../src/metal/metalfx_scaler.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

namespace {

bool approx(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}

int test_defaults() {
    mfx::Config cfg = mfx::load_config("", "/nonexistent/metalfx.ini", false);
    CHECK(cfg.enabled == true);
    CHECK(cfg.output_scale_mode == mfx::OutputScaleMode::Fixed);
    CHECK(approx(cfg.output_scale, 1.5f));
    CHECK(cfg.output_scale_explicit == false);
    CHECK(approx(cfg.render_scale, 1.0f));
    CHECK(cfg.color_mode == mfx::ColorMode::Auto);
    CHECK(cfg.max_frames_in_flight == 2u);
    CHECK(cfg.fix_hdr_formats == false);
    CHECK(cfg.telemetry_dir.empty());
    CHECK(cfg.debug == false);
    return 0;
}

int test_ini_parsing_and_clamping() {
    mfx::Config cfg{};
    const std::string ini = R"(
        # Comment line
        [metalfx]
        enabled = 1
        output_scale = auto  # auto scale comment
        render_scale = 0.67
        color_mode = HDR
        max_frames_in_flight = 9 ; should clamp to 3
        fix_hdr_formats = true
        telemetry_dir = "/tmp/mfx_bench"
        debug = yes
    )";
    mfx::apply_ini_string(ini, cfg);
    CHECK(cfg.enabled == true);
    CHECK(cfg.output_scale_mode == mfx::OutputScaleMode::Auto);
    CHECK(cfg.output_scale_explicit == true);
    CHECK(approx(cfg.render_scale, 0.67f));
    CHECK(cfg.color_mode == mfx::ColorMode::HDR);
    CHECK(cfg.max_frames_in_flight == 3u);
    CHECK(cfg.fix_hdr_formats == true);
    CHECK(cfg.telemetry_dir == "/tmp/mfx_bench");
    CHECK(cfg.debug == true);

    // Clamp lower bounds too.
    mfx::apply_config_kv("output_scale", "0.5", cfg);
    CHECK(cfg.output_scale_mode == mfx::OutputScaleMode::Fixed);
    CHECK(approx(cfg.output_scale, 1.0f));
    mfx::apply_config_kv("output_scale", "4.0", cfg);
    CHECK(approx(cfg.output_scale, 2.0f));
    mfx::apply_config_kv("render_scale", "0.1", cfg);
    CHECK(approx(cfg.render_scale, 0.45f));
    mfx::apply_config_kv("max_frames_in_flight", "0", cfg);
    CHECK(cfg.max_frames_in_flight == 1u);
    return 0;
}

int test_env_overrides_ini() {
    const std::string tmp_ini = "/tmp/metalfx_test_override.ini";
    {
        std::ofstream ofs(tmp_ini);
        ofs << "[metalfx]\n"
            << "enabled = 1\n"
            << "output_scale = 2.0\n"
            << "render_scale = 0.75\n"
            << "color_mode = linear\n"
            << "max_frames_in_flight = 3\n";
    }

    setenv("METALFX_OUTPUT_SCALE", "1.25", 1);
    setenv("METALFX_COLOR_MODE", "perceptual", 1);
    setenv("METALFX_MAX_FRAMES_IN_FLIGHT", "1", 1);
    setenv("METALFX_FIX_HDR_FORMATS", "1", 1);

    mfx::Config cfg = mfx::load_config("", tmp_ini, true);
    CHECK(cfg.loaded_ini_path == tmp_ini);
    CHECK(approx(cfg.output_scale, 1.25f));       // env wins over ini 2.0
    CHECK(approx(cfg.render_scale, 0.75f));       // from ini (env unset)
    CHECK(cfg.color_mode == mfx::ColorMode::Perceptual);  // env wins over ini linear
    CHECK(cfg.max_frames_in_flight == 1u);        // env wins over ini 3
    CHECK(cfg.fix_hdr_formats == true);           // env wins over default 0

    unsetenv("METALFX_OUTPUT_SCALE");
    unsetenv("METALFX_COLOR_MODE");
    unsetenv("METALFX_MAX_FRAMES_IN_FLIGHT");
    unsetenv("METALFX_FIX_HDR_FORMATS");
    std::remove(tmp_ini.c_str());
    return 0;
}

int test_format_and_color_mode_matrix() {
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_B8G8R8A8_UNORM));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_B8G8R8A8_SRGB));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_R8G8B8A8_UNORM));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_R8G8B8A8_SRGB));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_A2R10G10B10_UNORM_PACK32));
    CHECK(mfx::is_supported_vk_format(VK_FORMAT_R16G16B16A16_SFLOAT));
    CHECK(!mfx::is_supported_vk_format(VK_FORMAT_R32G32B32A32_SFLOAT));
    CHECK(!mfx::is_supported_vk_format(VK_FORMAT_UNDEFINED));

    CHECK(mfx::is_srgb_vk_format(VK_FORMAT_B8G8R8A8_SRGB));
    CHECK(mfx::non_srgb_equivalent(VK_FORMAT_B8G8R8A8_SRGB) == VK_FORMAT_B8G8R8A8_UNORM);
    CHECK(mfx::non_srgb_equivalent(VK_FORMAT_R8G8B8A8_SRGB) == VK_FORMAT_R8G8B8A8_UNORM);

    CHECK(mfx::resolve_effective_color_mode(
              VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, mfx::ColorMode::Auto) ==
          mfx::ColorMode::Perceptual);
    CHECK(mfx::resolve_effective_color_mode(
              VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT, mfx::ColorMode::Auto) ==
          mfx::ColorMode::Perceptual);
    CHECK(mfx::resolve_effective_color_mode(
              VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, mfx::ColorMode::Auto) ==
          mfx::ColorMode::HDR);
    CHECK(mfx::resolve_effective_color_mode(
              VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, mfx::ColorMode::Linear) ==
          mfx::ColorMode::Linear);
    return 0;
}

}  // namespace

int main() {
    if (test_defaults() != 0) return 1;
    if (test_ini_parsing_and_clamping() != 0) return 1;
    if (test_env_overrides_ini() != 0) return 1;
    if (test_format_and_color_mode_matrix() != 0) return 1;
    std::printf("ALL UNIT TESTS PASSED (4/4)\n");
    return 0;
}
