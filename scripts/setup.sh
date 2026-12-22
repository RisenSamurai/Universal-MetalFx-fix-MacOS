#!/usr/bin/env bash
# First-time setup helper for MetalFX-Anywhere:
#   1. Clears macOS Gatekeeper quarantine attributes on downloaded .dylib / scripts
#   2. Creates ~/.config/metalfx-anywhere/metalfx.ini from template (if missing)
#   3. Prints ready-to-use commands for Sikarugir, CrossOver/Whisky, and Native Vulkan
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

echo "=== MetalFX-Anywhere Setup ==="

# 1. Remove Gatekeeper quarantine (harmless if already clean)
xattr -dr com.apple.quarantine "$ROOT_DIR" 2>/dev/null || true
chmod +x "$ROOT_DIR/scripts/"*.sh 2>/dev/null || true
echo "[OK] Cleared macOS Gatekeeper quarantine attributes in: $ROOT_DIR"

# 2. Install default user config if not already present
CFG_DIR="$HOME/.config/metalfx-anywhere"
CFG_FILE="$CFG_DIR/metalfx.ini"
if [[ ! -f "$CFG_FILE" && -f "$ROOT_DIR/metalfx.ini.example" ]]; then
    mkdir -p "$CFG_DIR"
    cp "$ROOT_DIR/metalfx.ini.example" "$CFG_FILE"
    echo "[OK] Created default config: $CFG_FILE"
else
    echo "[OK] Config ready: $CFG_FILE"
fi

if [[ -d "$ROOT_DIR/build/proxy" ]]; then
    PROXY_DIR="$ROOT_DIR/build/proxy"
    LAYER_DIR="$ROOT_DIR/build/layer"
else
    PROXY_DIR="$ROOT_DIR/proxy"
    LAYER_DIR="$ROOT_DIR/layer"
fi

cat <<EOF

Ready to use! Quick examples:

1) Launch Steam in Sikarugir (all DX11/Vulkan games inherit MetalFX 1.5x):
   $ROOT_DIR/scripts/run_with_metalfx.sh --steam --dxvk --scale 1.5 --hud

2) Generate a one-click Steam-MetalFX.app (with macOS Game Mode):
   $ROOT_DIR/scripts/create_wrapper_app.sh --name "Steam-MetalFX" -- --steam --dxvk --scale 1.5

3) CrossOver / Whisky Bottle Environment Variables (set once per bottle):
   DYLD_FALLBACK_LIBRARY_PATH=$PROXY_DIR:/usr/local/lib
   MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1
   MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION=1
   DXVK_ASYNC=1
   METALFX_OUTPUT_SCALE=1.5

4) Native macOS Vulkan App (Vulkan Layer):
   $ROOT_DIR/scripts/run_with_metalfx.sh --mode layer --render-scale 0.67 -- /path/to/app
EOF
