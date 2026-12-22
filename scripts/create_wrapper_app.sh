#!/usr/bin/env bash
# Generates a non-destructive macOS .app launcher wrapper (with Game Mode metadata)
# that runs any Sikarugir / CrossOver / Whisky or native Vulkan game with MetalFX-Anywhere.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

APP_NAME=""
OUT_DIR="$PROJECT_DIR/dist"
LAUNCHER_ARGS=()

usage() {
    cat <<EOF
Usage:
  $0 --name "<AppName>" [--out-dir <dir>] -- <run_with_metalfx.sh options & target>

Example:
  $0 --name "DeadIsland-MetalFX" -- \\
     --sikarugir "\$HOME/Applications/Sikarugir/Steam.app" --dxvk --scale 1.5 --hud \\
     -- "\$HOME/Applications/Sikarugir/Steam.app/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/DIRDE/DeadIslandRiptideGame.exe"
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --name) APP_NAME="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --) shift; LAUNCHER_ARGS=("$@"); break ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown arg: $1" >&2; usage; exit 1 ;;
    esac
done

if [[ -z "$APP_NAME" || ${#LAUNCHER_ARGS[@]} -eq 0 ]]; then
    usage
    exit 1
fi

SAFE_ID="$(printf '%s' "$APP_NAME" | tr '[:upper:]' '[:lower:]' | tr -cs 'a-z0-9' '-')"
BUNDLE_ID="org.metalfx-anywhere.launcher.${SAFE_ID}"
APP_DIR="$OUT_DIR/${APP_NAME}.app"
MACOS_DIR="$APP_DIR/Contents/MacOS"
RES_DIR="$APP_DIR/Contents/Resources"

rm -rf "$APP_DIR"
mkdir -p "$MACOS_DIR" "$RES_DIR"

cat > "$APP_DIR/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>${APP_NAME}</string>
    <key>CFBundleIdentifier</key>
    <string>${BUNDLE_ID}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>${APP_NAME}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>0.1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>GCSupportsGameMode</key>
    <true/>
    <key>LSSupportsGameMode</key>
    <true/>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
EOF

QUOTED_ARGS=""
for a in "${LAUNCHER_ARGS[@]}"; do
    QUOTED_ARGS+=" $(printf '%q' "$a")"
done

cat > "$MACOS_DIR/${APP_NAME}" <<EOF
#!/usr/bin/env bash
set -euo pipefail
export PATH="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
exec bash $(printf '%q' "$PROJECT_DIR/scripts/run_with_metalfx.sh")${QUOTED_ARGS}
EOF

chmod +x "$MACOS_DIR/${APP_NAME}"
codesign --force --deep --sign - "$APP_DIR" >/dev/null 2>&1 || true
echo "Created MetalFX-Anywhere wrapper app: $APP_DIR"
