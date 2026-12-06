// rv_live — a floating window that plays a .riv forward in real time with the plugin's own renderer, driven by the
// Rive Player Live panel through two small files in the support folder:
//   live.tsv        written by the panel: what to play and the view model values
//   live-state.tsv  written here: the properties of the loaded file and the frame rate
// A scripted simulation only runs forward; here it is never asked to jump in time, so editing stays real time.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include "RvCore.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <chrono>
#include <fstream>
#include <sstream>
#include <map>

namespace {
struct Control {
    std::string path;
    int artboard = 0;
    bool playing = true;
    long restart = 0, quit = 0;
    double scale = 0.5;
    std::vector<rv::Value> values;
};
std::string controlPath() { return rv::supportDir() + "/live.tsv"; }
std::string statePath() { return rv::supportDir() + "/live-state.tsv"; }
bool readControl(Control& c) {
    std::ifstream f(controlPath());
    if (!f) return false;
    c = Control();
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string k = line.substr(0, tab), v = line.substr(tab + 1);
        if (k == "path") c.path = v;
        else if (k == "artboard") c.artboard = atoi(v.c_str());
        else if (k == "playing") c.playing = v != "0";
        else if (k == "restart") c.restart = atol(v.c_str());
        else if (k == "quit") c.quit = atol(v.c_str());
        else if (k == "scale") c.scale = atof(v.c_str());
        else if (k == "v") { const size_t t2 = v.find('\t'); if (t2 != std::string::npos) c.values.push_back({v.substr(0, t2), v.substr(t2 + 1)}); }
    }
    if (c.scale <= 0 || c.scale > 1) c.scale = 0.5;
    return true;
}
void writeState(const std::string& text) {
    const std::string tmp = statePath() + ".tmp";
    { std::ofstream f(tmp, std::ios::trunc); f << text; }
    rename(tmp.c_str(), statePath().c_str());
}
}

@interface Live : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation Live {
    NSWindow* _window;
    NSView* _view;
    NSTimer* _timer;
    std::shared_ptr<rv::Source> _src;
    Control _c;
    bool _have;
    time_t _mtime;
    long _mnsec;
    std::string _loaded;
    int _loadedArtboard;
    long _restart, _quit;
    int _aw, _ah;
    double _t;
    std::chrono::steady_clock::time_point _last, _fpsAt;
    int _frames;
    std::string _props, _error;
    bool _dirty;
}
- (void)applicationDidFinishLaunching:(NSNotification*)n {
    _aw = 1920; _ah = 1080; _have = false; _mtime = 0; _mnsec = 0; _loadedArtboard = -1; _t = 0; _frames = 0; _dirty = true;
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 640, 360)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Rive Player Live";
    _window.level = NSFloatingWindowLevel;
    _window.hidesOnDeactivate = NO;
    _window.delegate = self;
    _window.releasedWhenClosed = NO;
    _view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 640, 360)];
    _view.wantsLayer = YES;
    _view.layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
    _view.layer.contentsGravity = kCAGravityResizeAspect;
    _view.layer.minificationFilter = kCAFilterLinear;
    _window.contentView = _view;
    [_window setFrameAutosaveName:@"RivePlayerLive"];
    [_window orderFrontRegardless];
    if (!readControl(_c)) _c = Control();
    _restart = _c.restart; _quit = _c.quit;
    _last = _fpsAt = std::chrono::steady_clock::now();
    _timer = [NSTimer timerWithTimeInterval:1.0 / 120 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)a { return YES; }
