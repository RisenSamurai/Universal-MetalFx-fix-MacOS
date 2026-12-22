#!/usr/bin/env bash
# MetalFX-Anywhere Universal CLI Launcher
# Non-destructively injects Apple MetalFX Spatial scaling into:
#   - Native macOS Vulkan apps (Khronos Vulkan Layer: VK_LAYER_MACOS_metalfx)
#   - Windows DX9/10/11 (DXVK/D9VK) & Vulkan games under Sikarugir / CrossOver / Whisky (Drop-in MoltenVK Proxy)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

# Support both dev build layout (build/proxy, build/layer) and packaged release layout (proxy, layer)
if [[ -f "$PROJECT_DIR/build/proxy/libMoltenVK.dylib" ]]; then
    PROXY_DIR="$PROJECT_DIR/build/proxy"
    LAYER_DIR="$PROJECT_DIR/build/layer"
else
    PROXY_DIR="$PROJECT_DIR/proxy"
    LAYER_DIR="$PROJECT_DIR/layer"
fi

MODE="auto"
SIKARUGIR_APP=""
LAUNCH_STEAM=0
USE_DXVK=0
USE_D9VK=0
ENABLED=1
OUTPUT_SCALE="1.5"
RENDER_SCALE="1.0"
COLOR_MODE="auto"
MAX_FIF="2"
FIX_HDR=0
REAL_ICD=""
TELEMETRY_DIR=""
HUD=0
DEBUG=0
TIMEOUT_SEC=0
STEAM_APP_ID=""
EXTRA_WINE_DLLS=""

usage() {
    cat <<EOF
MetalFX-Anywhere Universal Launcher

Usage:
  $0 [options] -- <executable_or_command> [args...]

Examples:
  # 1. Native macOS Vulkan app (Vulkan Layer):
  $0 --mode layer --render-scale 0.5 -- /Applications/vkcube.app/Contents/MacOS/vkcube

  # 2. Launch Steam itself inside Sikarugir (all DX11/Vulkan games launched from Steam inherit MetalFX!):
  $0 --steam --dxvk --scale 1.5 --hud

  # 3. Windows DX11 game directly in Sikarugir via DXVK + MetalFX 1.5x:
  $0 --sikarugir "\$HOME/Applications/Sikarugir/Steam.app" --dxvk --scale 1.5 --hud \\
     -- "\$HOME/Applications/Sikarugir/Steam.app/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/DIRDE/DeadIslandRiptideGame.exe"

  # 4. Windows Vulkan game in Sikarugir (e.g. Detroit: Become Human):
  $0 --sikarugir "\$HOME/Applications/Sikarugir/Steam.app" --scale 1.5 --fix-hdr --steam-app-id 1222140 \\
     -- "\$HOME/Applications/Sikarugir/Steam.app/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human/DetroitBecomeHuman.exe"

Options:
  --mode <auto|layer|proxy>      Injection mode (default: auto; proxy if --sikarugir/--steam or .exe, else layer)
  --sikarugir <App.app>          Path to Sikarugir wrapper .app (non-destructive, env-only)
  --steam                        Launch Steam.exe inside Sikarugir (defaults to ~/Applications/Sikarugir/Steam.app)
  --dxvk                         Prepend DXVK (d3d10core/d3d11) from Sikarugir wrapper non-destructively
  --d9vk                         Prepend D9VK (d3d9) from Sikarugir wrapper non-destructively
  --scale <1.0..2.0|auto>        METALFX_OUTPUT_SCALE (default: 1.5)
  --render-scale <0.45..1.0>     METALFX_RENDER_SCALE (default: 1.0)
  --color <auto|perceptual|linear|hdr>  METALFX_COLOR_MODE (default: auto)
  --max-fif <1..3>               METALFX_MAX_FRAMES_IN_FLIGHT (default: 2)
  --fix-hdr                      Set METALFX_FIX_HDR_FORMATS=1 (filters broken HDR10 PQ/HLG pairs)
  --disabled                     Set METALFX_ENABLED=0 (native passthrough for A/B benchmarks)
  --real-icd <path>              Explicit path to real libMoltenVK.dylib (proxy mode)
  --telemetry <dir>              Export summary.json + frametimes.csv into <dir>
  --hud                          Enable Apple Metal Performance HUD (MTL_HUD_ENABLED=1)
  --debug                        Enable verbose MetalFX debug logs (METALFX_DEBUG=1)
  --timeout <sec>                Terminate launched process after <sec> seconds (0 = interactive)
  --steam-app-id <id>            Export SteamAppId & SteamGameId
  -h, --help                     Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mode) MODE="$2"; shift 2 ;;
        --sikarugir) SIKARUGIR_APP="$2"; shift 2 ;;
        --steam) LAUNCH_STEAM=1; shift ;;
        --dxvk) USE_DXVK=1; shift ;;
        --d9vk) USE_D9VK=1; shift ;;
        --scale) OUTPUT_SCALE="$2"; shift 2 ;;
        --render-scale) RENDER_SCALE="$2"; shift 2 ;;
        --color) COLOR_MODE="$2"; shift 2 ;;
        --max-fif) MAX_FIF="$2"; shift 2 ;;
        --fix-hdr) FIX_HDR=1; shift ;;
        --disabled) ENABLED=0; shift ;;
        --real-icd) REAL_ICD="$2"; shift 2 ;;
        --telemetry) TELEMETRY_DIR="$2"; shift 2 ;;
        --hud) HUD=1; shift ;;
        --debug) DEBUG=1; shift ;;
        --timeout) TIMEOUT_SEC="$2"; shift 2 ;;
        --steam-app-id) STEAM_APP_ID="$2"; shift 2 ;;
        --) shift; break ;;
        -h|--help) usage; exit 0 ;;
        *) break ;;
    esac
