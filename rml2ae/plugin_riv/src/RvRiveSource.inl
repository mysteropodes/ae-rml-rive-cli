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

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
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
};
const size_t kMaxPlayers = 4;

class RivSource : public Source {
public:
    explicit RivSource(std::string path) : path_(std::move(path)) {}
    ~RivSource() override {
        stopWorker();
        std::lock_guard<std::mutex> lk(g_gpuMutex);
        spare_.reset();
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
        const bool fresh = !pl->advancedOnce;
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
            wantSpare_ = false;
        }
        replayer.replayFrame(session, sink);
        session.resetFrame();
        if (!sink.screenOpen()) sink.beginScreenFrame(0);   // nothing drawn: still clear the target
        out.width = w;
        out.height = h;
        out.rgba.resize((size_t)w * h * 4);
        // flushes the open frame into the layer's texture and reads it back: premultiplied RGBA8, top row first
        if (!gpu::flushAndRead(surface_, ++g_frameNumber, out.rgba.data())) { err = "the frame could not be read back from the GPU"; return false; }
        if (!drawnOnce_) { drawnOnce_ = true; askSpare(pl.index); }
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
        std::unique_ptr<Player> stale;
        {
            std::lock_guard<std::mutex> lk(wm_);
            stale = std::move(spare_);
            ++gen_;
            bytes_.reset();
            wantSpare_ = false;
        }
        stale.reset();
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
    // A script can spend seconds in its init (a simulation warming up), and that cannot be interrupted: done on the
    // render thread it freezes the host each time a replay from 0 is needed. So one fresh instance is kept ready by
    // this thread. It imports the file again through a session with no render context bound: nothing in it can reach
    // the GPU, so it runs beside the renders; the context is bound when a render adopts the instance (rive-runtime's
    // late binding). Only for files whose scripts use no canvas and no GPU pass (plain_): the others keep the
    // synchronous path.
    void worker() {
        for (;;) {
            std::shared_ptr<const std::vector<uint8_t>> bytes;
            int artboard = 0;
            uint64_t gen = 0;
            rive::ore::ReplayCaps caps;
            {
                std::unique_lock<std::mutex> lk(wm_);
                wcv_.wait(lk, [&] { return stop_ || (wantSpare_ && !spare_ && bytes_); });
                if (stop_) return;
                bytes = bytes_; artboard = spareArtboard_; gen = gen_; caps = caps_;
            }
            gpu::Scope scope;
            auto p = std::make_unique<Player>();
            std::string err;
            p->session = std::make_unique<rive::cmd::DeferredSession>(caps);
            p->replayer = std::make_unique<rive::cmd::DeferredReplayer>();
            rive::ImportResult res = rive::ImportResult::success;
            auto loader = rive::make_rcp<rive::RelativeLocalAssetLoader>(path_);
            p->file = rive::File::import(*bytes, p->session.get(), &res, loader);
            if (p->file) p = instantiateFrom(p->file.get(), artboard, path_, err, std::move(p));
            const bool ok = p && p->file;
            std::unique_lock<std::mutex> lk(wm_);
            if (ok && gen == gen_ && !stop_) spare_ = std::move(p);
            else { wantSpare_ = false; lk.unlock(); p.reset(); }   // a failure is not retried in a loop; never bound: no GPU object to free
        }
    }
    void askSpare(int artboard) {
        if (!plain_) return;
        {
            std::lock_guard<std::mutex> lk(wm_);
            if (spare_ && spare_->index != artboard) return;   // one at a time: the one in stock goes first
            spareArtboard_ = artboard;
            wantSpare_ = true;
            if (!worker_.joinable()) worker_ = std::thread([this] { worker(); });
        }
        wcv_.notify_all();
    }
    std::unique_ptr<Player> takeSpare(int artboard) {
        std::unique_ptr<Player> p;
        {
            std::lock_guard<std::mutex> lk(wm_);
            if (spare_ && spare_->index == artboard) p = std::move(spare_);
        }
        if (p) p->session->bindRenderContext(gpu::context());
        return p;
    }
    void stopWorker() {
        { std::lock_guard<std::mutex> lk(wm_); stop_ = true; }
        wcv_.notify_all();
        if (worker_.joinable()) worker_.join();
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
        if (same) return same;
        // live edit: the values changed, not the time: keep going from the state already reached
        if (live && other) return other;
        if (untouched) {
            char b[160];
            snprintf(b, sizeof b, "instance replayed from 0 to %.3f s (%s, the one made when the file opened)", t, live ? "live edit on" : "live edit off");
            logLine(b);
            askSpare(artboard);
            return untouched;
        }
        // an instance with other values is another layer's: leave it alone while there is room for a new one
        if (other && players_.size() >= kMaxPlayers) return other;
        auto fresh = takeSpare(artboard);
        const bool ahead = fresh != nullptr;
        if (!fresh) fresh = instantiate(artboard, err);
        if (!fresh) return nullptr;
        askSpare(artboard);   // the next one gets ready while this one plays
        {
            char b[200];
            snprintf(b, sizeof b, "new instance replayed from 0 to %.3f s (%s, %s, %zu kept)", t, live ? "live edit on" : "live edit off",
                     ahead ? "prepared ahead" : "created now", players_.size());
            logLine(b);
        }
        if (players_.size() >= kMaxPlayers) {
            size_t lru = 0;
            for (size_t i = 1; i < players_.size(); ++i) if (players_[i]->lastUse < players_[lru]->lastUse) lru = i;
            players_[lru] = std::move(fresh);
            return players_[lru].get();
        }
        players_.push_back(std::move(fresh));
        return players_.back().get();
    }
    bool applyValues(Player& pl, const std::vector<Value>& values) {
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
    std::thread worker_;
    std::unique_ptr<Player> spare_;
    std::shared_ptr<const std::vector<uint8_t>> bytes_;
    rive::ore::ReplayCaps caps_;
    uint64_t gen_ = 0;
    int spareArtboard_ = 0;
    bool wantSpare_ = false, stop_ = false;
    bool plain_ = true, drawnOnce_ = false;   // render thread only
};

}  // namespace

std::shared_ptr<Source> openRivFile(const std::string& path) { return std::make_shared<RivSource>(path); }

}  // namespace rv
