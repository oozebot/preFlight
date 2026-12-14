///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The AppKit half of the GUI crash recovery's top-level check: whether the UI thread runs a loop of AppKit's own
// instead of the main event loop. Declared in CrashRecoveryMac.cpp, which calls it.

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#import <AppKit/AppKit.h>

namespace DSKY
{
namespace CrashRecovery
{
namespace os
{

// True, with a static reason in `why`, while the UI thread is not at its top-level loop:
// - a modal window: wx's own modal loop, and a native open or save panel or an alert, which run with runModal outside
//   any wx loop;
// - a sheet attached to any window: a window-modal panel leaves modalWindow nil;
// - a run loop mode other than the default one: a menu being tracked, a window being moved or resized, a drag. The
//   recovery's timer fires in those modes because wx adds it to the run loop in the common modes.
// Called on the UI thread by the recovery's timer. Retains nothing; an exception AppKit raises is caught and answers
// busy, so the recovery waits for the next tick.
bool mac_ui_is_busy(const char **why) noexcept
{
    const char *reason = nullptr;
    @try
    {
        @autoreleasepool
        {
            if ([NSApp modalWindow] != nil)
                reason = "a modal window is open";
            if (reason == nullptr)
            {
                for (NSWindow *window in [NSApp windows])
                {
                    if ([window attachedSheet] != nil)
                    {
                        reason = "a sheet is open";
                        break;
                    }
                }
            }
            if (reason == nullptr)
            {
                NSString *mode = [[NSRunLoop currentRunLoop] currentMode];
                if (mode != nil && ![mode isEqualToString:NSDefaultRunLoopMode])
                    reason = [mode isEqualToString:NSEventTrackingRunLoopMode]
                                 ? "a menu, a window move or a drag is tracked"
                                 : "the run loop runs in a mode other than the default";
            }
        }
    }
    @catch (...)
    {
        reason = "AppKit's state could not be read";
    }
    if (reason == nullptr)
        return false;
    if (why != nullptr)
        *why = reason;
    return true;
}

} // namespace os
} // namespace CrashRecovery
} // namespace DSKY

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
