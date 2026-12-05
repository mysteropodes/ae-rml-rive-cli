// Direct3D 11 backend of the .riv reader (the reader itself is RvRiveSource.inl): one device and RenderContext for
// the process; each reader draws into an RGBA8 texture read back through a staging copy.
// RV_D3D_WARP=1 forces the software adapter (machines without a GPU, CI).
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include "RvRiveSource.inl"

#include "rive/renderer/d3d11/render_context_d3d_impl.hpp"

namespace rv {
namespace gpu {
namespace {
Microsoft::WRL::ComPtr<ID3D11Device> g_device;
Microsoft::WRL::ComPtr<ID3D11DeviceContext> g_d3d;
std::unique_ptr<rive::gpu::RenderContext> g_ctx;
std::string g_backend = "Direct3D 11";
}  // namespace

struct Surface {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture, readback;
    rive::rcp<rive::gpu::RenderTargetD3D> target;
    int w = 0, h = 0;
};

bool ensure(std::string& err) {
    if (g_ctx) return true;
    const char* forced = std::getenv("RV_D3D_WARP");
    const bool warpOnly = forced && *forced && *forced != '0';
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1};
    HRESULT hr = E_FAIL;
    bool warp = false;
    if (!warpOnly)
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, g_device.ReleaseAndGetAddressOf(), nullptr,
                               g_d3d.ReleaseAndGetAddressOf());
    if (FAILED(hr) || !g_device || !g_d3d) {
        warp = true;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1, D3D11_SDK_VERSION, g_device.ReleaseAndGetAddressOf(), nullptr,
                               g_d3d.ReleaseAndGetAddressOf());
    }
    if (FAILED(hr) || !g_device || !g_d3d) {
        char b[96];
        snprintf(b, sizeof b, "no Direct3D 11.1 device (0x%08lX)", (unsigned long)hr);
        err = b;
        return false;
    }
    rive::gpu::D3DContextOptions opts;
    // a render must never show a half-compiled frame: shaders compile before the draw that needs them
    opts.shaderCompilationMode = rive::gpu::ShaderCompilationMode::alwaysSynchronous;
    std::string adapterName = warp ? "the software adapter (WARP)" : "an unnamed adapter";
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(g_device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(adapter.GetAddressOf()))) {
        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            opts.isIntel = desc.VendorId == 0x163C || desc.VendorId == 0x8086 || desc.VendorId == 0x8087;
            char name[512];
            int n = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, (int)sizeof name, nullptr, nullptr);
            if (n > 1) adapterName = name;
        }
    }
    g_ctx = rive::gpu::RenderContextD3DImpl::MakeContext(g_device, g_d3d, opts);
    if (!g_ctx) { err = "the Rive renderer could not start on Direct3D 11"; g_d3d.Reset(); g_device.Reset(); return false; }
    logLine("Rive renderer ready on Direct3D 11, " + adapterName);
    return true;
}
rive::gpu::RenderContext* context() { return g_ctx.get(); }
const char* backendName() { return g_backend.c_str(); }

Surface* makeSurface(int w, int h, std::string& err) {
    auto* s = new Surface();
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT hr = g_device->CreateTexture2D(&d, nullptr, s->texture.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr)) {
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = g_device->CreateTexture2D(&d, nullptr, s->readback.ReleaseAndGetAddressOf());
    }
    if (FAILED(hr)) { delete s; err = "no GPU memory for a " + std::to_string(w) + "x" + std::to_string(h) + " frame"; return nullptr; }
    s->target = g_ctx->static_impl_cast<rive::gpu::RenderContextD3DImpl>()->makeRenderTarget((uint32_t)w, (uint32_t)h);
    s->target->setTargetTexture(s->texture);
    s->w = w;
    s->h = h;
    return s;
}
void freeSurface(Surface* s) { delete s; }
rive::gpu::RenderTarget* target(Surface* s) { return s->target.get(); }

void flush(rive::gpu::RenderTarget* rt, uint64_t frameNumber) {
    rive::gpu::RenderContext::FlushResources fr;
    fr.renderTarget = rt;
    fr.currentFrameNumber = frameNumber;
    fr.safeFrameNumber = frameNumber > 2 ? frameNumber - 2 : 0;
    g_ctx->flush(fr);
}
bool flushAndRead(Surface* s, uint64_t frameNumber, uint8_t* rgba) {
    flush(s->target.get(), frameNumber);
    g_d3d->CopyResource(s->readback.Get(), s->texture.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (FAILED(g_d3d->Map(s->readback.Get(), 0, D3D11_MAP_READ, 0, &map)) || !map.pData) return false;
    for (int y = 0; y < s->h; ++y)   // a Direct3D texture's first row is the top one
        memcpy(rgba + (size_t)y * s->w * 4, static_cast<const uint8_t*>(map.pData) + (size_t)y * map.RowPitch, (size_t)s->w * 4);
    g_d3d->Unmap(s->readback.Get(), 0);
    return true;
}

Scope::Scope() {}
Scope::~Scope() {}
}  // namespace gpu
}  // namespace rv
