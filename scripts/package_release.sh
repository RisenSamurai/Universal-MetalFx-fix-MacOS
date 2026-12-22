#!/usr/bin/env bash
# Builds Universal (x86_64 + arm64) Release artifacts, audits zero non-system deps,
# runs unit tests, and packages MetalFX-Anywhere-v<version>-macos-universal.tar.gz + SHA256SUMS.txt.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
VERSION="${1:-0.1.0}"
BUILD_DIR="$PROJECT_DIR/build"
DIST_DIR="$PROJECT_DIR/dist"
PKG_NAME="MetalFX-Anywhere-v${VERSION}-macos-universal"
STAGE_DIR="$DIST_DIR/$PKG_NAME"
ARCHIVE="$DIST_DIR/${PKG_NAME}.tar.gz"

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

echo "=== [1/5] Building Universal (x86_64 + arm64) Release ==="
cmake -S "$PROJECT_DIR" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
cmake --build "$BUILD_DIR"

echo "=== [2/5] Running Unit Tests ==="
"$BUILD_DIR/test_config"

echo "=== [3/5] Auditing Universal Architectures & System-Only Dependencies ==="
for dylib in "$BUILD_DIR/proxy/libMoltenVK.dylib" "$BUILD_DIR/layer/libVkLayer_metalfx.dylib"; do
    ARCHS="$(lipo -info "$dylib")"
    echo "$ARCHS"
    if [[ "$ARCHS" != *"x86_64"* || "$ARCHS" != *"arm64"* ]]; then
        echo "ERROR: $dylib is not a Universal x86_64+arm64 binary!" >&2
        exit 1
    fi
    NON_SYS="$(otool -L "$dylib" | grep -E '^[[:space:]]+' | awk '{print $1}' | grep -vE '^(@rpath/|/System/Library/Frameworks/|/usr/lib/)' || true)"
    if [[ -n "$NON_SYS" ]]; then
        echo "ERROR: $dylib links non-system libraries:" >&2
        echo "$NON_SYS" >&2
        exit 1
    fi
done
echo "Dependency audit passed: 0 non-system dependencies."

echo "=== [4/5] Staging Release Package ==="
rm -rf "$STAGE_DIR" "$ARCHIVE"
mkdir -p "$STAGE_DIR/proxy" "$STAGE_DIR/layer" "$STAGE_DIR/scripts"

cp "$BUILD_DIR/proxy/libMoltenVK.dylib" "$STAGE_DIR/proxy/"
cp "$BUILD_DIR/layer/libVkLayer_metalfx.dylib" "$STAGE_DIR/layer/"
cp "$BUILD_DIR/layer/VkLayer_MACOS_metalfx.json" "$STAGE_DIR/layer/"
cp "$PROJECT_DIR/scripts/run_with_metalfx.sh" "$STAGE_DIR/scripts/"
cp "$PROJECT_DIR/scripts/create_wrapper_app.sh" "$STAGE_DIR/scripts/"
cp "$PROJECT_DIR/scripts/setup.sh" "$STAGE_DIR/scripts/"
chmod +x "$STAGE_DIR/scripts/"*.sh
cp "$PROJECT_DIR/metalfx.ini.example" "$STAGE_DIR/"
cp "$PROJECT_DIR/LICENSE" "$STAGE_DIR/"
if [[ -f "$PROJECT_DIR/README.md" ]]; then
    cp "$PROJECT_DIR/README.md" "$STAGE_DIR/"
fi

echo "=== [5/5] Creating Archive & SHA256SUMS.txt ==="
tar -czf "$ARCHIVE" -C "$DIST_DIR" "$PKG_NAME"
(
    cd "$DIST_DIR"
    shasum -a 256 "${PKG_NAME}.tar.gz" > SHA256SUMS.txt
)

echo ""
echo "Release ready:"
ls -lh "$ARCHIVE" "$DIST_DIR/SHA256SUMS.txt"
cat "$DIST_DIR/SHA256SUMS.txt"
