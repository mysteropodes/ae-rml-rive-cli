Rive Player for After Effects — macOS, Apple Silicon (prototype)

  RivePlayer.plugin      the effect: plays a .riv in a layer; time and view model values are keyable parameters
  panel/                 the Rive Player Live panel: real-time preview and editing of the view model values
  rv_live                the panel's preview window (same renderer as the effect)
  install.command        installs the three for the current user

Install: quit After Effects, double-click install.command (right-click > Open the first time, since the package is
not signed with an Apple Developer ID). If it cannot write into After Effects' Plug-Ins folder it says where to copy
RivePlayer.plugin by hand.

Use: Effect > Rive > Rive Player on a layer, Load a .riv. For a heavy scripted file, open Window > Extensions >
Rive Player Live, select the layer, From layer: the file plays in a floating window in real time; adjust the values,
then Send to effect.

Documentation and source: https://github.com/mysteropodes/ae-rml-rive-cli (docs/rive-player-plugin.md)

Licences: the effect and rv_live statically link rive-runtime (MIT) and the libraries it builds with (Luau, HarfBuzz,
SheenBidi, Yoga, miniaudio, libpng, libjpeg, libwebp, zlib). panel/lib holds the Rive web runtime @rive-app/webgl2
(MIT). Each under its own licence.
