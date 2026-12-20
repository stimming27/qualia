// Starts macOS dictation into whatever text field has keyboard focus (the Coach prompt line).
#import <AppKit/AppKit.h>
#include <vector>

namespace qualia
{
bool startSystemDictation()
{
    // NSApplication handles startDictation: in any app that shows a text field; it asks the
    // user to turn dictation on in System Settings if it is off.
    return [NSApp sendAction: NSSelectorFromString (@"startDictation:") to: nil from: nil];
}
}

namespace qualia
{
// PNG bytes of an image on the clipboard (a screenshot taken with Cmd-Ctrl-Shift-4, or copied
// from Preview or a browser). False when the clipboard holds no image.
bool clipboardImagePng (std::vector<unsigned char>& out)
{
    @autoreleasepool
    {
        NSPasteboard* board = [NSPasteboard generalPasteboard];
        NSArray* images = [board readObjectsForClasses: @[ [NSImage class] ] options: @{}];
        if (images.count == 0) return false;
        NSImage* image = images.firstObject;
        CGImageRef cg = [image CGImageForProposedRect: nil context: nil hints: nil];
        if (cg == nullptr) return false;
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage: cg];
        NSData* png = [rep representationUsingType: NSBitmapImageFileTypePNG properties: @{}];
        if (png == nil) return false;
        const auto* bytes = static_cast<const unsigned char*> (png.bytes);
        out.assign (bytes, bytes + png.length);
        return true;
    }
}
}
