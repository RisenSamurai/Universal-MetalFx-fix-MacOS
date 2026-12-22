cmake_minimum_required(VERSION 3.20)
set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "Universal macOS architectures")
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version for MetalFX")
project(metalfx_anywhere VERSION 0.1.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

set(VULKAN_INCLUDE_DIR "/usr/local/include" CACHE PATH "Path to Vulkan SDK include directory")

# Shared core compiled once and linked statically into both the Drop-in Proxy and Vulkan Layer.
add_library(mfx_core STATIC
    src/common/config.cpp
    src/common/log.cpp
    src/common/telemetry.cpp
    src/metal/metalfx_scaler.mm
    src/vulkan/dispatch.cpp
    src/vulkan/swapchain.cpp
    src/vulkan/hooks.cpp
)

target_include_directories(mfx_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${VULKAN_INCLUDE_DIR}
)

target_compile_options(mfx_core PRIVATE
    -O3
    -Wall
    -Wextra
    -Wno-unused-parameter
    -fvisibility=hidden
    -fPIC
)

set_source_files_properties(src/metal/metalfx_scaler.mm PROPERTIES
    COMPILE_OPTIONS "-fobjc-arc"
)

target_link_libraries(mfx_core PUBLIC
    "-framework AppKit"
    "-framework CoreFoundation"
    "-framework Foundation"
    "-framework Metal"
    "-framework MetalFX"
    "-framework QuartzCore"
)

# ---------------------------------------------------------------------------
# Target 1: Drop-in libMoltenVK.dylib Proxy (Wine / Sikarugir / CrossOver / Whisky)
# ---------------------------------------------------------------------------
add_library(MoltenVK SHARED
    src/entry_proxy.cpp
)

target_compile_options(MoltenVK PRIVATE
    -O3
    -Wall
    -Wextra
    -Wno-unused-parameter
    -fvisibility=hidden
)

target_link_libraries(MoltenVK PRIVATE mfx_core)

set_target_properties(MoltenVK PROPERTIES
    OUTPUT_NAME "MoltenVK"
    PREFIX "lib"
    SUFFIX ".dylib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/proxy"
    INSTALL_NAME_DIR "@rpath"
)

# ---------------------------------------------------------------------------
# Target 2: Standard Khronos Vulkan Layer (VK_LAYER_MACOS_metalfx)
# ---------------------------------------------------------------------------
add_library(VkLayer_metalfx SHARED
    src/entry_layer.cpp
)

target_compile_options(VkLayer_metalfx PRIVATE
    -O3
    -Wall
    -Wextra
    -Wno-unused-parameter
    -fvisibility=hidden
)

target_link_libraries(VkLayer_metalfx PRIVATE mfx_core)

set_target_properties(VkLayer_metalfx PROPERTIES
    OUTPUT_NAME "VkLayer_metalfx"
    PREFIX "lib"
    SUFFIX ".dylib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/layer"
    INSTALL_NAME_DIR "@rpath"
)

# Generate layer manifest pointing to ./libVkLayer_metalfx.dylib in the same folder
set(METALFX_LAYER_LIBRARY_PATH "./libVkLayer_metalfx.dylib")
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/layer/VkLayer_MACOS_metalfx.json.in
    ${CMAKE_BINARY_DIR}/layer/VkLayer_MACOS_metalfx.json
    @ONLY
)

# ---------------------------------------------------------------------------
# Unit tests
# ---------------------------------------------------------------------------
enable_testing()

add_executable(test_config
    tests/test_config.cpp
)

target_link_libraries(test_config PRIVATE mfx_core)

add_test(NAME metalfx_config_and_format_tests COMMAND test_config)
