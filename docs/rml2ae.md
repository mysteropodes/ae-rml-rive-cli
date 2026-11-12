# rml2ae: Rive CLI project to After Effects

`rml2ae` converts a Rive CLI project (`rive.yaml`, `scene.rml`, assets) into an After Effects (AE) project. It generates an ExtendScript (`.jsx`) that rebuilds the scene in AE, and AE saves the `.aep` itself. The `ae` command wraps the converter with build, incremental update, pull-back, render and compare commands.

The same `scene.rml` serves both tools. Iterate in the Rive viewer (`rive <project>`, real time) and send the result to After Effects at milestones. An editor file (`.rev`) first becomes a project with `rive create <dir> --from-rev=file.rev`.

This document covers the Rive-to-AE direction. For the reverse (`ae import`, AE project to Rive CLI project) and for the WGSL effect library, see the ae2rml documentation. Setup is in [install.md](install.md); agent setup is in [agents.md](agents.md).

## Contents

1. [Quick start](#quick-start)
2. [Requirements](#requirements)
3. [Comp organisation: `--layout industry` or `raw`](#comp-organisation)
4. [What converts, and how](#what-converts-and-how)
5. [ViewModels, data binding and Luau](#viewmodels-data-binding-and-luau)
6. [The `ae` command](#the-ae-command)
7. [Incremental updates](#incremental-updates)
8. [`ae pull`: bringing AE edits back](#ae-pull-bringing-ae-edits-back)
9. [The After Effects panel](#the-after-effects-panel)
10. [AE effects through RML comments](#ae-effects-through-rml-comments)
11. [Rive Shader plugin](#rive-shader-plugin)
12. [Side files](#side-files)
13. [Measured constants](#measured-constants)
14. [Known limits](#known-limits)

## Quick start

With After Effects open and the install done:

```bash
ae doctor my_project            # every line should read [ok]
ae build my_project             # new AE project + my_project/build/rml2ae/my_project.aep
ae diff my_project --times 1 2.5 4     # AE frames next to `rive --screenshot` (warns if the AE project is colour-managed or > 8 bpc)
```

Without the `ae` command on your PATH, the converter alone runs from the repository root:

```bash
.venv/bin/python -m rml2ae my_project                    # writes the .jsx and the report, does not run AE
.venv/bin/python -m rml2ae my_project --run              # also runs the script in the open AE, which saves the .aep
.venv/bin/python -m rml2ae my_project --shots 1 2.5      # AE frames vs `rive --screenshot`, side by side
```

Options of `python -m rml2ae <project>`:

| Option | Meaning |
|---|---|
| `--out <dir>` | Output folder (default `<project>/build/rml2ae`). |
| `--fps N` | Comp frame rate (default: the most common frame rate among the animations). |
| `--main <Artboard>` | Artboard to use as the main comp (default: the file's default artboard). |
| `--layout industry\|raw` | Comp organisation, see below (default `industry`). |
| `--keep-project` | Build into the open AE project instead of creating a new one. |
| `--incremental` | Incremental update of the open project (implies `--keep-project` and replace). |
| `--no-replay` | Do not replay Luau-scripted content through the Rive CLI. |
| `--all-animations` | Build a comp for every animation, not only the ones the state machine plays. |
| `--duration S` | Duration in seconds for looped content. |
| `--cuts "0:Intro,7.1:Chorus"` | Start of each shot (seconds, optional name) for the Montage comp, instead of the shots found in the RML. |
| `--no-montage` | No Montage comp and no Shots folder. |
| `--run` | Execute the generated script in the open After Effects. |
| `--shots t1 t2 …` | Compare AE and Rive frames at the given times. |

Outputs are `<name>.jsx`, `<name>.ae-report.md` (what was converted, approximated or left out) gradient presets (`.ffx`) and helper PNGs (mesh rows, gradient mattes).

## Requirements

- macOS, After Effects 2024 or later (developed and measured against After Effects 2026), with `aerender`.
- The Rive CLI (`rive`) on the PATH, for verification, screenshots and Luau replay.
- Python 3.9+ with Pillow, NumPy and fontTools (the installer creates the environment).
- ffmpeg, only for `ae render --out file.mp4`.
- The fonts used by the project installed in macOS. AE looks fonts up by PostScript name; `ae doctor <project>` lists the font files.
- In After Effects, the preference **Scripts & Expressions › Allow Scripts to Write Files and Access Network** must be on.
- `rml2ae/schema.json` holds the property keys and names of all Rive types, generated from the rive-runtime headers by `rml2ae/tools/make_schema.py`. Regenerate it when a CLI release adds types or properties (checked against CLI 1.8.0: no change); `python tools/check_schema_cli.py` checks it against the installed CLI's `rive schema` (run in CI).

## Comp organisation

`--layout industry` (the default) builds the project the way a motion designer would, without changing a pixel compared with `--layout raw` (measured on several test projects: 0% of pixels differing by more than 8/255). `raw` creates one layer per Rive element.

With `industry`:

- **One shape layer per group.** A `Node` whose subtree contains only simple shapes becomes a single shape layer. The node's transform and keys live on the layer. Each sub-node and shape inside is a **vector group** with its own keyed transform, and group opacity is native (no opacity expression). Neighbouring isolated shapes, and neighbouring groups made only of shapes, share one layer named `Parent · A…B`. A group whose position is keyed keeps its own layer: there X and Y stay separated, so `ae pull` reads its eases back exactly.
- Kept as separate layers: gradients (native Gradient Fill / Stroke, one vector group per paint), feathered shapes, blend modes, clips, internal data bindings, skins and bones.
- **No useless nulls.** An identity node (no transform, no keys, no clip, no binding) creates no null. A node that carries a single static leaf (shape, text or image without its own rotation or scale) is folded: the leaf takes the node's animation and bindings, and the node's offset moves into the anchor point (exact).
- `ae pull` reads groups too, through `<project>.groups.json` (group path inside its layer to Rive id), and divides the opacity of a folded node by that of its leaf. Keys rewritten identically (2D position of a group, constant x, per-frame baking) are no longer detected as edits: values are compared, not keys.

- **Cuts.** A layer only exists while its element can be seen: its in and out points are set to the frames where its opacity and its ancestors' are above 0. A film's shots, switched by opacity keys in Rive, show as an edit in the timeline. The opacity keys stay (they still draw any gap inside the window).
- **Tidy pass.** Once the build is done, every null that does nothing is dissolved: no child, or static (no key, no expression but the opacity propagation, no effect, 2D) with children that can take its transform. AE re-expresses each child in the grandparent's space, keys included; the pass picks a time where the whole new parent chain is invertible (a parent keyed from scale 0 would otherwise break it). What each dissolved null was is stored in the folder `rml2ae tidy` (comments of its numbered sub-folders), and `ae pull` uses it to read the child back in its Rive parent's space: in Python for chains without rotation, by rebuilding the nulls for the time of the read otherwise.

- **One-layer precomps lifted.** A clip precomp of the same animation that holds a single layer (once its root null is dissolved) and is used by one plain layer (no effect, no mask, no time remap other than identity within 1 ms) disappears: its layer goes up into the user's comp, where the precomp layer was, with its track matte. The precomp layer's opacity (the clipped node's: value, keys, expression) moves onto the lifted layer when that layer's own is a plain 100 %, and `ae pull` reads it back as the node's. Nested artboards are never lifted (their comp holds another animation's keys).

Measured on a 72 s film (19 shots): nulls 1 456 → 267, shape layers 1 443 → 1 102, comps 362 → 196, project items 3 848 → 734. 16 of 19 frames identical to the previous build within 2/255, two differ on 0.004 % and 0.007 % of pixels (anti-aliasing); at the 19th (40 s) the previous build was wrong (74 % of pixels off from the Rive render, a double clip precomp hid the scene) and the lifted one matches Rive (0.3 %). A dry `ae pull` on the untouched project lists 16 changes, all of them already listed with the previous build (it listed 204).

Remaining nulls are animated controllers (cameras, three-copy RGB split and similar).

### Montage: one comp per shot

When the main artboard is a film, the build also makes a **Montage** comp with one comp per shot, so the film can be composited shot by shot and read by tools that expect an edit comp (one layer per shot in the order of their in points, such as storyboard scripts).

- **Shots.** The elements at the top of the main artboard (or under a root node that spans the whole film) that are seen during part of the animation only and follow one another without overlapping. If some of them hold a nested artboard, only those count, so a title or a flash over a shot is not a shot. A sequence of states (one comp per animation) gives one shot per state. `--cuts "0:Intro,7.1:Chorus,12.5"` sets the cuts by hand. Fewer than two shots means no montage.
- **Shot comps.** `Shot 01 · <name>` shows the main comp through the shot's window, parented to a `Camera` null: moving, scaling or shaking that null frames the shot without touching the film. At rest the shot is pixel-identical to the film, and `ae pull` keeps reading the main comp. `<main comp> · Montage` lays the shot comps end to end, shot 1 on top, one label colour every other shot and a marker naming each at its start.
- **Folders.** Each shot has a folder `Shots/Shot 01 · <name>/` holding its comp and, in `Nested` and `Footage` sub-folders, the nested comps and footage that only this shot uses. Anything that two shots, or the time between shots, use stays in the build's `Nested` or `Footage`. Moving an item between folders never changes a render.

```
<film> (rml2ae)/
├── <main comp>              the whole film (ae pull reads it)
├── <main comp> · Montage    one layer per shot
├── Shots/
│   ├── Shot 01 · Opening/
│   │   ├── Shot 01 · Opening    Camera null > the film, seen through the shot
│   │   ├── Nested/              comps only this shot uses
│   │   └── Footage/             images, sequences, sounds only this shot uses
│   └── Shot 02 · …
├── Artboards/  Nested/  Footage/    what is shared
└── rml2ae tidy
```
- **Rebuilds.** Each build clears the previous montage first (its items go back to `Nested` / `Footage`), before the tidy pass, then makes a new one. The comps are tagged `rml2ae:montage` and `rml2ae:shot:NN` in their comment, so `ae pull` ignores them.

**Feather** (Rive CLI 1.3: `Feather` in a `Fill`, `fillRule="clockwise"`) becomes a solid of the fill colour cut by a per-path mask, with a mask feather of 1.25 x the feather strength and no expansion (measured: 0.09% mean difference on an offset drop shadow, a glow and a moving shape). It is placed under or over the shape according to paint order. Inner feather is approximated by a mask (reported). AE's Gaussian Blur is not used here because it is not rendered by `saveFrameToPng`.

## What converts, and how

### Core elements

| RML | After Effects |
|---|---|
| `Artboard` + `Fill` | A comp (dimensions; background = solid). Duration = the played animation, or the longest nested content. |
| State machine entry state, `AnimationState` (+ exit-time chain) | The comp plays that animation. A chain becomes a "sequence" comp of precomps named `Artboard · Animation`. |
| `NestedArtboard` | A precomp (collapsed if the artboard does not clip). `NestedRemapAnimation.time` (0..1) becomes a keyed Time Remap; `NestedSimpleAnimation` becomes a played precomp. |
| `Node` (x, y, rotation in radians, scale, opacity) | A null (or folded/grouped, see above). Children are parented. Opacity is propagated by expression (`value * parent.opacity/100`) when not grouped. |
| `Node` + `ClippingShape` | A precomp of the subtree (in the parent's space, 3x canvas for deep nodes) with a copy of the clip as alpha track matte. |
| `Node` + `LayerMask` | The same precomp, with a copy of the mask source (its own precomp, painted as it is, in the source's space) as track matte of the mode's type: alpha, alpha inverted, luma, luma inverted. A source Rive does not draw (`sourceDraws` false) becomes a precomp switched off. Read as `maskFlags` or as `maskModeValue` / `isVisible` / `sourceDraws`. A node with both a clip and a mask keeps the clip only (AE: one track matte per layer). |
| `Shape` + `PointsPath` (Straight, CubicDetached, Mirrored, Asymmetric), `Rectangle`, `Ellipse`, `Polygon`, `Star`, `Triangle` | Shape layer, one group per `Shape`. Keyed vertices become path keys. |
| `Fill` / `Stroke` + `SolidColor` (keyed colour), cap/join/thickness, `fillRule`, `TrimPath`, `DashPath` | Fill, Stroke, Trim Paths, Dashes. |
| `Stroke` `position` inside / outside | AE strokes are always centred: each paint of the Shape gets its own vector group with a copy of the paths, and the stroke's paths are moved by Offset Paths of ±width/2 (keyed and bound with the width, line join from the stroke). `ae2rml` reads that back as the same position. On an open path the offset goes sideways (approx). |
| Gradients (fill and stroke) | Native Gradient Fill / Gradient Stroke, any number of stops, alpha included; start/end points and opacity keyable. Each paint of the shape gets its own vector group holding a copy of the paths, so paint order is kept. A lone two-stop gradient whose colours are keyed stays a Gradient Ramp (keyable colours) when a Ramp is exact. |
| `Image` (+ regular keyed `Mesh`) | Image layer (anchor = origin). A mesh becomes one strip per row plus Corner Pin. |
| `Text` + `TextStylePaint` + `TextValueRun` + `FontAsset` | Text layer (PostScript name read from the TTF, size, leading, tracking, justification, paragraph box). |
| `TextModifierGroup` + `TextModifierRange` | Text animator (Position, Rotation, Opacity, Scale) with a selector (units, index or %, Start/End); `strength` maps to Amount. |
| `LinearAnimation` (hold, linear, cubic `CubicEaseInterpolator`) | AE keys. A CSS-style ease becomes `KeyframeEase(speed, influence)` on both keys of the segment. Other interpolators become linear (approximate). |
| `blendModeValue` | Blend mode (by name or numeric value). |
| `ScriptedDrawable` with `ScriptInputArtboard` | The input artboard placed as a precomp (the script's own rendering is not applied unless replayed, see below). |
| Bones and skins | Bones become nulls (forward kinematics by parenting). Skinned paths are baked per frame. |
| `LayoutComponent` + `LayoutComponentStyle` (flex) | Each LayoutComponent a null whose position expression solves the artboard's layout again (rml2ae/layout.py, the Yoga subset Rive uses: row / column and reversed, gaps, padding, border, margin, fixed / fill / hug sizes, the nine alignments and space between); its x / y and their keys stay on top, as Rive composes them. A `Layout · <artboard>` null carries a slider per fixed size, gap and padding (keyed when Rive keys them): edit one and the boxes follow. The layout's Fill / Stroke draw a rectangle (corner radius from the style) sized by the same solve, under its children. A Rectangle or Ellipse whose Shape sits directly in a layout with a style takes the layout's size, as in Rive (its size expression reads the same solve). Wrap, grid, absolute position, percent units, min / max, aspect ratio, clipped layouts and nested artboard layouts keep the CLI replay. CI compares the Rive runtime's screenshot with a copy placed by the solver (`tools/layout_check.py`). |
| State machine with inputs, blend states or Any State transitions (first layer) | The artboard comp, driven by a controller null `State Machine · <name>`: one effect control per input (Checkbox for a boolean or a trigger, Slider for a number), keyable. One precomp per (state, animation) above a "Base pose" layer; an expression on the controller replays the layer frame by frame from 0 with the Rive runtime rules (conditions, Any State first, trigger used once, exit time, mix duration in ms or %, blend 1D and direct weights) and the precomps take their Time Remap and opacity from it. A guide text layer shows the current state. Key the inputs to play an interaction. |

### Not converted

Events, and state machine layers after the first (a note goes in the report). A flex layout outside the solved subset (see above) is replayed through the Rive CLI like a Luau script (pixel-exact, not editable); the reason goes in the report. Anything not converted is listed in `<name>.ae-report.md`.

## ViewModels, data binding and Luau

| RML | After Effects |
|---|---|
| Linked artboard `Fill` (`isVisible`, `opacity`) | A "Background" solid with an expression. |
| `ViewModel` + default instance | A comp `VM · <name>`: a `ViewModel` null with a Slider (number), Checkbox (boolean), Color Control (colour) and a guide text layer (string). Values are those of the default instance. |
| `DataBindContext` (source path ids to property key) | An expression on the AE property: x, y, rotation, scale, opacity, isVisible, fill or stroke colour, thickness, trim, text source, text-animator strength. Converters and nested paths give the raw value plus a note. |
| `ScriptInputNumber` / `ScriptInputBoolean` / `ScriptInputColor` on a script | Effect controls `Luau: <name>` on the script's null (Slider, Checkbox, Color Control; input keys become AE keys). `ae pull` writes edited unkeyed values back to `propertyValue`, and the next build replays the script with them. |
| `ScriptedDrawable` / `ScriptedLayout` without an input artboard | **Replay through the Rive CLI**: a temporary copy of the project keeps only the element and its ancestors, is rendered twice (black and white background), un-matted into straight alpha, and the PNG sequence is imported at the comp's frame rate and placed in world space. `--no-replay` disables it. A cache lives in `build/rml2ae/replay/`, keyed by the isolated RML, the script and shader sources and the frame rate, so a changed input re-renders. |
| Script with `ScriptInputArtboard` + `context:shader("x")` | If the Rive Shader plugin is installed, the shader runs as is (see below). Otherwise `x.wgsl` is recognised from the fields of its `struct Params` (grain, wobble, displace, vignette, tick) and approximated with native effects (Noise, `wiggle()`, Turbulent Displace, masked vignette) in a comp `<artboard> + FX`, then `+ FX (stepped)` with Posterize Time when the script steps its own clock. Values come from the ViewModel, then from the `num(vm, "x", default)` calls in the Luau. |

Textures produced by another pass of a script (the same artboard instanced with different ViewModel values) are declared in `ae_passes.json`; rml2ae then clones the comp tree per pass with its own `VM · <name> [pass]` copy and retargets the binding expressions.

## The `ae` command

`ae` runs from any directory. It uses the repository's `.venv` and works on a project folder.

```
ae doctor [<project>]
ae templates
ae build <project> [--main X] [--replace [--full]] [--no-replay] [--fps N]
ae watch <project> [--main X]
ae render <project> [--comp X] [--range a-b | --advance t] [--out dir|file.mp4] [--rs T] [--om T]
ae screenshot <project> --advance t [--comp X] [--out file.png]
ae diff <project> --times t1 t2 ...
ae pull <project> [--dry] [--comp X]
ae import <file.aep> <project> [...]
ae help
```

| Command | What it does |
|---|---|
| `doctor [<project>]` | Checks After Effects (and, while it runs, that no dialog blocks it), `aerender`, the Rive CLI, ffmpeg, Python dependencies and the Rive Shader plugin. With a project: that `scene.rml` exists, how many fonts and whether their files are present, and the artboards. Exit code 1 if anything is `[!!]`. |
| `templates` | Lists the render-settings and output-module templates of the running AE (their names are localised). |
| `build <project>` | Converts and runs the script in the open AE: new project, `.aep` saved under `build/rml2ae/`. |
| `build --replace` | Updates the **open** AE project incrementally: only comps whose RML changed are rebuilt, your edits elsewhere stay. `--full` replaces everything. |
| `watch <project>` | Incremental update every time `scene.rml` or an asset (`.rml .png .luau .wgsl .json .ttf`) changes. |
| `render <project>` | Headless render with `aerender` to a PNG sequence (`f[####].png`). `--out file.mp4` encodes through ffmpeg (H.264, yuv420p). `--range a-b` selects frames, `--advance t` one frame at time `t`, `--comp` a comp (default: the top comp of the last build), `--rs` / `--om` render-settings and output-module templates (defaults are the "Best Settings" and "PNG" templates, in the AE language). |
| `screenshot <project> --advance t` | One frame at time `t` (a single-frame render). |
| `diff <project> --times t1 t2 …` | AE frames from the open project next to `rive --screenshot`, as side-by-side images. |
| `pull <project>` | Writes your AE edits back into `scene.rml`. `--dry` lists them only; `--comp X` restricts to one comp. |
| `import <file.aep> <project>` | The reverse direction (ae2rml); needs no AE. See the ae2rml documentation. |

Notes:

- `build`, `watch`, `pull` and `diff` need After Effects running (ExtendScript has no headless mode on macOS). `render` and `screenshot` use `aerender` and need a saved project.
- In `--replace` and `watch` modes, rendering reads the **open** project, which must be saved (the build prints `unsaved` otherwise).
- Save the AE project before `--replace` or `watch`, and do not leave a dialog open in AE during a build: scripts would be blocked.
- When After Effects stops on a modal dialog (a script error, a missing file, a question), `build`, `watch`, `pull` and `diff` stop after about 20 seconds and print the dialog's text, instead of waiting for their timeout. On macOS this reads AE's windows through System Events, which needs the terminal allowed in **System Settings › Privacy & Security › Accessibility**; without it the commands only stop at the timeout. On Windows it needs nothing. `ae doctor` says whether detection works and whether AE is blocked now.
- Logs go to `build/rml2ae/<name>.ae.log`; the report is `build/rml2ae/<name>.ae-report.md`.
- `render` has a start-up cost (about 13 seconds) plus roughly 1.5 seconds per frame in the reference measurements. There is no real-time AE viewer outside AE: `render` and `screenshot` are renders.

## Incremental updates

Every comp carries a tag in its `comment` (`rive:<artboard>|<animation>`, `…|seq`, `…|looped`, `…|clip`, `vm:<id>`). Every layer carries the Rive id of its element (`rive:0:287` on the main layer; `rive:0:287+…` on its auxiliary layers such as gradient PNG or matte; `head+` on a comp's background). **Do not rename or clear these comments**: incremental update and `ae pull` depend on them.

The generated script is split into blocks (comp header, element, child element). Their fingerprints are written to `build/rml2ae/<name>.manifest.json` at the end of each successful build. On `--replace`, `watch` or the panel button, rml2ae compares fingerprints:

- Element unchanged and its layer still there: kept, along with your effects, masks and edits on that layer. Its children are examined in turn.
- Element changed (or you deleted its layer): the old layer subtree is removed and recreated **at the same place in the stack** (otherwise above its previous sibling, otherwise at the bottom of its parent). Children are recreated with it; parenting and inherited opacity expressions are redone.
- Element added: created at its place in drawing order. Element removed from the RML: its layers are removed.
- Comp header changed (size, duration, background): the comp is rebuilt whole and layers using it are relinked with `replaceSource`, so their edits stay. A comp that disappeared is deleted. Already imported media are reused.
- Layers you added in a kept comp (without a `rive:` comment) are never touched.

A key that changes in state A changes the carried-over values in state B, so the affected elements of B are rebuilt too; this is expected. `--full` rebuilds everything.

A dry test that needs no AE: `python3 -m rml2ae.tests.sim_incremental`.

## `ae pull`: bringing AE edits back

Edits you make in the open AE project return to `scene.rml`:

- Scope: the transform of each layer tagged `rive:<id>`: x, y, rotation, scaleX, scaleY, opacity and the hidden (eye) flag; and the contents of its shapes (below).
- As an attribute when the property has no keys in AE; as keys of the comp's animation otherwise. AE eases are converted back to `CubicEaseInterpolator` by exact inversion of the build mapping; linear and hold are kept.
- Static values are read from the comp of the artboard's first animation; keys are read in each animation comp.
- A single key on a property that is not keyed in the RML is treated as a value carried over from an earlier state, and ignored.
- Ignored: matte layers, `[skinned]` layers, clipped precomps and auxiliary `+` layers.
- Groups (industry layout) are read through `<project>.groups.json`.
- Shape contents, read by rank inside each shape's group as the build wrote them (one AE path per Rive path, in order; the paints in reverse order):
  - fill and stroke **colour** (`SolidColor.colorValue`, alpha from the AE fill / stroke opacity, except on a paint hidden by `isVisible="false"`, which AE shows at 0 %). Keyed colours become `KeyFrameColor`, linear or hold. A `SolidColor` keyed for the first time gets an id;
  - stroke **thickness**, static or keyed;
  - **Rectangle / Ellipse**: width, height and position (the origin is taken back out of AE's centred position);
  - **paths** (`PointsPath`): vertices and tangents. The vertex type follows the tangents (straight, mirrored, asymmetric, detached). A static path is rewritten whole, so it may gain or lose vertices if none of them is animated. Path keys become keys on each vertex property; the vertex count must stay the RML's. AE path keys carry no ease from the build: where AE says linear on a frame the RML eased, the RML's ease stays.
  - A path or a paint **added** in AE to a shape: the shape's own ones are found in order (same kind, same geometry or colour), the new ones are written at their rank (paths in AE order, paints reversed). When that does not work out (one deleted, or one added while another changed colour), that part is not pulled and the list says so. Mattes, gradient fills and properties driven by an expression (data binding) are not read.
- Groups are matched by name (the build names each vector group after its element), so a group added or moved among its siblings does not shift the others; a level where a group was renamed or deleted falls back to ranks.

### What you add in AE

- **A layer** added to an animation comp (or a copy of a built layer: Duplicate keeps the comment, the copy is the one with the higher layer id) becomes a new element:
  - a null → `Node`; a solid → `Shape` (`Rectangle` + `Fill`); a shape layer → a `Shape` when it holds one plain vector group (identity transform, anchor point 0, as the build makes a shape), else a `Node` with one element per vector group (a group of paths and paints a `Shape`, a group of groups a `Node`);
  - paths, rectangles (roundness → `cornerRadiusTL`), ellipses, fills and strokes (cap, join) as above, keys included; the layer and group transforms, keyed in the comp's animation when AE keys them; an anchor point goes into the children's coordinates;
  - its parent: the AE parent layer's element when it is a node, the artboard when unparented. Parented to a shape (Rive hangs nothing from a shape), it becomes the shape's sibling with the shape's transform composed, when the shape is static and unrotated;
  - its place: the RML child order follows the AE stack (Rive draws the first child on top);
  - not pulled, and listed: text, footage, precomp and adjustment layers, cameras, lights, 3D layers, track matte layers; on a pulled layer, its effects, masks, track matte, blend mode and in / out points;
  - the AE layer is then tagged with its new id (`build/rml2ae/_pull_tags.jsx`, run by `ae pull` and by the panel), and the manifest marks it stale: the next `ae build` replaces it, in place, by what the RML now says (a layer of its own, or inside a run of shapes or a grouped node). A layer added in another comp than the artboard's first animation is still in every animation of the artboard in Rive (the list says so).
- **A vector group** added to a layer the build grouped (a node of shapes, a run of sibling shapes): a new `Shape` or `Node` among its siblings, at its rank. A group added beside a shape's own group (a layer of one shape) has no place in Rive: listed, not pulled.

The RML is rewritten as text (attributes and `<KeyedProperty>` blocks only), then checked with `rive --verify`. The manifest is marked up to date for the pulled elements, so the next `build --replace` does not rebuild them and their AE effects stay.

Not pulled: gradients, Polygon / Star / Triangle shapes, skinned paths, cap / join / dashes / trim of an existing stroke, text edited in AE; keys that fall between frames (rounded to the animation's frame grid); layers or groups deleted in AE.

## The After Effects panel

`rml2ae/panel/Rive.jsx` is a dockable ScriptUI panel. The installer copies it to the AE `Scripts/ScriptUI Panels` folder and writes the repository path into it. In AE open **Window › Rive.jsx**, choose the project folder, then:

- **Update from RML → this project**: generates the script with Python and runs it in AE, replacing the previous import incrementally.
- **Pull this project's edits → RML**: the `ae pull` operation.
- **Rive viewer**: opens the project in the Rive CLI viewer from a terminal.
- **Report**: opens the conversion report.

The panel is the intended way to update AE when you decide to; the `ae` command is the same engine for terminals, scripts, renders and diffs. If you move the repository, re-run the installer so the panel points at the new location.

## AE effects through RML comments

Rive has no effects (shadows, blurs). Declare them as XML comments immediately before the element that receives them. Rive ignores comments (`rive --verify` accepts them); rml2ae places native AE effects on the element's main layer.

```xml
<!-- ae: DropShadow x=2 y=6 blur=12 color=#33000000 -->
<!-- ae: GaussianBlur radius=8 -->
<!-- ae: Glow color=#FFFFFF radius=20 intensity=1 -->
<!-- ae: Tint black=#000000 white=#FFFFFF amount=100 -->
<!-- ae: effect "ADBE Gaussian Blur 2" 0001=20 0002=1 -->
<Shape name="card" ...>
```

- Colours are `#AARRGGBB`, or `color=#000000 opacity=0.2`.
- The last form is raw: any effect `matchName` followed by its parameter indices and values.
- Several comments stack in order. Note that stacked Drop Shadows composite on top of each other (measured), so multiple Figma-style shadows should be merged into one.
- Measured in After Effects 2026: Drop Shadow opacity is 0..255; direction is in degrees clockwise from the top; softness is about the Figma blur radius, with alpha scaled by 0.8 to match Figma density; Gaussian Blur radius is about equal to the Figma radius (doubling it erases a 200 px band).
- Inner shadow has no scriptable native effect (layer styles cannot be scripted): it is reported, not applied.
- The effect library is `rml2ae/effects.py`.

Related rules measured while converting vector boards:

- Shape gradient colours cannot be written by a script (measured in AE 2026: touching `ADBE Vector Grad Colors` raises a modal error that try/catch does not catch). rml2ae writes one animation preset per gradient (`<name>_gradient_<id>.ffx`, a copy of a template in `rml2ae/presets` with its gradient XML replaced) and applies it with `applyPreset`; points, type, opacity and stroke settings are then set by the script.
- Gradient Ramp points are in comp coordinates and ignore parenting, so a Ramp is used only on a shape that is neither parented nor rotated; otherwise a gradient PNG with a matte is used (also for any gradient with alpha). This is the path for skinned shapes, the artboard background, and any gradient when the presets are missing; a gradient that is not its shape's only paint is then drawn in its middle stop colour.
- Rive draws the **last** paint of a shape on top; AE draws the **topmost** item of the group on top. Paints are therefore added in reverse order.
- A clipping source without a paint (Rive clips by geometry) receives a white fill so it can serve as a matte.
- A JPEG file named `.png` cannot be imported by AE.

## Rive Shader plugin

The Rive Shader plugin is an After Effects effect that runs a Rive `.wgsl` post-process shader unchanged on a layer. When it is installed, rml2ae uses it for scripts that call `context:shader("x")` instead of approximating with native effects; without it, the approximations above are used. `ae doctor` reports whether it is installed. Build, install and parameter conventions are documented in [rive-shader-plugin.md](rive-shader-plugin.md).

## Side files

Optional files next to `scene.rml`:

- `ae_passes.json`: texture passes of a post-process (ViewModel overrides per pass and per texture).
- `ae_audio.json`: audio layers, for example `[{"comp": "Main", "file": "build/soundtrack.wav", "at": 0}]`.

## Measured constants

Measured against After Effects 2026 with the Montserrat typeface; useful when writing text by hand.

- Rive: first baseline = top of the box + hhea ascender x size; the bounds height of one line = 1.164 x size.
- AE: `addBoxText` centres the box on the layer origin; first baseline = box top + 0.743 x size.
- Keyframe order: BEZIER everywhere, then eases, then HOLD last.
- Setting `layer.parent` rewrites the child's whole transform; set position, rotation and scale afterwards.
- A null is a solid at 0% opacity.
- A collapsed precomp with a track matte is rasterised at its comp's size.

## Known limits

- Bezier ease interpolators other than CSS-style cubic ones become linear.
- Keyed gradient stop colours or positions keep their first values on native gradients (a lone two-stop gradient a Ramp renders exactly keeps its keys). Skinned shapes and the artboard background still use a Ramp or a PNG matte.
- Flex layouts outside the solved subset are replayed as a PNG sequence; text, images and nested artboards inside a layout sit at their x / y (they do not size it). Layout transitions (`animationStyleType`) jump instead of animating. Events and state machine layers after the first are not converted.
- Luau-scripted content is replayed as a PNG sequence; only its script inputs are editable (effect controls).
- A state machine plays from keyed inputs, not from pointer listeners; listeners are not converted.
- Without the Rive Shader plugin, shaders are approximated by native effects and only the common patterns are recognised.
- Inner shadows and AE layer styles cannot be written.
- `ae pull` covers transforms, keys, eases, visibility, colours, strokes, paths, layers / groups / paths / paints added in AE (see above) and unkeyed Luau script inputs; deletions, text and gradients are not pulled.
- Text metrics depend on fonts installed in macOS and on the constants above.
- One After Effects at a time: the `ae` command acts on the AE that is open.
- Every conversion writes a report; read `<name>.ae-report.md` after each build to see what is `exact`, `approx` or `unsupported` before trusting pixel parity.
