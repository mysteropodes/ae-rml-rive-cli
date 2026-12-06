// The .riv reader shared by every GPU backend: a .riv played by rive-runtime (Luau scripting on) and drawn by the Rive
// Renderer, in process. Included once, by the platform file that implements the `gpu` functions below
// (RvRive.mm: Metal, RvRive_d3d11.cpp: Direct3D 11). Compiled with rive-runtime's own flags (no RTTI, no exceptions,
// its WITH_RIVE_* defines).
#include "RvCore.h"
#include "RvRive.h"

#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/relative_local_asset_loader.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/render_context_impl.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/rive_renderer.hpp"
#include "rive/scene.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_boolean_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_color_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_number_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_string_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_runtime.hpp"

#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace rv {

// What a platform provides: one device and one RenderContext for the process, and per reader a surface (an RGBA8
// texture the Rive Renderer draws into, with what it takes to read it back).
namespace gpu {
struct Surface;
bool ensure(std::string& err);                 // creates the device and the RenderContext on first use
rive::gpu::RenderContext* context();
const char* backendName();
Surface* makeSurface(int w, int h, std::string& err);
void freeSurface(Surface* s);                  // nullptr is fine
rive::gpu::RenderTarget* target(Surface* s);
// Submits the frame open on the context into `rt` (a script canvas).
void flush(rive::gpu::RenderTarget* rt, uint64_t frameNumber);
// Submits the frame open on the context into the surface, then copies it to `rgba` (w * h * 4 bytes, top row first).
bool flushAndRead(Surface* s, uint64_t frameNumber, uint8_t* rgba);
struct Scope { Scope(); ~Scope(); void* pool = nullptr; };   // wraps one call from the host (an autorelease pool on macOS)
}  // namespace gpu

