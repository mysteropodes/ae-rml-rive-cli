#import <AppKit/AppKit.h>
#include "RvDialog.h"

namespace rv {
std::string pickProject() {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.title = @"Choose a Rive project folder (the one with rive.yaml)";
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = YES;
        panel.allowsMultipleSelection = NO;
        if ([panel runModal] != NSModalResponseOK) return "";
        NSURL* url = panel.URLs.firstObject;
        return url ? std::string(url.path.UTF8String) : std::string();
    }
}
}
