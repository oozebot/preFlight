///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The macOS half of the GUI's crash recovery, its os:: layer: the top-level check (its AppKit half in
// CrashRecoveryMac.mm), the restart through posix_spawn of this executable with the test hooks' variables taken out of
// its environment and no descriptor beyond the standard three, Finder through open, the clipboard through wx, the path
// length limits and the local time. No dump is written.

#include "CrashRecovery.hpp"

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/platform/concurrency/Thread.hpp"

#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/window.h>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#include <crt_externs.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace DSKY
{
namespace CrashRecovery
{

namespace crash = Luminary::crash;
namespace fs = boost::filesystem;

namespace
{

#ifdef PREFLIGHT_TEST_HOOKS
// The test hooks' variables that act on the application (replay edits, open panels, switch printers, fault or
// fail on purpose, dump and exit). The restarted instance gets none of them, so it replays nothing and arms no
// test fault. A new hook that acts on the application is added here. The hooks that only observe or answer
// (PREFLIGHT_AUTO_DISMISS_DIALOGS, PREFLIGHT_GUI_BUDGET, PREFLIGHT_COMMAND_TRACE, PREFLIGHT_CRASH_RESTART_STAY,
// PREFLIGHT_CLOSE_WHEN, which closes the window only when the gate asks, the probes) and the user's settings
// (PREFLIGHT_LOGLEVEL, PREFLIGHT_NO_CRASH_REPORT) stay. A build without the
// test hooks reads none of these, so it passes its environment on as it is.
struct DroppedVariable
{
    enum class Match
    {
        Name,   // the whole name
        Prefix, // every name that starts with it
        Suffix, // every PREFLIGHT_ name that ends with it
    };
    Match match;
    const char *text;
};
const DroppedVariable DROPPED_TEST_VARIABLES[] = {
    {DroppedVariable::Match::Name, "PREFLIGHT_CRASH_TEST"},
    {DroppedVariable::Match::Name, "PREFLIGHT_CRASH_DUMP_FAIL"},
    {DroppedVariable::Match::Suffix, "_AT_MS"},
    {DroppedVariable::Match::Name, "PREFLIGHT_OPEN_OVERRIDES"},
    {DroppedVariable::Match::Prefix, "PREFLIGHT_CYCLE_"},
    {DroppedVariable::Match::Name, "PREFLIGHT_RENDER_STEPS"},
    {DroppedVariable::Match::Name, "PREFLIGHT_RENDER_OUT"},
    {DroppedVariable::Match::Name, "PREFLIGHT_RENDER_FAIL"},
    {DroppedVariable::Match::Name, "PREFLIGHT_RENDER_CRASH_AFTER_ARM"},
    {DroppedVariable::Match::Name, "PREFLIGHT_SELECT_PRINTER"},
    {DroppedVariable::Match::Name, "PREFLIGHT_SET_EXTRUDERS"},
    {DroppedVariable::Match::Name, "PREFLIGHT_SIDEBAR_TAB"},
    {DroppedVariable::Match::Prefix, "PREFLIGHT_DUMP_SIDEBAR"},
    {DroppedVariable::Match::Name, "PREFLIGHT_GUI_PROBE"},
    {DroppedVariable::Match::Name, "PREFLIGHT_CAL_SCRIPT"},
};

// `entry` is NAME=value; names are compared case-sensitively, as the environment keeps them
bool is_dropped_test_variable(const char *entry)
{
    const char *eq = std::strchr(entry, '=');
    const std::string_view name(entry, eq != nullptr ? size_t(eq - entry) : std::strlen(entry));
    if (!name.starts_with("PREFLIGHT_"))
        return false;
    for (const DroppedVariable &dropped : DROPPED_TEST_VARIABLES)
    {
        switch (dropped.match)
        {
        case DroppedVariable::Match::Name:
            if (name == dropped.text)
                return true;
            break;
        case DroppedVariable::Match::Prefix:
            if (name.starts_with(dropped.text))
                return true;
            break;
        case DroppedVariable::Match::Suffix:
            if (name.ends_with(dropped.text))
                return true;
            break;
        }
    }
    return false;
}

// The environment of the process that faulted without the test hooks that act on the application, as an envp
// array that points into this process's own environment
std::vector<char *> environment_without_test_variables()
{
    std::vector<char *> out;
    for (char **entry = *::_NSGetEnviron(); entry != nullptr && *entry != nullptr; ++entry)
        if (!is_dropped_test_variable(*entry))
            out.push_back(*entry);
    out.push_back(nullptr);
    return out;
}
#endif // PREFLIGHT_TEST_HOOKS

// This executable's path as dyld reports it, with its links and dot segments resolved where realpath can; empty when
// dyld does not report it
std::string executable_path()
{
    std::vector<char> buffer(PATH_MAX);
    uint32_t size = uint32_t(buffer.size());
    if (::_NSGetExecutablePath(buffer.data(), &size) != 0)
    {
        // The buffer was too small: `size` now holds the length the call needs
        buffer.resize(size);
        if (size == 0 || ::_NSGetExecutablePath(buffer.data(), &size) != 0)
            return {};
    }
    char resolved[PATH_MAX];
    if (::realpath(buffer.data(), resolved) == nullptr)
        return std::string(buffer.data());
    return std::string(resolved);
}

// A spawned process inherits only the standard three descriptors, so it holds none of this process's files or locks:
// POSIX_SPAWN_CLOEXEC_DEFAULT closes in the child every descriptor the file actions do not name, and each of 0, 1 and 2
// that is open here is named. One that is closed here stays closed in the child, since naming it fails the spawn.
int add_descriptor_actions(posix_spawn_file_actions_t &actions)
{
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd)
        if (::fcntl(fd, F_GETFD) != -1)
            if (const int rc = ::posix_spawn_file_actions_addinherit_np(&actions, fd); rc != 0)
                return rc;
    return 0;
}

// The spawn's attributes and file actions, destroyed with it
struct SpawnSetup
{
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t actions;
    bool have_attr = false;
    bool have_actions = false;

    ~SpawnSetup()
    {
        if (have_actions)
            ::posix_spawn_file_actions_destroy(&actions);
        if (have_attr)
            ::posix_spawnattr_destroy(&attr);
    }
};

// Starts `path` with `argv` and `envp`, an empty signal mask, every signal at its default action and only the
// standard descriptors. Returns 0 with the child's PID in `child`, or the error of the step named in `step`.
int spawn_with_standard_descriptors(const char *path, char *const *argv, char *const *envp, pid_t &child,
                                    const char *&step)
{
    SpawnSetup setup;
    step = "posix_spawnattr_init";
    int rc = ::posix_spawnattr_init(&setup.attr);
    setup.have_attr = rc == 0;
    if (rc == 0)
    {
        step = "posix_spawn_file_actions_init";
        rc = ::posix_spawn_file_actions_init(&setup.actions);
        setup.have_actions = rc == 0;
    }
    sigset_t empty;
    sigset_t all;
    sigemptyset(&empty);
    sigfillset(&all);
    if (rc == 0)
    {
        step = "posix_spawnattr_setflags";
        rc = ::posix_spawnattr_setflags(&setup.attr, short(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF |
                                                           POSIX_SPAWN_CLOEXEC_DEFAULT));
    }
    if (rc == 0)
    {
        step = "posix_spawnattr_setsigmask";
        rc = ::posix_spawnattr_setsigmask(&setup.attr, &empty);
    }
    if (rc == 0)
    {
        step = "posix_spawnattr_setsigdefault";
        rc = ::posix_spawnattr_setsigdefault(&setup.attr, &all);
    }
    if (rc == 0)
    {
        step = "the descriptor actions";
        rc = add_descriptor_actions(setup.actions);
    }
    child = 0;
    if (rc == 0)
    {
        step = "posix_spawn";
        rc = ::posix_spawn(&child, path, &setup.actions, &setup.attr, argv, envp);
    }
    return rc;
}

// Waits for `child` on a thread of its own, so a file manager request that exits leaves no zombie and the UI thread
// never blocks on it; an exit other than 0 is logged
void reap_in_background(pid_t child)
{
    try
    {
        Luminary::start_thread("pf_reap_open",
                               [child]()
                               {
                                   int status = 0;
                                   pid_t got = 0;
                                   do
                                       got = ::waitpid(child, &status, 0);
                                   while (got < 0 && errno == EINTR);
                                   if (got == child && !(WIFEXITED(status) && WEXITSTATUS(status) == 0))
                                       BOOST_LOG_TRIVIAL(error)
                                           << "Crash notice: open did not show the file, wait status " << status;
                               })
            .detach();
    }
    catch (const std::exception &e)
    {
        // Without the thread the exited child stays a zombie until this process ends
        BOOST_LOG_TRIVIAL(error) << "Crash notice: the wait for open did not start: " << e.what();
    }
}

} // namespace

namespace os
{

// The AppKit half of the top-level check, in CrashRecoveryMac.mm: true, with a static reason in `why`, while the UI
// thread runs a loop of AppKit's own (a modal window, a sheet, a run loop mode other than the default)
bool mac_ui_is_busy(const char **why) noexcept;

// The Cocoa half of the top-level check: a captured mouse, a modal window (a native open or save panel or an alert,
// which run outside any wx loop), a sheet, or a tracked menu, window move or drag, each of which runs a loop of its
// own or takes the input
bool at_top_level_native(std::string &why)
{
    if (wxWindow::GetCapture() != nullptr)
    {
        why = "the mouse is captured";
        return false;
    }
    const char *busy = nullptr;
    if (mac_ui_is_busy(&busy))
    {
        why = busy != nullptr ? busy : "AppKit runs a loop of its own";
        return false;
    }
    return true;
}

// No dump-only helper is started on macOS, so a request for one writes nothing and ends nothing
void write_dump_only(const std::string &)
{
    DBG_COUNT_LOAD("CRASH_DUMP_HELPER_UNSUPPORTED");
    BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the request is not acted on: no dump is written on this platform";
}

// No dump is written on macOS: the notice's .dmp never exists, so the notice names no .dmp
void dump_crashed_process(const crash::RestartNotice &) {}

// Starts the restart, this executable with its own arguments, the cleaned environment, an empty signal mask, every
// signal at its default action and only the standard descriptors; returns its PID as the process handle
crash::os::ProcessHandle start_restart(const std::vector<std::string> &arguments)
{
    // argv[0] is the resolved executable, as the application's own relaunch passes it
    const std::string exe = executable_path();
    if (exe.empty())
    {
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: the restart did not start, _NSGetExecutablePath failed";
        return nullptr;
    }
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 2);
    argv.push_back(const_cast<char *>(exe.c_str()));
    for (const std::string &arg : arguments)
        argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
#ifdef PREFLIGHT_TEST_HOOKS
    std::vector<char *> environment = environment_without_test_variables();
    char *const *envp = environment.data();
#else
    char *const *envp = *::_NSGetEnviron(); // this process's own environment
#endif

    pid_t child = 0;
    const char *step = "posix_spawn";
    const int rc = spawn_with_standard_descriptors(exe.c_str(), argv.data(), envp, child, step);
    if (rc != 0 || child <= 0)
    {
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: the restart did not start, " << step << " failed, error " << rc
                                 << " (" << std::strerror(rc) << ")";
        return nullptr;
    }
    return reinterpret_cast<crash::os::ProcessHandle>(static_cast<intptr_t>(child));
}

// The clipboard gets exactly `text`: wx's text object keeps its line ends on macOS, and the general pasteboard keeps
// the text after this process exits
void copy_to_clipboard(wxWindow *, const std::string &text)
{
    if (!wxTheClipboard->Open())
        return;
    wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text.data(), text.size())));
    wxTheClipboard->Flush();
    wxTheClipboard->Close();
}

