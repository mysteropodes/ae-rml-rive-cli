// Rive Player core — renders a frame of a Rive CLI project at a given time, with view model values.
//
// Backend v0: the `rive` CLI in command-stream mode (`rive <dir> --commands`): one headless process per background
// shade, kept alive, driven over pipes (`data`, `advance`, `screenshot`). It plays everything the viewer plays (Luau
// scripts, shaders, text, layouts) with unsigned sources. The CLI composites on an opaque background, so the scene is
// rendered over black and over white and un-matted (a = 1 - (W - B)). A later backend (rive-runtime + Rive Renderer in
// process) only has to provide the same Source::frame().
//
// No After Effects dependency: shared by the plugin and the rv_frame tool.
#pragma once
#include <functional>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rv {

std::string supportDir();                 // ~/Library/Application Support/RivePlayer (created on demand)
std::string cacheDir();                   // ~/Library/Caches/RivePlayer
std::string registryPath();               // .../sources.tsv   (id <TAB> project folder)
std::string logPath();                    // .../riveplayer.log
void logLine(const std::string& s);       // timestamped line, never throws

std::string resolveSource(int id);                 // "" when unknown
int registerSource(const std::string& projectDir); // id (0 on failure)

struct Prop {            // one view model property of the default artboard (from the CLI's data-dump)
    std::string path;    // "rayon", "child/score"
    std::string type;    // number | boolean | color | string | trigger | enum ...
    std::string value;   // default, as the dump prints it (color = AARRGGBB)
};
struct Value {
    std::string path;
    std::string text;    // what `data path=text` takes
};
struct Frame {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;   // premultiplied RGBA8, top row first
};

// Optional hints from the host for one frame() call.
struct FrameHints {
    double frameStep = 0;             // the host's frame duration in seconds (0 = unknown)
    std::function<bool()> cancel;     // asked during long replays: true = give up now (the progress made is kept)
    bool cancelled = false;           // out: frame() returned false because cancel() said so
};

class Source {
public:
    // One Source per path, shared by every effect instance: a .riv file (rive-runtime + Rive Renderer, in process)
    // or a Rive CLI project folder / its rive.yaml (the rive CLI command stream).
    static std::shared_ptr<Source> open(const std::string& projectDir, std::string& err);
    virtual ~Source() = default;
    // The file's artboards, in file order. `artboard` below: 0 = the default one, n = artboards()[n - 1].
    virtual std::vector<std::string> artboards() = 0;
    virtual const std::vector<Prop>& props(int artboard = 0) = 0;   // view model of that artboard
    // Renders the artboard at `seconds`, laid out with fit=contain in width x height.
    // alpha=false: one pass, opaque (the viewer's background shows through transparent areas).
    virtual bool frame(double seconds, const std::vector<Value>& values, int width, int height, bool alpha, Frame& out, std::string& err,
                       int artboard = 0, bool live = false, FrameHints* hints = nullptr) = 0;
    // live: a changed value goes to the running state (fast editing; the picture then depends on the edit history)
    // instead of replaying the file from 0 with the new values (deterministic, but slow for heavy scripts).
    virtual std::string describe() = 0;   // one line for the log / UI
};

void closeAllSources();   // kills the CLI processes (plugin shutdown)

// PNG <-> RGBA8 (RvImage.mm, ImageIO; pixels are taken as stored, no colour conversion)
bool readPng(const std::string& path, int& w, int& h, std::vector<uint8_t>& rgba);
bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgbaStraight);

}  // namespace rv
