#!/bin/sh
# Installs the Rive Player Live panel for After Effects (macOS). The panel shows up in Window > Extensions after
# After Effects restarts. Unsigned extensions need the CEP debug mode, turned on here for CSXS 11 and 12.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
dest="$HOME/Library/Application Support/Adobe/CEP/extensions/com.riveplayer.live"
if [ ! -f "$here/lib/rive.js" ] || [ ! -f "$here/lib/rive.wasm" ]; then
  # the Rive web runtime (MIT) is not kept in the repository
  tmp="$(mktemp -d)"
  (cd "$tmp" && npm pack @rive-app/webgl2@2.57.1 --silent >/dev/null && tar xzf rive-app-webgl2-*.tgz)
  mkdir -p "$here/lib"
  cp "$tmp/package/rive.js" "$tmp/package/rive.wasm" "$here/lib/"
  rm -rf "$tmp"
fi
rm -rf "$dest"
mkdir -p "$dest"
cp -R "$here/CSXS" "$here/jsx" "$here/lib" "$here/index.html" "$here/panel.js" "$here/style.css" "$dest/"
# the native preview window, built by ../build.sh (the panel falls back to an error message without it)
live="${RV_BUILD:-$HOME/.cache/ae-plugin-deps/build-RivePlayer}/rv_live"
if [ -x "$live" ]; then
  mkdir -p "$HOME/Library/Application Support/RivePlayer"
  cp "$live" "$HOME/Library/Application Support/RivePlayer/rv_live"
else
  echo "warning: $live not found: run ../build.sh first, the preview window is not installed"
fi
defaults write com.adobe.CSXS.11 PlayerDebugMode 1
defaults write com.adobe.CSXS.12 PlayerDebugMode 1
echo "installed: $dest (restart After Effects, then Window > Extensions > Rive Player Live)"