namespace {

// Everything that touches the GPU context or a Luau VM runs under this one lock.
std::mutex g_gpuMutex;
uint64_t g_frameNumber = 0;

const char* typeName(rive::DataType t) {
    switch (t) {
        case rive::DataType::number: return "number";
        case rive::DataType::boolean: return "boolean";
        case rive::DataType::color: return "color";
        case rive::DataType::string: return "string";
        case rive::DataType::trigger: return "trigger";
        case rive::DataType::enumType: return "enum";
        case rive::DataType::viewModel: return "viewModel";
        case rive::DataType::list: return "list";
        default: return "other";
    }
}

// Replays one recorded frame on the shared context: script canvases first (each in its own frame), Ore (script GPU)
// passes, then the screen frame, left open for the caller to flush into the layer's texture.
class Sink : public rive::cmd::DeferredFrameSink {
public:
    Sink(rive::gpu::RenderTarget* target, int w, int h, uint32_t clear) : target_(target), w_(w), h_(h), clear_(clear) {}
    rive::Factory* factory() override { return gpu::context(); }
    rive::gpu::RenderContext* renderContext() override { return gpu::context(); }
    rive::Renderer* beginScreenFrame(uint64_t) override {
        rive::gpu::RenderContext::FrameDescriptor fd;
        fd.renderTargetWidth = (uint32_t)w_;
        fd.renderTargetHeight = (uint32_t)h_;
        fd.loadAction = preserved_ ? rive::gpu::LoadAction::preserveRenderTarget : rive::gpu::LoadAction::clear;
        fd.clearColor = clear_;
        gpu::context()->beginFrame(fd);
        screen_ = std::make_unique<rive::RiveRenderer>(gpu::context());
        open_ = true;
        return screen_.get();
    }
    void beginOreFrame() override {
        if (auto* ore = gpu::context()->getOreContext()) {
            rive::ore::Context::FrameDescriptor fd{};
            fd.currentFrameNumber = g_frameNumber + 1;
            fd.safeFrameNumber = g_frameNumber > 2 ? g_frameNumber - 2 : 0;
            ore->beginFrame(fd);
        }
    }
    void endOreFrame() override {
        if (auto* ore = gpu::context()->getOreContext()) { ore->finishOpenPassesFrom(0); ore->endFrame(); }
    }
    void afterOreFrame() override { gpu::context()->impl()->scrubStateAfterOre(); }
    rive::gpu::RenderTarget* targetRenderTarget() override { return target_; }
    void setTargetPreserved(bool p) override { preserved_ = p; }
    rive::Renderer* beginCanvasContent(rive::gpu::RenderCanvas* canvas, uint32_t clearColor) override {
        canvas_ = canvas;
        rive::gpu::RenderContext::FrameDescriptor fd;
        fd.renderTargetWidth = canvas->width();
        fd.renderTargetHeight = canvas->height();
        fd.loadAction = rive::gpu::LoadAction::clear;
        fd.clearColor = clearColor;
        gpu::context()->beginFrame(fd);
        canvasRenderer_ = std::make_unique<rive::RiveRenderer>(gpu::context());
        return canvasRenderer_.get();
    }
    void endCanvasContent() override {
        if (!canvas_) return;
        gpu::flush(canvas_->renderTarget(), ++g_frameNumber);
        canvasRenderer_.reset();
        canvas_ = nullptr;
    }
    bool screenOpen() const { return open_; }

private:
    rive::gpu::RenderTarget* target_;
    int w_, h_;
    uint32_t clear_;
    bool preserved_ = false, open_ = false;
    std::unique_ptr<rive::RiveRenderer> screen_, canvasRenderer_;
    rive::gpu::RenderCanvas* canvas_ = nullptr;
};

const double kStep = 1.0 / 60.0;   // the viewer's step: scripts and state machines see the same advances

// One playing instance of the file. A file keeps a few of them: two layers reading the same .riv at different times
// (or with different values) each keep their own, so neither is replayed from 0 at every frame.
struct Player {
    // Only for an instance prepared in the background (see RivSource::worker): its own import of the file, with its
    // own recording session and replayer, so preparing it shares nothing with the instances being played. Declared
    // first: destroyed last.
    std::unique_ptr<rive::cmd::DeferredSession> session;
    std::unique_ptr<rive::cmd::DeferredReplayer> replayer;
    rive::rcp<rive::File> file;
    std::unique_ptr<rive::ArtboardInstance> artboard;
    std::unique_ptr<rive::Scene> scene;
    rive::rcp<rive::ViewModelInstance> vmi;
    rive::rcp<rive::ViewModelInstanceRuntime> vm;
    std::map<std::string, std::string> sent;
    double time = 0;
    bool advancedOnce = false;
    uint64_t lastUse = 0;
    int index = 0;      // which artboard: 0 = the file's default, n = the n-th
    std::string key;    // prepared instances only: the values it was advanced with (valuesKey)
};
const size_t kMaxPlayers = 6;
const size_t kMaxPrepared = 40;     // instances kept ready in the background: the one at 0, checkpoints, and those of the previous values until replaced
const int kMaxCheckpoints = 12;
#ifndef WORKERS
#define WORKERS 5
#endif

std::string valuesKey(const std::vector<Value>& values) {
    std::string k;
    for (const auto& v : values) k += v.path + "=" + v.text + "|";
    return k;
}
bool applyValuesTo(Player& pl, const std::vector<Value>& values) {
    if (!pl.vm) return false;
    bool changed = false;
    for (const auto& v : values) {
        auto it = pl.sent.find(v.path);
        if (it != pl.sent.end() && it->second == v.text) continue;
        pl.sent[v.path] = v.text;
        changed = true;
        if (v.text == "true" || v.text == "false") { if (auto* p = pl.vm->propertyBoolean(v.path)) { p->value(v.text == "true"); continue; } }
        if (v.text.size() == 8) { if (auto* p = pl.vm->propertyColor(v.path)) { p->value((int)strtoul(v.text.c_str(), nullptr, 16)); continue; } }
        if (auto* p = pl.vm->propertyNumber(v.path)) { p->value((float)atof(v.text.c_str())); continue; }
        if (auto* p = pl.vm->propertyString(v.path)) p->value(v.text);
    }
    return changed;
}

class RivSource : public Source {
public:
    explicit RivSource(std::string path) : path_(std::move(path)) {}
    ~RivSource() override {
        stopWorker();
        std::lock_guard<std::mutex> lk(g_gpuMutex);
        pool_.clear();
        retired_.clear();
        players_.clear();
        file_ = nullptr;
        replayer_.reset();
        session_.reset();
        gpu::freeSurface(surface_);
        surface_ = nullptr;
    }
    std::vector<std::string> artboards() override {
        std::lock_guard<std::mutex> lk(g_gpuMutex);
        std::string err;
        ensureFile(err);
        return artboards_;
    }
    const std::vector<Prop>& props(int artboard) override {
        std::lock_guard<std::mutex> lk(g_gpuMutex);
        std::string err;
        if (!ensureFile(err)) return none_;
        return propsOf(artboard);
    }
    std::string describe() override { return path_ + " (rive-runtime, " + gpu::backendName() + ")"; }