done

if [[ "$LAUNCH_STEAM" -eq 1 ]]; then
    if [[ -z "$SIKARUGIR_APP" ]]; then
        SIKARUGIR_APP="$HOME/Applications/Sikarugir/Steam.app"
    fi
    TARGET_BIN="$SIKARUGIR_APP/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steam.exe"
    TARGET_ARGS=("$@")
else
    if [[ $# -eq 0 ]]; then
        echo "ERROR: No target executable specified (or pass --steam)." >&2
        usage
        exit 1
    fi
    TARGET_BIN="$1"
    shift
    TARGET_ARGS=("$@")
fi

if [[ "$MODE" == "auto" ]]; then
    if [[ -n "$SIKARUGIR_APP" || "$TARGET_BIN" == *.exe || "$TARGET_BIN" == *.EXE ]]; then
        MODE="proxy"
    else
        MODE="layer"
    fi
fi

export METALFX_ENABLED="$ENABLED"
export METALFX_OUTPUT_SCALE="$OUTPUT_SCALE"
export METALFX_RENDER_SCALE="$RENDER_SCALE"
export METALFX_COLOR_MODE="$COLOR_MODE"
export METALFX_MAX_FRAMES_IN_FLIGHT="$MAX_FIF"
export METALFX_FIX_HDR_FORMATS="$FIX_HDR"
export METALFX_DEBUG="$DEBUG"
if [[ -n "$TELEMETRY_DIR" ]]; then
    mkdir -p "$TELEMETRY_DIR"
    export METALFX_TELEMETRY_DIR="$TELEMETRY_DIR"
fi
if [[ "$HUD" -eq 1 ]]; then
    export MTL_HUD_ENABLED=1
fi
if [[ -n "$STEAM_APP_ID" ]]; then
    export SteamAppId="$STEAM_APP_ID"
    export SteamGameId="$STEAM_APP_ID"
fi
if [[ "$ENABLED" -eq 1 ]]; then
    export MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS="${MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS:-1}"
fi
export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"

CMD=()
WORKDIR=""

if [[ "$MODE" == "layer" ]]; then
    if [[ ! -f "$LAYER_DIR/libVkLayer_metalfx.dylib" || ! -f "$LAYER_DIR/VkLayer_MACOS_metalfx.json" ]]; then
        echo "ERROR: Vulkan layer not found in $LAYER_DIR. Build the project first." >&2
        exit 1
    fi
    export VK_ADD_LAYER_PATH="$LAYER_DIR${VK_ADD_LAYER_PATH:+:$VK_ADD_LAYER_PATH}"
    if [[ -n "${VK_INSTANCE_LAYERS:-}" ]]; then
        export VK_INSTANCE_LAYERS="${VK_INSTANCE_LAYERS}:VK_LAYER_MACOS_metalfx"
    else
        export VK_INSTANCE_LAYERS="VK_LAYER_MACOS_metalfx"
    fi
    CMD=("$TARGET_BIN" ${TARGET_ARGS[@]+"${TARGET_ARGS[@]}"})
elif [[ "$MODE" == "proxy" ]]; then
    if [[ ! -f "$PROXY_DIR/libMoltenVK.dylib" ]]; then
        echo "ERROR: MoltenVK proxy not found in $PROXY_DIR. Build the project first." >&2
        exit 1
    fi

    if [[ -n "$SIKARUGIR_APP" ]]; then
        WINE_BIN="$SIKARUGIR_APP/Contents/SharedSupport/wine/bin/wine"
        WINEPREFIX_DIR="$SIKARUGIR_APP/Contents/SharedSupport/prefix"
        if [[ ! -x "$WINE_BIN" ]]; then
            echo "ERROR: Wine binary not found in Sikarugir wrapper: $WINE_BIN" >&2
            exit 1
        fi

        BASE_DYLD="$SIKARUGIR_APP/Contents/SharedSupport/wine/lib:$SIKARUGIR_APP/Contents/SharedSupport/wine/lib64:$SIKARUGIR_APP/Contents/Frameworks:$SIKARUGIR_APP/Contents/Frameworks/GStreamer.framework/Libraries:/usr/local/lib:/opt/homebrew/lib:/usr/lib:/usr/libexec:/usr/lib/system"

        if [[ -z "$REAL_ICD" ]]; then
            if [[ -f "/usr/local/lib/libMoltenVK.dylib" ]]; then
                REAL_ICD="/usr/local/lib/libMoltenVK.dylib"
            elif [[ -f "$SIKARUGIR_APP/Contents/Frameworks/moltenvkcx/libMoltenVK.dylib" ]]; then
                REAL_ICD="$SIKARUGIR_APP/Contents/Frameworks/moltenvkcx/libMoltenVK.dylib"
            elif [[ -f "$SIKARUGIR_APP/Contents/Frameworks/libMoltenVK.dylib" ]]; then
                REAL_ICD="$SIKARUGIR_APP/Contents/Frameworks/libMoltenVK.dylib"
            fi
        fi

        export WINEPREFIX="$WINEPREFIX_DIR"
        export WINEESYNC="${WINEESYNC:-1}"
        export WINEMSYNC="${WINEMSYNC:-1}"
        export ROSETTA_ADVERTISE_AVX="${ROSETTA_ADVERTISE_AVX:-1}"
        export CX_ROOT="$SIKARUGIR_APP/Contents/SharedSupport/wine"
        export WINEDLLPATH="$SIKARUGIR_APP/Contents/SharedSupport/wine/lib/x86_64-windows:$SIKARUGIR_APP/Contents/SharedSupport/wine/lib/i386-windows:$SIKARUGIR_APP/Contents/SharedSupport/wine/lib/x86_64-unix"

        PREPEND_PATHS=()
        if [[ "$USE_DXVK" -eq 1 && -d "$SIKARUGIR_APP/Contents/Frameworks/renderer/dxvk/wine" ]]; then
            PREPEND_PATHS+=("$SIKARUGIR_APP/Contents/Frameworks/renderer/dxvk/wine")
            export DXVK_ASYNC="${DXVK_ASYNC:-1}"
            export DXVK_STATE_CACHE="${DXVK_STATE_CACHE:-1}"
            export DXVK_LOG_LEVEL="${DXVK_LOG_LEVEL:-info}"
            EXTRA_WINE_DLLS="d3d11,d3d10core=n,b"
        fi
        if [[ "$USE_D9VK" -eq 1 && -d "$SIKARUGIR_APP/Contents/Frameworks/renderer/d9vk/wine" ]]; then
            PREPEND_PATHS+=("$SIKARUGIR_APP/Contents/Frameworks/renderer/d9vk/wine")
            export DXVK_ASYNC="${DXVK_ASYNC:-1}"
            export DXVK_STATE_CACHE="${DXVK_STATE_CACHE:-1}"
            EXTRA_WINE_DLLS="${EXTRA_WINE_DLLS:+$EXTRA_WINE_DLLS;}d3d9=n,b"
        fi
        if [[ ${#PREPEND_PATHS[@]} -gt 0 ]]; then
            IFS=:; export WINEDLLPATH_PREPEND="${PREPEND_PATHS[*]}"; unset IFS
        fi
        if [[ -n "$EXTRA_WINE_DLLS" ]]; then
            export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:+$WINEDLLOVERRIDES;}$EXTRA_WINE_DLLS"
        fi

        export DYLD_FALLBACK_LIBRARY_PATH="$PROXY_DIR:$BASE_DYLD"
        if [[ -n "$REAL_ICD" ]]; then
            export METALFX_REAL_ICD="$REAL_ICD"
        fi

        if [[ -f "$TARGET_BIN" ]]; then
            WORKDIR="$(cd "$(dirname "$TARGET_BIN")" && pwd)"
        fi
        CMD=("$WINE_BIN" "$TARGET_BIN" ${TARGET_ARGS[@]+"${TARGET_ARGS[@]}"})
    else
        export DYLD_FALLBACK_LIBRARY_PATH="$PROXY_DIR:/usr/local/lib:/opt/homebrew/lib${DYLD_FALLBACK_LIBRARY_PATH:+:$DYLD_FALLBACK_LIBRARY_PATH}"
        if [[ -n "$REAL_ICD" ]]; then
            export METALFX_REAL_ICD="$REAL_ICD"
        fi
        CMD=("$TARGET_BIN" ${TARGET_ARGS[@]+"${TARGET_ARGS[@]}"})
    fi
else
    echo "ERROR: Invalid mode '$MODE' (expected auto|layer|proxy)" >&2
    exit 1
fi

if [[ -n "$WORKDIR" ]]; then
    cd "$WORKDIR"
fi

if [[ "$TIMEOUT_SEC" -gt 0 ]]; then
    "${CMD[@]}" &
    CHILD_PID=$!
    ELAPSED=0
    while kill -0 "$CHILD_PID" 2>/dev/null && [[ "$ELAPSED" -lt "$TIMEOUT_SEC" ]]; do
        sleep 1
        ELAPSED=$((ELAPSED + 1))
    done
    if kill -0 "$CHILD_PID" 2>/dev/null; then
        kill -TERM "$CHILD_PID" 2>/dev/null || true
        sleep 2
        kill -KILL "$CHILD_PID" 2>/dev/null || true
    fi
    if [[ -n "$SIKARUGIR_APP" ]]; then
        EXE_BASENAME="$(basename "$TARGET_BIN")"
        pkill -f "$EXE_BASENAME" 2>/dev/null || true
    fi
    wait "$CHILD_PID" 2>/dev/null || true
else
    exec "${CMD[@]}"
fi
