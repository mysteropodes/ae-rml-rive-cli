// rv_frame — the plugin's core without After Effects: render frames of a Rive CLI project to PNG and time them.
//   rv_frame <project-dir> [-t seconds]... [-d path=value]... [-s WxH] [--opaque] [-o out_prefix] [--props]
// Several -t render in the given order through one session (forward = advance, backward = reload + replay).
#include "RvCore.h"
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: rv_frame <project-dir> [-t s]... [-d path=value]... [-s WxH] [--opaque] [-o prefix] [--props] [--artboards] [-a n]\n"); return 2; }
    std::vector<double> times;
    std::vector<rv::Value> values, edits;
    bool live = false;
    double step = 0;
    bool png = true;
    double pause = 0;
    std::vector<double> jumps;
    int w = 1920, h = 1080;
    bool alpha = true, listProps = false, listArtboards = false;
    int artboard = 0;
    std::string prefix = "frame";
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-t" && i + 1 < argc) times.push_back(std::atof(argv[++i]));
        else if (a == "-d" && i + 1 < argc) { std::string kv = argv[++i]; size_t e = kv.find('='); if (e != std::string::npos) values.push_back({kv.substr(0, e), kv.substr(e + 1)}); }
        else if (a == "-s" && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &w, &h);
        else if (a == "-o" && i + 1 < argc) prefix = argv[++i];
        else if (a == "--edit" && i + 1 < argc) { std::string kv = argv[++i]; size_t e = kv.find('='); if (e != std::string::npos) edits.push_back({kv.substr(0, e), kv.substr(e + 1)}); }
        else if (a == "--live") live = true;
        else if (a == "--jump" && i + 1 < argc) jumps.push_back(std::atof(argv[++i]));   // times rendered after the edits, with the edited values
        else if (a == "--pause" && i + 1 < argc) pause = std::atof(argv[++i]);   // seconds of rest before each --edit
        else if (a == "--no-png") png = false;   // timings only
        else if (a == "--step" && i + 1 < argc) step = std::atof(argv[++i]);   // the host's frame duration: frames before a replay are kept
        else if (a == "--opaque") alpha = false;
        else if (a == "--props") listProps = true;
        else if (a == "--artboards") listArtboards = true;
        else if (a == "-a" && i + 1 < argc) artboard = std::atoi(argv[++i]);
    }
    std::string err;
    auto src = rv::Source::open(argv[1], err);
    if (!src) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    if (listArtboards) { int k = 0; for (auto& n : src->artboards()) std::printf("artboard %d %s\n", ++k, n.c_str()); }
    if (listProps) for (auto& p : src->props(artboard)) std::printf("prop %-24s %-8s %s\n", p.path.c_str(), p.type.c_str(), p.value.c_str());
    int n = 0;
    for (double t : times) {
        if (pause > 0 && n > 0) std::this_thread::sleep_for(std::chrono::duration<double>(pause));   // lets the background instance get ready
        rv::Frame f;
        auto t0 = std::chrono::steady_clock::now();
        rv::FrameHints hints;
        hints.frameStep = step;
        if (!src->frame(t, values, w, h, alpha, f, err, artboard, live, &hints)) { std::fprintf(stderr, "t=%g: %s\n", t, err.c_str()); src.reset(); rv::closeAllSources(); return 1; }
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        // premultiplied -> straight for the PNG
        std::vector<uint8_t> s = f.rgba;
        size_t transparent = 0, partial = 0;
        for (size_t i = 0; i < s.size(); i += 4) {
            unsigned a = s[i + 3];
            if (a == 0) ++transparent; else if (a < 255) { ++partial; for (int c = 0; c < 3; ++c) s[i + c] = (uint8_t)std::min(255u, (s[i + c] * 255u + a / 2) / a); }
        }
        char name[1024];
        std::snprintf(name, sizeof name, "%s_%02d_t%.3f.png", prefix.c_str(), n++, t);
        if (png) rv::writePng(name, f.width, f.height, s);
        std::printf("t=%7.3f s  %dx%d  %7.1f ms  transparent %.1f %%  semi %.1f %%  -> %s\n", t, f.width, f.height, ms,
                    100.0 * transparent / (s.size() / 4), 100.0 * partial / (s.size() / 4), name);
    }
    // --edit path=value (repeatable): after the last time, change one value and render the same time again, as a
    // slider drag does in After Effects; --live selects the plugin's "Live edit" policy
    for (auto& e : edits) {
        bool found = false;
        for (auto& v : values) if (v.path == e.path) { v.text = e.text; found = true; }
        if (!found) values.push_back(e);
        if (pause > 0) std::this_thread::sleep_for(std::chrono::duration<double>(pause));
        rv::Frame f;
        const double t = times.empty() ? 0 : times.back();
        auto t0 = std::chrono::steady_clock::now();
        if (!src->frame(t, values, w, h, alpha, f, err, artboard, live)) { std::fprintf(stderr, "edit: %s\n", err.c_str()); break; }
        std::printf("edit %s=%s at t=%.3f  %7.1f ms  (%s)\n", e.path.c_str(), e.text.c_str(), t,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), live ? "live" : "replay from 0");
    }
    for (double t : jumps) {
        if (pause > 0) std::this_thread::sleep_for(std::chrono::duration<double>(pause));
        rv::Frame f;
        auto t0 = std::chrono::steady_clock::now();
        rv::FrameHints hints;
        hints.frameStep = step;
        if (!src->frame(t, values, w, h, alpha, f, err, artboard, live, &hints)) { std::fprintf(stderr, "jump: %s\n", err.c_str()); break; }
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        char name[1024];
        std::snprintf(name, sizeof name, "%s_jump_t%.3f.png", prefix.c_str(), t);
        if (png) {
            std::vector<uint8_t> s = f.rgba;
            for (size_t i = 0; i < s.size(); i += 4) { unsigned a = s[i + 3]; if (a && a < 255) for (int c = 0; c < 3; ++c) s[i + c] = (uint8_t)std::min(255u, (s[i + c] * 255u + a / 2) / a); }
            rv::writePng(name, f.width, f.height, s);
        }
        std::printf("jump t=%7.3f s  %7.1f ms\n", t, ms);
    }
    rv::closeAllSources();
    return 0;
}
