// Starts macOS dictation into whatever text field has keyboard focus (the Coach prompt line).
#import <AppKit/AppKit.h>

namespace qualia
{
bool startSystemDictation()
{
    // NSApplication handles startDictation: in any app that shows a text field; it asks the
    // user to turn dictation on in System Settings if it is off.
    return [NSApp sendAction: NSSelectorFromString (@"startDictation:") to: nil from: nil];
}
}
