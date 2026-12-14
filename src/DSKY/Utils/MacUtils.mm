///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#import "AppUpdater.hpp"

#import <Foundation/Foundation.h>

namespace Luminary {

// AppUpdater.hpp
std::string get_downloads_path_mac()
{
	// 1)
	NSArray * paths = NSSearchPathForDirectoriesInDomains (NSDownloadsDirectory, NSUserDomainMask, YES);
	NSString * desktopPath = [paths objectAtIndex:0];
    return std::string([desktopPath UTF8String]);
	// 2)
	//[NSURL fileURLWithPath:[NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"]];
	//return std::string();
}

// GUI_Init.cpp. macOS window restoration is switched off for this process: preFlight keeps its own recovery copy
// and restores nothing from AppKit's saved window state, and after repeated crashes soon after launch AppKit would
// otherwise put a modal "unexpectedly quit, reopen its windows?" alert in front of the next launch before any of
// preFlight's code runs, which holds the crash report's restart and its recovery behind a question. Registered as
// a default before the application finishes launching, where AppKit reads it.
void mac_disable_window_restoration()
{
    @autoreleasepool
    {
        [[NSUserDefaults standardUserDefaults] registerDefaults:@{@"ApplePersistenceIgnoreState" : @YES}];
    }
}

}
