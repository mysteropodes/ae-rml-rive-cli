#!/bin/sh
# Rive Player for After Effects — installer for the prebuilt macOS package (double-click, or run in Terminal).
# Installs, for the current user only and without a password:
#   - the Rive Player Live panel            -> ~/Library/Application Support/Adobe/CEP/extensions/com.riveplayer.live
#   - its preview window (rv_live)          -> ~/Library/Application Support/RivePlayer/rv_live
#   - the Rive Player effect (.plugin)      -> After Effects' Plug-Ins folder when it is writable, else it tells you
#                                              where to copy it by hand
# The package is not signed with an Apple Developer ID: this script clears the download quarantine flag on the files
# it installs, so that macOS lets After Effects load them. Read it before running it if you want to check.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
if pgrep -f "MacOS/After Effects$" >/dev/null 2>&1; then
  echo "Quit After Effects first, then run this installer again."
  exit 1
fi

ext="$HOME/Library/Application Support/Adobe/CEP/extensions/com.riveplayer.live"
rm -rf "$ext"
mkdir -p "$ext"
cp -R "$here/panel/." "$ext/"
xattr -dr com.apple.quarantine "$ext" 2>/dev/null || true
# unsigned panels need After Effects' CEP debug mode
defaults write com.adobe.CSXS.11 PlayerDebugMode 1
defaults write com.adobe.CSXS.12 PlayerDebugMode 1
echo "panel installed:  $ext"

sup="$HOME/Library/Application Support/RivePlayer"
mkdir -p "$sup"
cp "$here/rv_live" "$sup/rv_live"
chmod +x "$sup/rv_live"
xattr -d com.apple.quarantine "$sup/rv_live" 2>/dev/null || true
echo "preview window:   $sup/rv_live"

done_plugin=0
for app in "/Applications/Adobe After Effects "*; do
  dir="$app/Plug-Ins"
  [ -d "$dir" ] && [ -w "$dir" ] || continue
  rm -rf "$dir/RivePlayer.plugin"
  cp -R "$here/RivePlayer.plugin" "$dir/RivePlayer.plugin"
  xattr -dr com.apple.quarantine "$dir/RivePlayer.plugin" 2>/dev/null || true
  echo "effect installed: $dir/RivePlayer.plugin"
  done_plugin=1
done
if [ "$done_plugin" = 0 ]; then
  xattr -dr com.apple.quarantine "$here/RivePlayer.plugin" 2>/dev/null || true
  echo
  echo "The effect was NOT copied: After Effects' Plug-Ins folder is not writable without a password."
  echo "Copy RivePlayer.plugin from this folder into:"
  echo "  /Applications/Adobe After Effects <version>/Plug-Ins/"
fi
echo
echo "Start After Effects: the effect is under Effect > Rive > Rive Player,"
echo "the panel under Window > Extensions > Rive Player Live."
