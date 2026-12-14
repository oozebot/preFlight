///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <string>

#if defined(PREFLIGHT_CRASH_REPORT)
#include <ctime>
#include <vector>

#include <boost/filesystem/path.hpp>

#include "luminary/platform/crash/CrashOs.hpp"

class wxWindow;

namespace Luminary::crash
{
struct RestartNotice;
} // namespace Luminary::crash
#endif

namespace DSKY
{

// The GUI side of the crash report. With PREFLIGHT_CRASH_REPORT (Windows) only: elsewhere every entry point does
// nothing and show_launch_notice() returns false.
//
// A fault off the UI thread parks its thread and taints the process. The polling timer sees the taint and,
// from the top-level event loop only, recovers: it cancels the slice, writes the crash files and a recovery
// copy of the project, leaves a restart notice and starts a new preFlight, which writes the crashed process's
// dump, ends that process and reopens the copy. Every launch shows one notice for the crashes it finds.
namespace CrashRecovery
{

// Before any window: an instance started by a crash restart (--show-crash-report <notice>) validates the
// notice, writes the crashed process's dump into the crash folder and ends that process. A dump-only helper
// (--write-crash-dump "<pid> <start time> <thread> <exception pointers> <dump path>", started by a GUI fault whose
// recovery would need the damaged heap) does the same for the process that started it and returns true: the
// caller then exits without a window. Any other start returns false at once.
bool on_startup(int argc, char **argv);

// Once the main window is up: the 250 ms timer that polls the taint. Its first tick in the main event loop
// makes recovery available and sets the report's phase to running.
void start_polling();

// Shutdown starts: recovery is no longer available, the phase reads shutdown and the timer stops.
void on_shutdown();

// At post_init: collects this launch's crashes (the restart's own, and the reports, markers and Windows
// events of GUI and viewer processes that died) and, when there is one, shows a single notice shortly
// after, merged with `render_notice` (the render guard's text). A restarted editor reopens its recovery
// copy first, and the notice offers to save it. Returns false when there is nothing to show, and the caller then
// shows the render guard's notice itself.
bool show_launch_notice(const std::string &render_notice);

#ifdef _WIN32
// One argument quoted the way CommandLineToArgvW reads it back.
std::wstring quote_argument(const std::wstring &arg);
#endif

#if defined(PREFLIGHT_CRASH_REPORT)
// The recovery's own translation units share what follows: the recovery itself (CrashRecovery.cpp) and its
// platform half (CrashRecoveryWin.cpp on Windows), which implements os::.

// One of the two places a crash folder can be: beside the executable, or in the data directory.
bool is_crash_folder(const boost::filesystem::path &folder);

namespace os
{

// The platform half of the check that the UI runs its top-level event loop: false, with the reason in `why`,
// while a menu, a window move, a mouse capture or a system dialog runs a loop of its own.
bool at_top_level_native(std::string &why);
// Starts the restart: this executable with `arguments` and the environment without the test hooks' variables
// that act on the application. Returns its process, or null when it did not start.
Luminary::crash::os::ProcessHandle start_restart(const std::vector<std::string> &arguments);
// Shows the file `path` in the platform's file manager: its folder, with the file selected where the file manager
// can.
void reveal_in_file_manager(const std::string &path);
// The clipboard gets exactly `text`, owned by the window `owner`.
void copy_to_clipboard(wxWindow *owner, const std::string &text);
// `path` is too long for the platform's file calls.
bool path_too_long(const std::wstring &path);
// The local date and time of `t`.
void local_time(std::time_t t, std::tm &out);
// The dump-only helper's whole run, from the value of --write-crash-dump.
void write_dump_only(const std::string &value);
// The restarted instance writes the crashed process's dump the notice names, while that process still waits.
void dump_crashed_process(const Luminary::crash::RestartNotice &notice);
#ifdef __linux__
// Marks the session marker when the connection to the X server breaks, before GDK's handler ends the process.
void watch_display_loss();
#endif

} // namespace os
#endif

} // namespace CrashRecovery
} // namespace DSKY