    bool frame(double t, const std::vector<Value>& values, int w, int h, bool alpha, Frame& out, std::string& err, int artboard, bool live,
               FrameHints* hints) override {
        std::lock_guard<std::mutex> lk(g_gpuMutex);
        gpu::Scope scope;
        if (w <= 0 || h <= 0) { err = "empty size"; return false; }
        if (t < 0) t = 0;
        if (!ensureFile(err)) return false;
        // frames rendered ahead by an earlier replay (see below)
        std::string key = std::to_string(artboard) + "|" + std::to_string(w) + "x" + std::to_string(h) + (alpha ? "|a" : "|o");
        for (const auto& v : values) key += "|" + v.path + "=" + v.text;
        const long long tick = std::llround(t * 100000.0);
        for (auto& c : kept_) {
            if (c.tick != tick || c.key != key) continue;
            c.use = ++useClock_;
            out = c.frame;
            return true;
        }
        // state machines and scripts only run forward: going back = a fresh instance replayed from 0
        Player* pl = pick(artboard, t, values, err, live);
        if (!pl) return false;
        const bool fresh = !pl->advancedOnce || !pl->key.empty();
        pl->key.clear();   // adopted: a playing instance from now on
        const bool changed = applyValues(*pl, values);
        // A replay from 0 is the expensive case, and a host that walks back in time (After Effects caching the frames
        // before the playhead, a scrub to the left) asks for it at every frame. So the replay also keeps the frames
        // just before `t`: the next steps back are then served from memory.
        std::vector<double> stops;
        if (fresh && hints && hints->frameStep > 1e-4 && t - pl->time > 4 * hints->frameStep) {
            const size_t bytes = (size_t)w * h * 4;
            int n = (int)std::min<size_t>(48, kKeepBytes / std::max<size_t>(1, bytes));
            for (int k = n; k >= 1; --k) { const double s = t - k * hints->frameStep; if (s > pl->time + 1e-6) stops.push_back(s); }
        }
        stops.push_back(t);
        const double simFrom = pl->time;
        const auto wall0 = std::chrono::steady_clock::now();
        bool measured = false;
        for (double stop : stops) {
            double left = stop - pl->time;
            int steps = 0;
            while (left > 1e-9) {
                const double dt = left > kStep ? kStep : left;
                pl->scene->advanceAndApply((float)dt);
                pl->time += dt;
                left -= dt;
                if (++steps % 8 == 0 && hints && hints->cancel && hints->cancel()) {
                    // the instance stays where it got to: the next call goes on from there
                    pl->advancedOnce = true;
                    pl->lastUse = ++useClock_;
                    hints->cancelled = true;
                    err = "cancelled";
                    return false;
                }
            }
            if (!measured) {
                // Catching up is slow for this file (a second of wall time or so): keep checkpoints along the
                // timeline, spaced so that a jump costs about 0.4 s of it.
                measured = true;
                const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
                const double sim = pl->time - simFrom;
                if (plain_ && wall > 0.25 && sim > 0.5) {
                    const double step = std::max(1.0, std::min(10.0, std::round(sim / wall * 0.4 / kStep) * kStep));
                    if (ckptStepSeen_ <= 0) {
                        char b[200];
                        snprintf(b, sizeof b, "%s: %.1f s of simulation per second, checkpoints every %.2f s are prepared in the background", path_.c_str(), sim / wall, step);
                        logLine(b);
                    }
                    if (ckptStepSeen_ <= 0) {   // set once: another spacing would throw away the ones already made
                        ckptStepSeen_ = step;
                        std::lock_guard<std::mutex> lk2(wm_);
                        ckptStep_ = step;
                        horizon_ = std::max(horizon_, t + step);
                    }
                    wcv_.notify_all();
                }
            }
            if (!pl->advancedOnce || changed) pl->scene->advanceAndApply(0);   // settle bindings before the draw
            pl->advancedOnce = true;
            pl->time = stop;
            if (stop == t) break;
            Kept c;
            c.key = key;
            c.tick = std::llround(stop * 100000.0);
            c.use = ++useClock_;
            if (!draw(*pl, w, h, alpha, c.frame, err)) return false;
            keep(std::move(c));
            if (hints && hints->cancel && hints->cancel()) {
                pl->lastUse = ++useClock_;
                hints->cancelled = true;
                err = "cancelled";
                return false;
            }
        }
        pl->lastUse = ++useClock_;
        return draw(*pl, w, h, alpha, out, err);
    }

private:
    struct Kept { std::string key; long long tick = 0; Frame frame; uint64_t use = 0; };
    static constexpr size_t kKeepBytes = 256u * 1024 * 1024;   // frames kept ahead of a walk back in time
    void keep(Kept c) {
        size_t total = c.frame.rgba.size();
        for (auto& k : kept_) total += k.frame.rgba.size();
        while (total > kKeepBytes && !kept_.empty()) {
            size_t lru = 0;
            for (size_t i = 1; i < kept_.size(); ++i) if (kept_[i].use < kept_[lru].use) lru = i;
            total -= kept_[lru].frame.rgba.size();
            kept_.erase(kept_.begin() + (long)lru);
        }
        kept_.push_back(std::move(c));
    }
    bool draw(Player& pl, int w, int h, bool alpha, Frame& out, std::string& err) {
        if (!surface_ || w != w_ || h != h_) {
            gpu::freeSurface(surface_);
            surface_ = gpu::makeSurface(w, h, err);
            if (!surface_) return false;
            w_ = w; h_ = h;
        }
        // The frame is recorded (2D + script canvases + script GPU passes), then replayed on the real context.
        rive::cmd::DeferredSession& session = pl.session ? *pl.session : *session_;
        rive::cmd::DeferredReplayer& replayer = pl.replayer ? *pl.replayer : *replayer_;
        Sink sink(gpu::target(surface_), w, h, alpha ? 0x00000000 : 0xFF1D1D1D);
        session.oreContext().setTarget(rive::ore::Context::TargetDesc::color8((uint32_t)w, (uint32_t)h, false));
        session.recordOreReplayMarker();
        {
            auto renderer = session.makeScreenRenderer();
            renderer->save();
            renderer->align(rive::Fit::contain, rive::Alignment::center, rive::AABB(0, 0, (float)w, (float)h), pl.artboard->bounds());
            pl.artboard->drawInternal(renderer.get());
            renderer->restore();
        }
        // a script that draws through a canvas or a GPU pass: no instance prepared in the background for this file
        if (session.replaysOre() || !session.canvases().images().empty()) {
            if (plain_) logLine(path_ + ": script canvas or GPU pass, instances are not prepared in the background");
            plain_ = false;
            std::lock_guard<std::mutex> lk(wm_);
            wantPrepared_ = false;
            for (auto& q : pool_) retired_.push_back(std::move(q));
            pool_.clear();
        }
        replayer.replayFrame(session, sink);
        session.resetFrame();
        if (!sink.screenOpen()) sink.beginScreenFrame(0);   // nothing drawn: still clear the target
        out.width = w;
        out.height = h;
        out.rgba.resize((size_t)w * h * 4);
        // flushes the open frame into the layer's texture and reads it back: premultiplied RGBA8, top row first
        if (!gpu::flushAndRead(surface_, ++g_frameNumber, out.rgba.data())) { err = "the frame could not be read back from the GPU"; return false; }
        if (!drawnOnce_) { drawnOnce_ = true; setGoal(pl.index, nullptr, 0); }
        return true;
    }
    bool ensureFile(std::string& err) {
        if (!gpu::ensure(err)) return false;
        const std::filesystem::path fsPath = std::filesystem::u8path(path_);
        std::error_code ec;
        const long long size = (long long)std::filesystem::file_size(fsPath, ec);
        if (ec) { err = "cannot read " + path_; return false; }
        const long long mtime = (long long)std::filesystem::last_write_time(fsPath, ec).time_since_epoch().count();
        if (file_ && mtime == mtime_ && size == size_) return true;
        std::ifstream f(fsPath, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        players_.clear();
        kept_.clear();
        {
            std::lock_guard<std::mutex> lk(wm_);
            for (auto& q : pool_) retired_.push_back(std::move(q));
            pool_.clear();
            ++gen_;
            bytes_.reset();
            wantPrepared_ = false;
            ckptStep_ = 0; horizon_ = 0; lastT_ = 0; ckptBuilt_ = 0;
            building_.clear();
            goalKey_.clear(); goalValues_.clear();
        }
        ckptStepSeen_ = 0;
        plain_ = true;
        drawnOnce_ = false;
        file_ = nullptr;
        replayer_.reset();
        session_.reset();
        auto* ore = gpu::context()->getOreContext();
        if (!ore) { err = "the Rive renderer has no script GPU context"; return false; }
        // importing through the session makes the file's resources recordable (script canvases need it)
        const rive::ore::ReplayCaps caps = rive::ore::ReplayCaps::from(*ore);
        session_ = std::make_unique<rive::cmd::DeferredSession>(caps);
        session_->bindRenderContext(gpu::context());
        replayer_ = std::make_unique<rive::cmd::DeferredReplayer>();
        rive::ImportResult res = rive::ImportResult::success;
        auto loader = rive::make_rcp<rive::RelativeLocalAssetLoader>(path_);   // out-of-band assets next to the file
        file_ = rive::File::import(bytes, session_.get(), &res, loader);
        if (!file_) { err = "not a readable .riv (import result " + std::to_string((int)res) + "): " + path_; return false; }
        mtime_ = mtime;
        size_ = size;
        {
            std::lock_guard<std::mutex> lk(wm_);
            caps_ = caps;
            bytes_ = std::make_shared<const std::vector<uint8_t>>(bytes);
        }
        artboards_.clear();
        for (size_t i = 0; i < file_->artboardCount(); ++i) artboards_.push_back(file_->artboardNameAt(i));
        props_.clear();
        auto first = instantiate(0, err);
        if (!first) { file_ = nullptr; return false; }
        std::vector<Prop>& def = props_[0];
        if (first->vm) collectProps(first->vm.get(), "", 0, def);
        char b[256];
        snprintf(b, sizeof b, "%s: %zu artboards, default '%s' %gx%g, %zu view model properties", path_.c_str(), artboards_.size(),
                 first->artboard->name().c_str(), (double)first->artboard->width(), (double)first->artboard->height(), def.size());
        players_.push_back(std::move(first));
        logLine(b);
        return true;
    }
    // View model properties of one artboard, read once from a throwaway instance.
    const std::vector<Prop>& propsOf(int artboard) {
        auto it = props_.find(artboard);
        if (it != props_.end()) return it->second;
        std::vector<Prop>& v = props_[artboard];
        std::string err;
        auto p = instantiate(artboard, err);
        if (p && p->vm) collectProps(p->vm.get(), "", 0, v);
        return v;
    }
    void collectProps(rive::ViewModelInstanceRuntime* vm, const std::string& prefix, int depth, std::vector<Prop>& out) {
        for (const auto& pd : vm->properties()) {
            const std::string path = prefix + pd.name;
            Prop p;
            p.path = path;
            p.type = typeName(pd.type);
            char b[64];
            if (pd.type == rive::DataType::number) { if (auto* n = vm->propertyNumber(pd.name)) { snprintf(b, sizeof b, "%.6g", (double)n->value()); p.value = b; } }
            else if (pd.type == rive::DataType::boolean) { if (auto* n = vm->propertyBoolean(pd.name)) p.value = n->value() ? "true" : "false"; }
            else if (pd.type == rive::DataType::color) { if (auto* n = vm->propertyColor(pd.name)) { snprintf(b, sizeof b, "%08X", (unsigned)n->value()); p.value = b; } }
            else if (pd.type == rive::DataType::viewModel && depth < 3) {
                if (auto child = vm->propertyViewModel(pd.name)) collectProps(child.get(), path + "/", depth + 1, out);
                continue;
            }
            out.push_back(p);
        }
    }
    static std::unique_ptr<Player> instantiateFrom(rive::File* file, int artboard, const std::string& path, std::string& err,
                                                   std::unique_ptr<Player> p = nullptr) {
        if (!p) p = std::make_unique<Player>();
        p->index = artboard;
        if (artboard > (int)file->artboardCount()) {
            err = "artboard " + std::to_string(artboard) + ": the file has " + std::to_string(file->artboardCount());
            return nullptr;
        }
        p->artboard = artboard > 0 ? file->artboardAt((size_t)artboard - 1) : file->artboardDefault();
        if (!p->artboard) { err = "no artboard in " + path; return nullptr; }
        p->scene = p->artboard->defaultScene();
        if (!p->scene) { err = "nothing to play in " + path; return nullptr; }
        p->vmi = file->createDefaultViewModelInstance(p->artboard.get());
        if (p->vmi) {
            p->scene->bindViewModelInstance(p->vmi);
            p->vm = rive::make_rcp<rive::ViewModelInstanceRuntime>(p->vmi);
        }
        return p;
    }
    std::unique_ptr<Player> instantiate(int artboard, std::string& err) { return instantiateFrom(file_.get(), artboard, path_, err); }

    // ---- instances prepared ahead, off the render thread
    // Two costs of a scripted file cannot be interrupted or avoided on the render thread: the script's init (a
    // simulation warming up: seconds) and catching up in time (a script only runs forward, so reaching t from 0 costs
    // t seconds of simulation). Done there, both freeze the host at every jump in the timeline. So this thread keeps
    // instances ready: one at 0, and, once a file has shown that catching up is slow (ckptStep_), checkpoints along
    // the timeline, advanced with the current values. A render then starts from the nearest one.
    // Each prepared instance imports the file again through a session with no render context bound: nothing in it can
    // reach the GPU, so it runs beside the renders; the context is bound when a render adopts it (rive-runtime's late
    // binding). Only for files whose scripts use no canvas and no GPU pass (plain_): the others keep the synchronous
    // path.
    // The checkpoint times wanted now (wm_ held). Multiples of the step, at most kMaxCheckpoints up to the horizon.
    std::vector<double> targetsLocked() const {
        std::vector<double> t{0.0};
        if (ckptStep_ > 0 && horizon_ > 0) {
            double step = ckptStep_;
            while (horizon_ / step > kMaxCheckpoints) step *= 2;   // doubling keeps half of the ones already made
            for (int k = 1; k * step <= horizon_ + 1e-6 && k <= kMaxCheckpoints; ++k) t.push_back(k * step);
        }
        return t;
    }
    bool preparedAtLocked(double time) const {
        for (const auto& p : pool_) {
            if (p->index != goalArtboard_ || std::fabs(p->time - time) > 1e-6) continue;
            if (time < 1e-9 || p->key == goalKey_) return true;
        }
        return false;
    }
    int countAtLocked(double time) const {
        int n = 0;
        for (const auto& p : pool_)
            if (p->index == goalArtboard_ && std::fabs(p->time - time) < 1e-6 && (time < 1e-9 || p->key == goalKey_)) ++n;
        return n;
    }
    int buildingCountLocked(double time) const {
        int n = 0;
        for (double b : building_) if (std::fabs(b - time) < 1e-6) ++n;
        return n;
    }
    bool buildingLocked(double time) const {
        for (double b : building_) if (std::fabs(b - time) < 1e-6) return true;
        return false;
    }
    void doneBuildingLocked(double time) {
        for (size_t i = 0; i < building_.size(); ++i) if (std::fabs(building_[i] - time) < 1e-6) { building_.erase(building_.begin() + (long)i); return; }
    }
    // What to prepare next (wm_ held): the checkpoint just before the playhead first, then the one at 0, then the rest.
    bool nextTargetLocked(double& target) {
        if (!wantPrepared_ || !bytes_) return false;
        const std::vector<double> targets = targetsLocked();
        // drop what no longer serves: other artboard, other values, beyond the wanted times
        for (size_t i = 0; i < pool_.size();) {
            const auto& p = pool_[i];
            bool keep = p->index == goalArtboard_;
            if (keep) { keep = false; for (double t : targets) if (std::fabs(p->time - t) < 1e-6) keep = true; }
            // one made with the previous values still serves a live edit: it stays until its replacement is ready
            if (keep && p->time > 1e-9 && p->key != goalKey_) keep = !preparedAtLocked(p->time);
            if (keep) ++i; else { retired_.push_back(std::move(pool_[i])); pool_.erase(pool_.begin() + (long)i); }
        }
        if (pool_.size() + building_.size() >= kMaxPrepared) return false;
        bool found = false;
        double best = 0;
        // first one of each; then a second of each, since adopting one uses it up and walking back through the
        // timeline (the host caching behind the playhead) takes them faster than one can be remade
        for (int depth = 1; depth <= 2 && !found; ++depth) {
            for (double t : targets) {
                if (countAtLocked(t) + buildingCountLocked(t) >= depth) continue;
                if (!found) { best = t; found = true; }
                else if (t <= lastT_ + 1e-6 && (best > lastT_ + 1e-6 || t > best)) best = t;   // the latest one not past the playhead
                else if (best > lastT_ + 1e-6 && t < best) best = t;
            }
        }
        // the instance at 0 serves every value set and every replay: never let it wait behind the checkpoints
        if (found && !preparedAtLocked(0.0) && !buildingLocked(0.0) && best > 0 && ckptBuilt_ > 0) best = 0;
        target = best;
        return found;
    }
    void worker() {
        // below the renders: prepared instances must never slow the frame being asked for
#ifdef __APPLE__
        pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        for (;;) {
            std::shared_ptr<const std::vector<uint8_t>> bytes;
            std::vector<Value> values;
            std::string key;
            std::vector<std::unique_ptr<Player>> retired;
            int artboard = 0;
            uint64_t gen = 0;
            double target = 0;
            rive::ore::ReplayCaps caps;
            {
                std::unique_lock<std::mutex> lk(wm_);
                wcv_.wait(lk, [&] { return stop_ || nextTargetLocked(target) || !retired_.empty(); });
                if (stop_) return;
                retired = std::move(retired_);
                retired_.clear();
                if (!nextTargetLocked(target)) { lk.unlock(); retired.clear(); continue; }
                if (target > 1e-9) {
                    // values still moving (a slider being dragged): wait until they rest, a checkpoint made now would be thrown away
                    const double rest = std::chrono::duration<double>(std::chrono::steady_clock::now() - goalSince_).count();
                    if (rest < 0.4) {
                        wcv_.wait_for(lk, std::chrono::milliseconds(120));
                        lk.unlock(); retired.clear(); continue;
                    }
                }
                bytes = bytes_; artboard = goalArtboard_; gen = gen_; caps = caps_; values = goalValues_; key = goalKey_;
                building_.push_back(target);
            }
            retired.clear();   // never bound to the context: no GPU object, freed here
            gpu::Scope scope;
            auto p = std::make_unique<Player>();
            std::string err;
            p->session = std::make_unique<rive::cmd::DeferredSession>(caps);
            p->replayer = std::make_unique<rive::cmd::DeferredReplayer>();
            rive::ImportResult res = rive::ImportResult::success;
            auto loader = rive::make_rcp<rive::RelativeLocalAssetLoader>(path_);
            p->file = rive::File::import(*bytes, p->session.get(), &res, loader);
            if (p->file) p = instantiateFrom(p->file.get(), artboard, path_, err, std::move(p));
            bool ok = p && p->file;
            if (ok && target > 1e-9) {
                // a checkpoint: the same advances as a render replaying from 0 with these values
                applyValuesTo(*p, values);
                double left = target;
                int steps = 0;
                while (left > 1e-9 && ok) {
                    const double dt = left > kStep ? kStep : left;
                    p->scene->advanceAndApply((float)dt);
                    left -= dt;
                    if (++steps % 16 == 0) {
                        std::lock_guard<std::mutex> lk(wm_);
                        if (stop_ || gen != gen_ || key != goalKey_ || artboard != goalArtboard_ || !wantPrepared_) ok = false;   // no longer wanted
                    }
                }
                if (ok) { p->advancedOnce = true; p->time = target; p->key = key; }
            }
            std::unique_lock<std::mutex> lk(wm_);
            if (gen == gen_) doneBuildingLocked(target);
            if (stop_) return;
            if (ok && gen == gen_ && (target < 1e-9 || (key == goalKey_ && artboard == goalArtboard_))) {
                pool_.push_back(std::move(p));
                if (target > 1e-9) ++ckptBuilt_;
            } else if (!p || !p->file) {
                wantPrepared_ = false;   // an import that fails is not retried in a loop
            }
            lk.unlock();
            p.reset();
            wcv_.notify_all();
        }
    }
    // Tells the background thread what the renders are doing now.
    void setGoal(int artboard, const std::vector<Value>* values, double t) {
        if (!plain_) return;
        {
            std::lock_guard<std::mutex> lk(wm_);
            goalArtboard_ = artboard;
            if (values) {
                std::string k = valuesKey(*values);
                if (k != goalKey_) { goalKey_ = std::move(k); goalValues_ = *values; goalSince_ = std::chrono::steady_clock::now(); }
                lastT_ = t;
                if (ckptStep_ > 0) horizon_ = std::max(horizon_, t + ckptStep_);
            }
            wantPrepared_ = true;
            if (workers_.empty()) {
                // several at once: each checkpoint is its own instance replayed from 0, they do not depend on each other
                unsigned n = std::thread::hardware_concurrency() / 2;
                n = n < 1 ? 1 : (n > WORKERS ? WORKERS : n);
                for (unsigned i = 0; i < n; ++i) workers_.emplace_back([this] { worker(); });
            }
        }
        wcv_.notify_all();
    }
    // The prepared instance that reaches t with the least work: with these values (or untouched), or, for a live
    // edit, with any values. Removed from the pool and bound to the context.
    std::unique_ptr<Player> takePrepared(int artboard, double t, const std::string& key, bool anyValues, double after) {
        std::unique_ptr<Player> p;
        {
            std::lock_guard<std::mutex> lk(wm_);
            long best = -1;
            for (size_t i = 0; i < pool_.size(); ++i) {
                const auto& c = pool_[i];
                if (c->index != artboard || c->time > t + 1e-6 || c->time <= after) continue;
                if (!(c->time < 1e-9 || anyValues || c->key == key)) continue;
                if (best < 0 || c->time > pool_[(size_t)best]->time + 1e-6 ||
                    (std::fabs(c->time - pool_[(size_t)best]->time) < 1e-6 && c->key == key)) best = (long)i;
            }
            if (best >= 0) { p = std::move(pool_[(size_t)best]); pool_.erase(pool_.begin() + best); }
        }
        if (p) p->session->bindRenderContext(gpu::context());
        return p;
    }
    void stopWorker() {
        { std::lock_guard<std::mutex> lk(wm_); stop_ = true; }
        wcv_.notify_all();
        for (auto& w : workers_) if (w.joinable()) w.join();
        workers_.clear();
    }
    Player* adopt(std::unique_ptr<Player> fresh) {
        if (players_.size() >= kMaxPlayers) {
            size_t lru = 0;
            for (size_t i = 1; i < players_.size(); ++i) if (players_[i]->lastUse < players_[lru]->lastUse) lru = i;
            players_[lru] = std::move(fresh);
            return players_[lru].get();
        }
        players_.push_back(std::move(fresh));
        return players_.back().get();
    }
    static bool sameValues(const Player& p, const std::vector<Value>& values) {
        if (!p.advancedOnce) return true;   // untouched: anyone's
        if (p.sent.size() != values.size()) return false;
        for (const auto& v : values) { auto it = p.sent.find(v.path); if (it == p.sent.end() || it->second != v.text) return false; }
        return true;
    }
    // The instance that reaches `t` with the least work. State machines and scripts only run forward, so going back
    // means a fresh instance replayed from 0.
    Player* pick(int artboard, double t, const std::vector<Value>& values, std::string& err, bool live) {
        // the latest not past t: with these values / with other values / never played yet
        Player *same = nullptr, *other = nullptr, *untouched = nullptr;
        for (auto& p : players_) {
            if (p->index != artboard || p->time > t + 1e-6) continue;
            if (!p->advancedOnce) { untouched = p.get(); continue; }
            Player*& slot = sameValues(*p, values) ? same : other;
            if (!slot || p->time > slot->time) slot = p.get();
        }
        setGoal(artboard, &values, t);
        const std::string key = valuesKey(values);
        // live edit: the values changed, not the time: keep going from the state already reached
        Player* have = same ? same : (live ? other : nullptr);
        // a prepared instance nearer to t than what is playing saves the catch-up (worth it past one second of it)
        const double worth = ckptStepSeen_ > 0 ? std::min(1.0, ckptStepSeen_ * 0.5) : 1.0;
        if (auto ready = takePrepared(artboard, t, key, live, have ? have->time + worth : (untouched ? 1e-9 : -1.0))) {
            char b[200];
            snprintf(b, sizeof b, "instance prepared at %.3f s adopted for %.3f s (%s)", ready->time, t, live ? "live edit on" : "live edit off");
            logLine(b);
            Player* pl = adopt(std::move(ready));
            setGoal(artboard, nullptr, t);   // its place gets refilled
            return pl;
        }
        if (have) return have;
        if (untouched) {
            char b[160];
            snprintf(b, sizeof b, "instance replayed from 0 to %.3f s (%s, the one made when the file opened)", t, live ? "live edit on" : "live edit off");
            logLine(b);
            return untouched;
        }
        // an instance with other values is another layer's: leave it alone while there is room for a new one
        if (other && players_.size() >= kMaxPlayers) return other;
        auto fresh = instantiate(artboard, err);
        if (!fresh) return nullptr;
        {
            char b[200];
            snprintf(b, sizeof b, "new instance replayed from 0 to %.3f s (%s, created now, %zu kept)", t, live ? "live edit on" : "live edit off", players_.size());
            logLine(b);
        }
        return adopt(std::move(fresh));
    }
    bool applyValues(Player& pl, const std::vector<Value>& values) { return applyValuesTo(pl, values); }

    std::string path_;
    long long mtime_ = 0, size_ = 0;
    std::unique_ptr<rive::cmd::DeferredSession> session_;   // declared before the file: destroyed after it
    std::unique_ptr<rive::cmd::DeferredReplayer> replayer_;
    rive::rcp<rive::File> file_;
    std::vector<std::unique_ptr<Player>> players_;
    std::vector<Kept> kept_;
    uint64_t useClock_ = 0;
    std::map<int, std::vector<Prop>> props_;   // by artboard (0 = default)
    std::vector<Prop> none_;
    std::vector<std::string> artboards_;
    int w_ = 0, h_ = 0;
    gpu::Surface* surface_ = nullptr;
    // the instance prepared ahead (see worker); wm_ guards everything below
    std::mutex wm_;
    std::condition_variable wcv_;
    std::vector<std::thread> workers_;
    std::vector<std::unique_ptr<Player>> pool_, retired_;
    std::vector<double> building_;            // checkpoint times being prepared now
    std::shared_ptr<const std::vector<uint8_t>> bytes_;
    rive::ore::ReplayCaps caps_;
    uint64_t gen_ = 0;
    int goalArtboard_ = 0;
    std::vector<Value> goalValues_;
    std::string goalKey_;
    double lastT_ = 0, horizon_ = 0, ckptStep_ = 0;   // playhead, how far checkpoints go, their spacing (0 = none)
    int ckptBuilt_ = 0;
    std::chrono::steady_clock::time_point goalSince_{};
    bool wantPrepared_ = false, stop_ = false;
    bool plain_ = true, drawnOnce_ = false;   // render thread only
    double ckptStepSeen_ = 0;                 // render thread only: ckptStep_ as last set
};

}  // namespace

std::shared_ptr<Source> openRivFile(const std::string& path) { return std::make_shared<RivSource>(path); }

}  // namespace rv
