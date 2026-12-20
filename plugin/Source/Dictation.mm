// Starts macOS dictation into whatever text field has keyboard focus (the Coach prompt line).
#import <AppKit/AppKit.h>
#include <vector>
#include <algorithm>
#include <cmath>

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

namespace qualia
{
// PNG of a macOS SF Symbol ("plus", "mic", "camera.viewfinder") drawn in black on transparent, for
// the Coach tab's icon buttons; the plug-in tints it. False when the symbol is not available.
bool systemSymbolPng (const char* name, int pixels, std::vector<unsigned char>& out)
{
    @autoreleasepool
    {
        NSImage* symbol = [NSImage imageWithSystemSymbolName: [NSString stringWithUTF8String: name] accessibilityDescription: nil];
        if (symbol == nil) return false;
        symbol = [symbol imageWithSymbolConfiguration: [NSImageSymbolConfiguration configurationWithPointSize: pixels * 0.75
                                                                                                        weight: NSFontWeightMedium]];
        const NSSize size = symbol.size;
        const double scale = pixels / std::max (size.width, size.height);
        const int w = std::max (1, (int) std::lround (size.width * scale)), h = std::max (1, (int) std::lround (size.height * scale));
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes: nullptr pixelsWide: w pixelsHigh: h
                                    bitsPerSample: 8 samplesPerPixel: 4 hasAlpha: YES isPlanar: NO
                                    colorSpaceName: NSDeviceRGBColorSpace bytesPerRow: 0 bitsPerPixel: 0];
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext: [NSGraphicsContext graphicsContextWithBitmapImageRep: rep]];
        [symbol drawInRect: NSMakeRect (0, 0, w, h)];
        [NSGraphicsContext restoreGraphicsState];
        NSData* png = [rep representationUsingType: NSBitmapImageFileTypePNG properties: @{}];
        if (png == nil) return false;
        const auto* bytes = static_cast<const unsigned char*> (png.bytes);
        out.assign (bytes, bytes + png.length);
        return true;
    }
}
}
