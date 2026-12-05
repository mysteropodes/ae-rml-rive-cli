# Rive Player (After Effects plugin)

An After Effects effect that plays a Rive file inside a layer, with the playback time and the view model properties as
keyable parameters. Documentation: [docs/rive-player-plugin.md](../../docs/rive-player-plugin.md).

```bash
./build.sh            # plugin + rv_frame, in ~/.cache/ae-plugin-deps/build-RivePlayer
./build.sh install    # copy into After Effects (After Effects closed)
./build.sh dist       # zip
```

Windows (compiled by the CI, not yet run in After Effects there): `.\build.ps1 runtime`, then `.\build.ps1`.
