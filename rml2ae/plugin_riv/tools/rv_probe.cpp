// rv_probe — does the public rive-runtime (built --with_rive_scripting) run the scripts of a .riv?
// Loads the file with a no-op factory, advances the default state machine, and counts what the artboard draws.
//   rv_probe file.riv [seconds=1] [signed]      (signed: refuse unsigned scripts, as a shipping runtime does)
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_runtime.hpp"
#include "utils/no_op_factory.hpp"
#include "utils/no_op_renderer.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

struct Counter : rive::NoOpRenderer {
    int paths = 0, images = 0, clips = 0;
    void drawPath(rive::RenderPath*, rive::RenderPaint*) override { ++paths; }
    void clipPath(rive::RenderPath*) override { ++clips; }
    void drawImage(const rive::RenderImage*, rive::ImageSampler, rive::BlendMode, float) override { ++images; }
};

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: rv_probe file.riv [seconds] [signed]\n"); return 2; }
    const double seconds = argc > 2 ? std::atof(argv[2]) : 1.0;
    const bool requireSigned = argc > 3;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    rive::NoOpFactory factory;
    rive::ImportResult res;
    auto file = rive::File::import(bytes, &factory, &res, (rive::FileAssetLoader*)nullptr, nullptr, requireSigned);
    if (!file) { std::printf("import failed (%d)\n", (int)res); return 1; }
    auto ab = file->artboardDefault();
    if (!ab) { std::printf("no artboard\n"); return 1; }
    std::printf("artboard '%s' %gx%g, %zu state machines, %zu animations\n", ab->name().c_str(), ab->width(), ab->height(),
                ab->stateMachineCount(), ab->animationCount());
    auto sm = ab->defaultStateMachine();
    if (!sm && ab->stateMachineCount()) sm = ab->stateMachineAt(0);
    auto vmi = file->createDefaultViewModelInstance(ab.get());
    if (vmi) {
        if (sm) sm->bindViewModelInstance(vmi); else ab->bindViewModelInstance(vmi);
        std::printf("view model instance bound\n");
    }
    Counter c0;
    if (sm) sm->advanceAndApply(0); else ab->advance(0);
    ab->draw(&c0);
    const int steps = (int)(seconds * 60 + 0.5);
    for (int i = 0; i < steps; ++i) { if (sm) sm->advanceAndApply(1.0f / 60); else ab->advance(1.0f / 60); }
    Counter c1;
    ab->draw(&c1);
    std::printf("draw at 0 s: %d paths, %d clips, %d images | at %g s: %d paths, %d clips, %d images\n", c0.paths, c0.clips, c0.images,
                seconds, c1.paths, c1.clips, c1.images);
    return 0;
}

// The 2D script canvas lives with the GPU renderer, which this probe does not link.
struct lua_State;
namespace rive { class ScriptedCanvas; void canvas_satisfyPending(lua_State*, ScriptedCanvas*) {} }
