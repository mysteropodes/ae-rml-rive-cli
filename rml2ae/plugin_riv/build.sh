#!/bin/zsh
# Build RivePlayer.plugin (arm64): CMake+Ninja -> PiPL (Rez) -> ad hoc signature. The bundle stays in the build
# folder (~/.cache/ae-plugin-deps/build-RivePlayer): nothing is loaded by After Effects until `install`.
#   ./build.sh            build the plugin + rv_frame
#   ./build.sh clean      wipe the build dir first
#   ./build.sh install    + copy to After Effects' Plug-Ins, or ~/AE-Dev-Plugins when that is not writable (After Effects closed)
#   ./build.sh dist       + zip the plugin next to the build
set -euo pipefail
HERE="${0:A:h}"
DEPS="$HOME/.cache/ae-plugin-deps"
AE_SDK="${AE_SDK:-$DEPS/AfterEffectsSDK}"
BUILD="$DEPS/build-RivePlayer"
[[ "${1:-}" == "clean" ]] && rm -rf "$BUILD"
# the Command Line Tools SDK 27 breaks the link (see ../plugin/build.sh): use Xcode's own SDK
XCODE_SDK=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
[[ -z "${SDKROOT:-}" && -d "$XCODE_SDK" ]] && export SDKROOT="$XCODE_SDK"
mkdir -p "$BUILD"

cmake -S "$HERE" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DAE_SDK="$AE_SDK" >/dev/null
cmake --build "$BUILD" --target flagcheck RivePlayer rv_frame rv_live

eval "$("$BUILD/flagcheck" | sed 's/^/export /; s/=/="/; s/$/"/')"
PIPL_R="$BUILD/RivePlayerPiPL.r"
sed -e "s|@RV_NAME@|$RV_NAME|; s|@RV_MATCH_NAME@|$RV_MATCH_NAME|; s|@RV_CATEGORY@|$RV_CATEGORY|; s|@RV_SUPPORT_URL@|$RV_SUPPORT_URL|" \
    -e "s|@RV_VERSION@|$RV_VERSION|; s|@RV_OUT_FLAGS@|$RV_OUT_FLAGS|; s|@RV_OUT_FLAGS2@|$RV_OUT_FLAGS2|" \
    "$HERE/src/RivePlayerPiPL.r.in" > "$PIPL_R"
PLUGIN="$BUILD/RivePlayer.plugin"
mkdir -p "$PLUGIN/Contents/Resources"
Rez -useDF -d __MACH__ \
    -i "$AE_SDK/Examples/Headers" -i "$AE_SDK/Examples/Resources" -i "$AE_SDK/Examples/Util" \
    -o "$PLUGIN/Contents/Resources/RivePlayer.rsrc" "$PIPL_R"
echo -n "eFKTFXTC" > "$PLUGIN/Contents/PkgInfo"
echo "PiPL: out_flags=$RV_OUT_FLAGS out_flags2=$RV_OUT_FLAGS2 version=$RV_VERSION match='$RV_MATCH_NAME'"
codesign --force --sign - --timestamp=none "$PLUGIN" >/dev/null 2>&1
codesign -dv "$PLUGIN" 2>&1 | grep -E "Format|Signature=" | head -2 | sed 's/^/   /'
echo "built: $PLUGIN (not installed)"

if [[ "${1:-}" == "install" ]]; then
    # After Effects' own Plug-Ins folder when it is writable (or $AE_PLUGIN_DIR), else ~/AE-Dev-Plugins: link that
    # folder into Plug-Ins once (sudo ln -s ~/AE-Dev-Plugins "<After Effects>/Plug-Ins/Dev") and no install needs sudo
    AE_DIR="${AE_PLUGIN_DIR:-/Applications/Adobe After Effects 2026/Plug-Ins}"
    [[ -w "$AE_DIR" ]] || AE_DIR="$HOME/AE-Dev-Plugins"
    AE_PLUG="$AE_DIR/RivePlayer.plugin"
    if pgrep -f "MacOS/After Effects$" >/dev/null; then
        echo "install: quit After Effects first"; exit 1
    fi
    mkdir -p "$AE_PLUG" && rsync -a --delete "$PLUGIN/" "$AE_PLUG/" && echo "installed: $AE_PLUG"
fi
if [[ "${1:-}" == "dist" ]]; then
    # one folder: the effect, the Live panel with its web runtime, the preview window, an installer
    PKG="$BUILD/dist/RivePlayer-macos-arm64"
    rm -rf "$BUILD/dist" && mkdir -p "$PKG/panel"
    if [[ ! -f "$HERE/panel/lib/rive.wasm" ]]; then
        TMP="$(mktemp -d)"
        ( cd "$TMP" && npm pack @rive-app/webgl2@2.57.1 --silent >/dev/null && tar xzf rive-app-webgl2-*.tgz )
        mkdir -p "$HERE/panel/lib" && cp "$TMP/package/rive.js" "$TMP/package/rive.wasm" "$HERE/panel/lib/"
    fi
    cp -R "$PLUGIN" "$PKG/RivePlayer.plugin"
    cp -R "$HERE/panel/CSXS" "$HERE/panel/jsx" "$HERE/panel/lib" "$HERE/panel/index.html" "$HERE/panel/panel.js" "$HERE/panel/style.css" "$PKG/panel/"
    cp "$BUILD/rv_live" "$PKG/rv_live"
    cp "$HERE/tools/install_macos.command" "$PKG/install.command" && chmod +x "$PKG/install.command"
    cp "$HERE/tools/dist_readme.txt" "$PKG/README.txt"
    find "$PKG" -name "._*" -delete
    ( cd "$BUILD/dist" && rm -f ../RivePlayer-macos-arm64.zip && ditto -c -k --norsrc --keepParent RivePlayer-macos-arm64 ../RivePlayer-macos-arm64.zip )
    echo "zip: $BUILD/RivePlayer-macos-arm64.zip"
fi
