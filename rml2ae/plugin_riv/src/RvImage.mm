#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#include "RvCore.h"

namespace rv {

bool readPng(const std::string& path, int& w, int& h, std::vector<uint8_t>& rgba) {
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
        if (!src) return false;
        CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
        CFRelease(src);
        if (!img) return false;
        bool ok = false;
        const size_t bpp = CGImageGetBitsPerPixel(img), bpc = CGImageGetBitsPerComponent(img);
        w = (int)CGImageGetWidth(img);
        h = (int)CGImageGetHeight(img);
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(img));   // the decoded samples, unconverted
        if (data && bpc == 8 && (bpp == 32 || bpp == 24)) {
            const uint8_t* p = CFDataGetBytePtr(data);
            const size_t row = CGImageGetBytesPerRow(img), n = bpp / 8;
            rgba.resize((size_t)w * h * 4);
            for (int y = 0; y < h; ++y) {
                const uint8_t* s = p + (size_t)y * row;
                uint8_t* d = rgba.data() + (size_t)y * w * 4;
                for (int x = 0; x < w; ++x, s += n, d += 4) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = n == 4 ? s[3] : 255; }
            }
            ok = true;
        }
        if (data) CFRelease(data);
        CGImageRelease(img);
        return ok;
    }
}

bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba) {
    @autoreleasepool {
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CFDataRef data = CFDataCreate(nullptr, rgba.data(), (CFIndex)rgba.size());
        CGDataProviderRef prov = CGDataProviderCreateWithCFData(data);
        CGImageRef img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, cs, (CGBitmapInfo)kCGImageAlphaLast | kCGBitmapByteOrderDefault, prov,
                                       nullptr, false, kCGRenderingIntentDefault);
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        CGImageDestinationRef dst = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
        bool ok = false;
        if (dst && img) { CGImageDestinationAddImage(dst, img, nullptr); ok = CGImageDestinationFinalize(dst); }
        if (dst) CFRelease(dst);
        if (img) CGImageRelease(img);
        CGDataProviderRelease(prov);
        CFRelease(data);
        CGColorSpaceRelease(cs);
        return ok;
    }
}

}  // namespace rv