- (void)applicationWillTerminate:(NSNotification*)n {
    writeState("closed\t1\n");
    _src.reset();
    rv::closeAllSources();
}
- (void)publish:(double)fps {
    std::ostringstream s;
    s << "pid\t" << getpid() << "\n";
    s << "file\t" << _loaded << "\n" << "artboard\t" << _loadedArtboard << "\n" << "size\t" << _aw << "\t" << _ah << "\n";
    s << "fps\t" << (int)(fps + 0.5) << "\n" << "time\t" << _t << "\n";
    if (!_error.empty()) s << "error\t" << _error << "\n";
    s << _props;
    writeState(s.str());
}
- (void)load {
    _error.clear(); _props.clear();
    _src.reset();
    _loaded = _c.path; _loadedArtboard = _c.artboard; _t = 0; _dirty = true;
    if (_c.path.empty()) return;
    std::string err;
    _src = rv::Source::open(_c.path, err);
    if (!_src) { _error = err.empty() ? "cannot open the file" : err; [self publish:0]; return; }
    const std::string d = _src->describe();
    // "... 'Main' 1920x1080 ..." : the default artboard's size
    for (size_t i = 0; i + 2 < d.size(); ++i) {
        int w = 0, h = 0;
        if (isdigit((unsigned char)d[i]) && (i == 0 || !isdigit((unsigned char)d[i - 1])) && sscanf(d.c_str() + i, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { _aw = w; _ah = h; break; }
    }
    std::ostringstream p;
    for (const auto& pr : _src->props(_c.artboard)) p << "p\t" << pr.path << "\t" << pr.type << "\t" << pr.value << "\n";
    _props = p.str();
    _window.contentAspectRatio = NSMakeSize(_aw, _ah);
    NSRect fr = [_window contentRectForFrameRect:_window.frame];
    fr.size.height = round(fr.size.width * _ah / _aw);
    [_window setFrame:[_window frameRectForContentRect:fr] display:YES];
    NSString* name = [[NSString stringWithUTF8String:_c.path.c_str()] lastPathComponent];
    _window.title = [NSString stringWithFormat:@"Rive Player Live — %@", name ?: @""];
    [self publish:0];
}
- (void)tick {
    struct stat sb;
    if (stat(controlPath().c_str(), &sb) == 0 && (sb.st_mtimespec.tv_sec != _mtime || sb.st_mtimespec.tv_nsec != _mnsec)) {
        _mtime = sb.st_mtimespec.tv_sec; _mnsec = sb.st_mtimespec.tv_nsec;
        Control c;
        if (readControl(c)) {
            if (c.quit != _quit) { [NSApp terminate:nil]; return; }
            const bool reload = c.path != _loaded || c.artboard != _loadedArtboard;
            const bool restart = c.restart != _restart;
            _c = c; _restart = c.restart;
            if (reload) [self load];
            else if (restart) _t = 0;
            _dirty = true;
        }
    }
    // the panel rewrites live.tsv every few seconds while it is open: without it (panel or host closed), leave
    if (_mtime && time(nullptr) - _mtime > 20) { [NSApp terminate:nil]; return; }
    const auto now = std::chrono::steady_clock::now();
    double dt = std::chrono::duration<double>(now - _last).count();
    if (!_src) { _last = now; return; }
    if (dt < 1.0 / 62 && !_dirty) return;   // at most the display's rate
    _last = now;
    if (dt > 0.1) dt = 0.1;
    if (_c.playing) _t += dt; else if (!_dirty) return;
    _dirty = false;
    const CGFloat backing = _window.backingScaleFactor;
    int w = (int)fmin(_aw * _c.scale, _view.bounds.size.width * backing);
    if (w < 16) w = 16;
    w &= ~1;
    int h = (int)lround((double)w * _ah / _aw);
    h += h & 1;
    rv::Frame f;
    std::string err;
    if (!_src->frame(_t, _c.values, w, h, false, f, err, _c.artboard, true, nullptr)) {
        if (err != _error) { _error = err; [self publish:0]; }
        return;
    }
    if (!_error.empty()) _error.clear();
    CFDataRef data = CFDataCreate(nullptr, f.rgba.data(), (CFIndex)f.rgba.size());
    CGDataProviderRef prov = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef img = CGImageCreate((size_t)f.width, (size_t)f.height, 8, 32, (size_t)f.width * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault, prov, nullptr, false, kCGRenderingIntentDefault);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _view.layer.contents = (__bridge id)img;
    [CATransaction commit];
    CGImageRelease(img); CGColorSpaceRelease(cs); CGDataProviderRelease(prov); CFRelease(data);
    ++_frames;
    const double span = std::chrono::duration<double>(now - _fpsAt).count();
    if (span >= 1.0) { [self publish:_frames / span]; _frames = 0; _fpsAt = now; }
}
@end

int main(int argc, char** argv) {
    @autoreleasepool {
        // one window at a time
        const std::string lock = rv::supportDir() + "/live.lock";
        const int fd = open(lock.c_str(), O_CREAT | O_RDWR, 0644);
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0) return 0;
        NSApplication* app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        Live* live = [Live new];
        app.delegate = live;
        [app run];
    }
    return 0;
}
