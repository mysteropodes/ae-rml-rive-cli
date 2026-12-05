# Rive Player: After Effects plugin

Rive Player is an After Effects effect (SmartFX, under **Rive > Rive Player**, match name `RIVE RivePlayer`) that
plays a Rive file inside a layer. The playback time and the file's view model properties are effect parameters, so a
Rive animation can be retimed and driven with keyframes in After Effects, without rendering an image sequence first.

Status: prototype. macOS on Apple Silicon, developed and tested in After Effects 26.x. No Windows build yet. 8 bits
per channel from the Rive side (the effect accepts 8, 16 and 32 bpc projects and converts).

## What it reads

| source | reader | speed (1920x1080, Apple M4 Max) |
|---|---|---|
| a **`.riv`** file (exported by the Rive editor, or `rive <project> --publish=local`) | [rive-runtime](https://github.com/rive-app/rive-runtime) and the Rive Renderer on Metal, inside the plugin | 1 to 20 ms per frame, real alpha |
| a **Rive CLI project folder** (`rive.yaml`), unpublished sources | the `rive` CLI, kept alive as a command stream | about 0.3 s per frame |

The in-process reader runs Luau scripts (signed or not), text, layouts, script canvases (post effects), the scripts'
WGSL shaders and the audio API (silent: nothing plays out of After Effects). The project folder reader exists for
work in progress: every save of the sources shows up in After Effects, no publish needed. For smooth playback, publish
the project and pick the `.riv`.

## Parameters

| # | name | |
|---|---|---|
| 1 | Source | id of the source in the registry (set by the button) |
| 2 | Load Rive project... | file dialog: a `.riv`, or a project folder |
| 3 | Layer time | on: the Rive time is the layer time |
| 4 | Time (s) | keyable; the Rive time when Layer time is off. This is the retiming control |
| 5 | Transparent background | off: opaque frame |
| 6-17 | N1..N12 | the view model's number properties, renamed after them |
| 18-23 | B1..B6 | boolean properties |
| 24-27 | C1..C4 | colour properties |

The generic parameters take the names and default values of the file's default view model instance when the source is
loaded. Errors never open a dialog: the frame is empty, the reason is in the Source parameter's name and in
`~/Library/Application Support/RivePlayer/riveplayer.log`.

From a script: write `id<TAB>path` lines in `~/Library/Application Support/RivePlayer/sources.tsv`, then
`effect.property(1).setValue(id)`.

## Time

State machines and scripts only run forward. Playing forward advances the scene in 1/60 s steps; going back makes a
fresh instance and replays it from 0 without drawing. A file keeps up to four playing instances, so two layers reading
the same `.riv` at different times do not replay each other. View model values are applied at the frame being
rendered: exact when frames are rendered in order, approximate when jumping in time on a stateful scene.

## Build and install

Requirements: Xcode with its **Metal Toolchain** component (`xcodebuild -downloadComponent MetalToolchain`), CMake,
Ninja, and the free **Adobe After Effects SDK** unzipped in `~/.cache/ae-plugin-deps/AfterEffectsSDK`.

rive-runtime (MIT) is built once, next to the SDK:

```bash
cd ~/.cache/ae-plugin-deps
git clone https://github.com/rive-app/rive-runtime && cd rive-runtime/renderer
../build/build_rive.sh ninja release --with_rive_tools --with_rive_scripting --with_rive_audio=external
```

`--with_rive_scripting` turns the Luau VM on, `--with_rive_tools` lets unsigned scripts run, and
`--with_rive_audio=external` gives scripts their audio API without opening an audio device. The plugin was developed
against commit `1dde319`. The build's last step (linking `path_fiddle`) may fail with the external audio option; the
libraries the plugin links are complete before that.

```bash
cd rml2ae/plugin_riv
./build.sh            # plugin + rv_frame, in ~/.cache/ae-plugin-deps/build-RivePlayer
./build.sh install    # copy into After Effects (After Effects must be closed)
./build.sh dist       # zip
```

Without the rive-runtime build the plugin still compiles, with the project folder reader only.

**Unsigned plugin.** The build is signed ad hoc, not with an Apple Developer ID. The first time After Effects loads
it, macOS may block it: allow it once in **System Settings > Privacy & Security**, then relaunch After Effects.

## rv_frame

The same core without After Effects, to check a file and measure it:

```bash
rv_frame file.riv --props                      # the view model properties
rv_frame file.riv -t 1 -t 2 -s 1920x1080 -o /tmp/out
rv_frame project_folder -t 1 -d radius=90 --opaque -o /tmp/out
```

## How it works

- `src/RvCore.{h,cpp}`: `rv::Source::frame(time, values, width, height, alpha)` returns premultiplied RGBA8. No After
  Effects dependency. A path ending in `.riv` goes to the in-process reader, a folder to the CLI stream.
- `src/RvRive.mm`: one Metal device and one `RenderContext` for the process. The file is imported through a
  `DeferredSession`: each frame is recorded (2D, script canvases, script GPU passes) and replayed on the real context,
  the way rive-runtime's own `tests/player` does. Without it `Canvas:beginFrame()` fails in scripts. The frame is
  drawn in a private RGBA8 texture and read back.
- `CliSource` in `src/RvCore.cpp`: `rive <folder> --commands`, driven with `data`, `advance` and `screenshot`. The CLI
  draws on an opaque background, so two working copies of the project (black and white artboard fill, in
  `~/Library/Caches/RivePlayer/`) give the alpha: `a = 1 - (W - B)`. A scene that fills its frame is detected and
  captured once. The project itself is never written.
- `src/RivePlayer.cpp`: the effect. It renders at After Effects' preview resolution.

## Limits

- 8 bits per channel, no motion blur, no trigger or string parameters, default artboard and default state machine
  only.
- Script inputs are not exposed, only view model properties: bind what you want to key to the view model.
- A `.riv` whose scripts use shaders needs their Metal variant in the file; a file published by an old CLI may lack
  it for some shaders (`context:shader()` then returns nil).
- Fonts and images that are not embedded in the `.riv` are looked up next to the file.
