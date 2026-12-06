// Metal backend of the .riv reader (the reader itself is RvRiveSource.inl): one Metal device, command queue and
// RenderContext for the process; each reader draws into a private RGBA8 texture read back by a blit.
#import <Metal/Metal.h>

#include "RvRiveSource.inl"

extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);

#include "rive/renderer/metal/render_context_metal_impl.h"

namespace rv {
namespace gpu {
namespace {
id<MTLDevice> g_device = nil;
id<MTLCommandQueue> g_queue = nil;
std::unique_ptr<rive::gpu::RenderContext> g_ctx;
}  // namespace

struct Surface {
    id<MTLTexture> texture = nil;
    id<MTLBuffer> readback = nil;
    rive::rcp<rive::gpu::RenderTargetMetal> target;
    int w = 0, h = 0;
};

bool ensure(std::string& err) {
    if (g_ctx) return true;
    g_device = MTLCreateSystemDefaultDevice();
    if (!g_device) { err = "no Metal device"; return false; }
    g_queue = [g_device newCommandQueue];
    rive::gpu::RenderContextMetalImpl::ContextOptions opts;
    // a render must never show a half-compiled frame: shaders compile before the draw that needs them
    opts.shaderCompilationMode = rive::gpu::ShaderCompilationMode::alwaysSynchronous;
    g_ctx = rive::gpu::RenderContextMetalImpl::MakeContext(g_device, opts);
    if (!g_ctx) { err = "the Rive renderer could not start on Metal"; return false; }
    g_ctx->static_impl_cast<rive::gpu::RenderContextMetalImpl>()->setCommandQueue(g_queue);
    logLine(std::string("Rive renderer ready on ") + g_device.name.UTF8String);
    return true;
}
rive::gpu::RenderContext* context() { return g_ctx.get(); }
const char* backendName() { return "Metal"; }

Surface* makeSurface(int w, int h, std::string& err) {
    auto* s = new Surface();
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    s->texture = [g_device newTextureWithDescriptor:d];
    s->readback = [g_device newBufferWithLength:(NSUInteger)w * h * 4 options:MTLResourceStorageModeShared];
    if (!s->texture || !s->readback) { delete s; err = "no GPU memory for a " + std::to_string(w) + "x" + std::to_string(h) + " frame"; return nullptr; }
    s->target = g_ctx->static_impl_cast<rive::gpu::RenderContextMetalImpl>()->makeRenderTarget(MTLPixelFormatRGBA8Unorm, w, h);
    s->target->setTargetTexture(s->texture);
    s->w = w;
    s->h = h;
    return s;
}
void freeSurface(Surface* s) { delete s; }
rive::gpu::RenderTarget* target(Surface* s) { return s->target.get(); }

static void submit(rive::gpu::RenderTarget* rt, uint64_t frameNumber, id<MTLCommandBuffer> cb) {
    rive::gpu::RenderContext::FlushResources fr;
    fr.renderTarget = rt;
    fr.externalCommandBuffer = (__bridge void*)cb;
    fr.currentFrameNumber = frameNumber;
    fr.safeFrameNumber = frameNumber > 2 ? frameNumber - 2 : 0;
    g_ctx->flush(fr);
}
void flush(rive::gpu::RenderTarget* rt, uint64_t frameNumber) {
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [g_queue commandBuffer];
        submit(rt, frameNumber, cb);
        [cb commit];
    }
}
bool flushAndRead(Surface* s, uint64_t frameNumber, uint8_t* rgba) {
    id<MTLCommandBuffer> cb = [g_queue commandBuffer];
    submit(s->target.get(), frameNumber, cb);
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:s->texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(s->w, s->h, 1)
                 toBuffer:s->readback destinationOffset:0 destinationBytesPerRow:(NSUInteger)s->w * 4 destinationBytesPerImage:(NSUInteger)s->w * s->h * 4];
    [blit endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) return false;
    memcpy(rgba, s->readback.contents, (size_t)s->w * s->h * 4);
    return true;
}

// Scope: one autorelease pool per call from the host (render threads have none of their own)
Scope::Scope() : pool(objc_autoreleasePoolPush()) {}
Scope::~Scope() { objc_autoreleasePoolPop(pool); }
}  // namespace gpu
}  // namespace rv