// Finder shows the file selected in its folder (open -R), or opens the folder itself; a file that is gone opens the
// folder that held it. open runs with no shell, through the same spawn as the restart.
void reveal_in_file_manager(const std::string &path)
{
    const fs::path target(path);
    boost::system::error_code ec;
    std::vector<std::string> args{"/usr/bin/open"};
    if (fs::is_directory(target, ec))
        args.push_back(path);
    else if (fs::exists(target, ec))
    {
        args.push_back("-R");
        args.push_back(path);
    }
    else if (fs::is_directory(target.parent_path(), ec))
        args.push_back(target.parent_path().string());
    else
    {
        BOOST_LOG_TRIVIAL(error) << "Crash notice: there is nothing to show at " << path;
        return;
    }
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (std::string &arg : args)
        argv.push_back(arg.data());
    argv.push_back(nullptr);

    pid_t child = 0;
    const char *step = "posix_spawn";
    const int rc = spawn_with_standard_descriptors(argv[0], argv.data(), *::_NSGetEnviron(), child, step);
    if (rc != 0 || child <= 0)
    {
        BOOST_LOG_TRIVIAL(error) << "Crash notice: open did not start, " << step << " failed, error " << rc << " ("
                                 << std::strerror(rc) << ")";
        return;
    }
    reap_in_background(child);
}

// The whole path within PATH_MAX bytes, each name within NAME_MAX
bool path_too_long(const std::wstring &path)
{
    const std::string bytes = boost::nowide::narrow(path);
    if (bytes.size() >= PATH_MAX)
        return true;
    for (size_t start = 0; start <= bytes.size();)
    {
        size_t end = bytes.find('/', start);
        if (end == std::string::npos)
            end = bytes.size();
        if (end - start > NAME_MAX)
            return true;
        start = end + 1;
    }
    return false;
}

void local_time(std::time_t t, std::tm &out)
{
    if (localtime_r(&t, &out) == nullptr)
        out = std::tm{};
}

} // namespace os

} // namespace CrashRecovery
} // namespace DSKY

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
