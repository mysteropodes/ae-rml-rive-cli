# Rive Player: After Effects plugin

Rive Player is an After Effects effect (SmartFX, under **Rive > Rive Player**, match name `RIVE RivePlayer`) that
plays a Rive file inside a layer. The playback time and the file's view model properties are effect parameters, so a
Rive animation can be retimed and driven with keyframes in After Effects, without rendering an image sequence first.

Status: prototype. macOS on Apple Silicon is the platform it is developed and tested on, in After Effects 26.x.
**Windows x64: the port is written and compiled by the CI, but it has never been loaded in After Effects on Windows**
(see [Windows](#windows)). 8 bits per channel from the Rive side (the effect accepts 8, 16 and 32 bpc projects and
converts).

## What it reads

| source | reader | speed (1920x1080, Apple M4 Max) |
|---|---|---|
| a **`.riv`** file (exported by the Rive editor, or `rive <project> --publish=local`) | [rive-runtime](https://github.com/rive-app/rive-runtime) and the Rive Renderer (Metal on macOS, Direct3D 11 on Windows), inside the plugin | 1 to 20 ms per frame, real alpha |
| a **Rive CLI project folder** (`rive.yaml`), unpublished sources | the `rive` CLI, kept alive as a command stream | about 0.3 s per frame |

The in-process reader runs Luau scripts (signed or not), text, layouts, script canvases (post effects), the scripts'
WGSL shaders and the audio API (silent: nothing plays out of After Effects). The project folder reader exists for
work in progress: every save of the sources shows up in After Effects, no publish needed. For smooth playback, publish
the project and pick the `.riv`.

## Parameters

| # | name | |
|---|---|---|
| 1 | Source | id of the source in the registry (set by the button) |
| 2 | Load Rive project... | file dialog: a `.riv`, or a project folder (on Windows: its `rive.yaml`) |
| 3 | Artboard | 0: the file's default artboard; n: its n-th artboard. The parameter's label shows the name, as in `Artboard 2/5: Intro` |
| 4 | Layer time | on: the Rive time is the layer time |
| 5 | Time (s) | keyable; the Rive time when Layer time is off. This is the retiming control |
| 6 | Transparent background | off: opaque frame |
| 7 | Live edit (fast) | on: a changed view model value is applied to the state already reached, so editing a parameter stays real time even on a heavy script. Off: the file is replayed from 0 with the new values (the picture then never depends on the edit history, but a heavy script takes seconds per change) |
| 8 | **View Model** (group) | collapsed by default; holds the view model parameters below, all keyable |
| 9-20 | N1..N12 | the view model's number properties, renamed after them |
| 21-26 | B1..B6 | boolean properties |
| 27-30 | C1..C4 | colour properties |

The generic parameters take the names and default values of the chosen artboard's default view model instance when
the source is loaded or the artboard changes. Artboards are numbered in file order (`rv_frame file.riv --artboards`
lists them); two layers can show two artboards of the same file. In a project folder, each artboard restarts the CLI,
so keep one artboard per project there. Errors never open a dialog: the frame is empty, the reason is in the Source parameter's name and in
`~/Library/Application Support/RivePlayer/riveplayer.log`.

From a script: write `id<TAB>path` lines in `~/Library/Application Support/RivePlayer/sources.tsv`, then
`effect.property(1).setValue(id)`.

## Time

State machines and scripts only run forward. Playing forward advances the scene in 1/60 s steps; going back makes a
fresh instance and replays it from 0 without drawing. A file keeps up to six playing instances, so two layers reading
the same `.riv` at different times do not replay each other. View model values are applied at the frame being
rendered: exact when frames are rendered in order, approximate when jumping in time on a stateful scene.

To keep a heavy script responsive, three things happen around a replay. The frames just before the requested time are
kept, since the host asks for them next when it caches backward. A fresh instance is always prepared ahead on a
background thread, so the script's init is not paid on the render thread. And when catching up in time proves slow
(a simulation that runs only a few times faster than real time), checkpoints are prepared in the background along the
timeline with the current values: a jump then starts from the nearest one instead of from 0. This applies to files
whose scripts use neither a canvas nor a GPU pass; the others replay synchronously. Renders stay identical to a direct
replay; the cost is memory (two instances per checkpoint, at most a dozen checkpoints) and low-priority background CPU after a value changes.

## Live panel (real-time preview)

The effect answers After Effects, which asks for frames at any time in any order; a scripted simulation only runs
forward, so a heavy script cannot be real time there. The **Rive Player Live** panel (`rml2ae/plugin_riv/panel`, a CEP
extension) plays the `.riv` continuously instead, so editing a view model value is always real time. Inside After
Effects the picture is shown by `rv_live`, a floating native window using the plugin's own renderer (the panel's
embedded Chromium is too slow for heavy files); the panel keeps the controls and drives the window through two small
files in the support folder. Opened in a browser, the panel renders with the Rive web runtime instead.

- **From layer** loads the file, artboard and values of the Rive Player effect on the selected layer; **Open…** loads
  any `.riv`.
- Each number has a slider (its span is guessed from the default value and widens on demand; double-click resets) and a field: click to type, or drag on the name or the field (Shift ×10, Alt ×0.1). The left column shows
  the effect parameter each property maps to (N1..N12, B1..B6, C1..C4); "—" marks a property the effect has no slot
  for, editable in the preview only.
- **Send to effect** writes the values to the effect, as keyframes at the current time when "as keyframes" is ticked
  or the parameter already has keyframes. **Restart** replays from 0 with the current values.
- Install on macOS: the release package's `install.command` installs the effect, the panel and the preview window
  (After Effects closed). From source: `build.sh`, then `rml2ae/plugin_riv/panel/install.sh`. Then Window >
  Extensions > Rive Player Live.
- Without `rv_live` (not installed, or on Windows) the panel draws the file itself with the Rive web runtime, which
  is slower inside After Effects.
- Run `build.sh` before `install.sh`: it builds `rv_live`, which the installer copies beside the plugin's log.
- Used in After Effects 26 on macOS (Apple Silicon). The preview window is macOS only. The panel
  shows the Rive file alone, not the composition, and reads `.riv` files, not project folders.

## Build and install

Prebuilt macOS (Apple Silicon) package: see the repository's releases. Unzip, quit After Effects, run
`install.command`. `./build.sh dist` rebuilds that package.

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

### Windows

Written from the macOS version and compiled by the CI (MSVC for the plugin code, clang for rive-runtime); **not yet
run in After Effects on Windows**: expect to report problems. What differs from macOS:

- the `.riv` reader draws with Direct3D 11 (feature level 11.1; the software adapter when there is no GPU, or with
  `RV_D3D_WARP=1`);
- the registry and the log are in `%APPDATA%\RivePlayer`, the working copies of CLI projects in
  `%LOCALAPPDATA%\RivePlayer\Cache`;
- the Rive CLI is looked up in `%USERPROFILE%\.rive\bin\rive.exe`, then on the `PATH` (or set `RIVE_CLI`).

Requirements: Visual Studio 2022 (or its Build Tools) with "Desktop development with C++", and the Adobe After
Effects SDK for Windows unzipped in `%LOCALAPPDATA%\ae-plugin-deps\AfterEffectsSDK`. For the rive-runtime build
also Git for Windows, Python 3, GNU make and clang (the "C++ Clang tools for Windows" component, or LLVM).

```powershell
cd rml2ae\plugin_riv
.\build.ps1 runtime      # once: clones rive-runtime at the pinned commit and builds its libraries (long)
.\build.ps1              # RivePlayer.aex + rv_frame.exe, staged in %USERPROFILE%\AE-Dev-Plugins
.\build.ps1 install      # copy into After Effects' Plug-ins folder (After Effects closed, administrator rights)
.\build.ps1 -CoreOnly    # rv_frame.exe only, no After Effects SDK needed
```

**Unsigned plugin.** The build is signed ad hoc, not with an Apple Developer ID. The first time After Effects loads
it, macOS may block it: allow it once in **System Settings > Privacy & Security**, then relaunch After Effects.

## rv_frame

The same core without After Effects, to check a file and measure it:

```bash
rv_frame file.riv --props                      # the view model properties
rv_frame file.riv --artboards                  # the artboards, numbered
rv_frame file.riv -a 3 -t 1 -o /tmp/third      # the third artboard
rv_frame file.riv -t 1 -t 2 -s 1920x1080 -o /tmp/out
rv_frame project_folder -t 1 -d radius=90 --opaque -o /tmp/out
```

## How it works

- `src/RvCore.{h,cpp}`: `rv::Source::frame(time, values, width, height, alpha)` returns premultiplied RGBA8. No After
  Effects dependency. A path ending in `.riv` goes to the in-process reader, a folder to the CLI stream.
- `src/RvRiveSource.inl`: the `.riv` reader. The file is imported through a `DeferredSession`: each frame is recorded
  (2D, script canvases, script GPU passes) and replayed on the real context, the way rive-runtime's own
  `tests/player` does. Without it `Canvas:beginFrame()` fails in scripts. The frame is drawn in a private RGBA8
  texture and read back. One device and one `RenderContext` for the process, from the platform file: `src/RvRive.mm`
  (Metal) or `src/RvRive_d3d11.cpp` (Direct3D 11).
- `CliSource` in `src/RvCore.cpp`: `rive <folder> --commands`, driven with `data`, `advance` and `screenshot`. The CLI
  draws on an opaque background, so two working copies of the project (black and white artboard fill, in
  `~/Library/Caches/RivePlayer/`) give the alpha: `a = 1 - (W - B)`. A scene that fills its frame is detected and
  captured once. The project itself is never written.
- `src/RivePlayer.cpp`: the effect. It renders at After Effects' preview resolution.

## Limits

- 8 bits per channel, no motion blur, no trigger or string parameters, the artboard's default state machine only.
- Script inputs are not exposed, only view model properties: bind what you want to key to the view model.
- A `.riv` whose scripts use shaders needs their Metal variant in the file; a file published by an old CLI may lack
  it for some shaders (`context:shader()` then returns nil).
- Fonts and images that are not embedded in the `.riv` are looked up next to the file.
