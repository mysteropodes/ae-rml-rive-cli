// Windows counterpart of RvImage.mm: PNG <-> RGBA8 through the Windows Imaging Component (pixels as stored, no
// colour conversion).
#include "RvCore.h"

#include <windows.h>
#include <wincodec.h>

namespace rv {
namespace {

std::wstring widePath(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    for (auto& c : w) if (c == L'/') c = L'\\';
    return w;
}

// COM on the calling thread (After Effects' render threads have none), undone only when this call set it up.
struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() { if (hr == S_OK || hr == S_FALSE) CoUninitialize(); }
};

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

}  // namespace

bool readPng(const std::string& path, int& w, int& h, std::vector<uint8_t>& rgba) {
    ComScope com;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(widePath(path).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        UINT uw = 0, uh = 0;
        if (SUCCEEDED(conv->GetSize(&uw, &uh)) && uw > 0 && uh > 0 && uw < 32768 && uh < 32768) {
            rgba.resize((size_t)uw * uh * 4);
            if (SUCCEEDED(conv->CopyPixels(nullptr, uw * 4, (UINT)rgba.size(), rgba.data()))) {
                w = (int)uw;
                h = (int)uh;
                ok = true;
            }
        }
    }
    release(conv);
    release(frame);
    release(decoder);
    release(factory);
    return ok;
}

bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba) {
    if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * h * 4) return false;
    ComScope com;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(widePath(path).c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize((UINT)w, (UINT)h)) && SUCCEEDED(frame->SetPixelFormat(&fmt))) {
        // the encoder answers with the closest format it writes: RGBA as asked, or BGRA on older systems
        std::vector<uint8_t> px(rgba.begin(), rgba.begin() + (size_t)w * h * 4);
        bool known = true;
        if (IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) { for (size_t i = 0; i < px.size(); i += 4) std::swap(px[i], px[i + 2]); }
        else if (!IsEqualGUID(fmt, GUID_WICPixelFormat32bppRGBA)) known = false;
        ok = known && SUCCEEDED(frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)px.size(), px.data())) && SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(encoder->Commit());
    }
    release(frame);
    release(encoder);
    release(stream);
    release(factory);
    return ok;
}

}  // namespace rv
