///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The Linux half of the GUI's crash recovery, its os:: layer: the GTK half of the top-level check, the restart through
// posix_spawn of /proc/self/exe with the test hooks' variables taken out of its environment and no descriptor beyond
// the standard three (an AppImage's mount pipe excepted), the file manager through xdg-open, the clipboard through wx,
// the path length limits and the local time. No dump is written: a crash's files are the .txt and the .ini.

#include "CrashRecovery.hpp"

#if defined(__linux__) && defined(PREFLIGHT_CRASH_REPORT)

#include "GUI.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/platform/crash/CrashReport.hpp"

#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/window.h>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

// Last, so GLib's macros (MIN, MAX, TRUE, FALSE) reach no other header
#include <gtk/gtk.h>
// After GTK, as the last include: it brings Xlib's macros (None, Status, Bool)
#include <gdk/gdkx.h>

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
    for (char **entry = environ; entry != nullptr && *entry != nullptr; ++entry)
        if (!is_dropped_test_variable(*entry))
            out.push_back(*entry);
    out.push_back(nullptr);
    return out;
}
#endif // PREFLIGHT_TEST_HOOKS

// The descriptors above the standard three that this process inherited across its exec and that are read ends of
// pipes, in ascending order. False when /proc/self/fd cannot be read.
bool inherited_pipe_read_ends(std::vector<int> &out)
{
    DIR *dir = ::opendir("/proc/self/fd");
    if (dir == nullptr)
        return false;
    const int own = ::dirfd(dir);
    while (const dirent *entry = ::readdir(dir))
    {
        char *end = nullptr;
        const long fd = std::strtol(entry->d_name, &end, 10);
        if (end == entry->d_name || *end != '\0' || fd < 3 || fd > INT_MAX || int(fd) == own)
            continue;
        const int fd_flags = ::fcntl(int(fd), F_GETFD);
        if (fd_flags < 0 || (fd_flags & FD_CLOEXEC) != 0)
            continue;
        struct stat st;
        if (::fstat(int(fd), &st) != 0 || !S_ISFIFO(st.st_mode))
            continue;
        const int status_flags = ::fcntl(int(fd), F_GETFL);
        if (status_flags < 0 || (status_flags & O_ACCMODE) != O_RDONLY)
            continue;
        out.push_back(int(fd));
    }
    ::closedir(dir);
    std::sort(out.begin(), out.end());
    return true;
}

// The restart inherits only the standard three descriptors, so it holds none of this process's files or locks. An
// AppImage's runtime unmounts the image once no process holds the pipe it handed to this process, and the restart runs
// from that mount: under an AppImage every inherited pipe read end is kept, moved down to 3 and up.
int add_descriptor_actions(posix_spawn_file_actions_t &actions)
{
    std::vector<int> kept;
    if (std::getenv("APPIMAGE") != nullptr && !inherited_pipe_read_ends(kept))
    {
        // Without the list the restart keeps every descriptor this process does not close on exec
        DBG_COUNT_LOAD("CRASH_RESTART_FD_SCAN_FAILED");
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: /proc/self/fd could not be read, the restart keeps every "
                                    "descriptor not closed on exec";
        return 0;
    }
    // Ascending sources onto ascending targets from 3: a target is never a source still to be moved
    for (size_t i = 0; i < kept.size(); ++i)
        if (kept[i] != int(3 + i))
            if (const int rc = ::posix_spawn_file_actions_adddup2(&actions, kept[i], int(3 + i)); rc != 0)
                return rc;
    return ::posix_spawn_file_actions_addclosefrom_np(&actions, int(3 + kept.size()));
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

XIOErrorHandler s_previous_io_error = nullptr;

// The connection to the X server broke: the server ended (a logoff, a remote session closed), the window was closed
// through the server, or the connection failed. The session marker is marked, then the handler found at install
// ends the process as before; it reads errno, which is handed on as it was.
int on_display_lost(Display *display)
{
    const int saved_errno = errno;
    crash::mark_display_lost();
    errno = saved_errno;
    if (s_previous_io_error != nullptr)
        s_previous_io_error(display);
    ::_exit(1);
}

} // namespace

namespace os
{

// The GTK half of the top-level check: a captured mouse, a GTK grab, or a native dialog or menu, which runs a loop of
// its own or takes the input (a native file chooser or message box is not a wxDialog)
bool at_top_level_native(std::string &why)
{
    if (wxWindow::GetCapture() != nullptr)
    {
        why = "the mouse is captured";
        return false;
    }
    if (gtk_grab_get_current() != nullptr)
    {
        why = "a GTK grab is held";
        return false;
    }
    bool modal = false;
    bool menu = false;
    GList *toplevels = gtk_window_list_toplevels();
    for (GList *item = toplevels; item != nullptr; item = item->next)
    {
        GtkWidget *widget = static_cast<GtkWidget *>(item->data);
        if (widget == nullptr || !GTK_IS_WINDOW(widget) || !gtk_widget_get_visible(widget))
            continue;
        GtkWindow *window = GTK_WINDOW(widget);
        if (gtk_window_get_modal(window))
            modal = true;
        else if (gtk_window_get_window_type(window) == GTK_WINDOW_POPUP)
        {
            // An open menu is a GtkMenu inside a popup window
            GtkWidget *child = gtk_bin_get_child(GTK_BIN(window));
            if (child != nullptr && GTK_IS_MENU(child))
                menu = true;
        }
    }
    g_list_free(toplevels);
    if (modal)
    {
        why = "a system dialog is open";
        return false;
    }
    if (menu)
    {
        why = "a menu is open";
        return false;
    }
    return true;
}

// No dump-only helper is started on Linux, so a request for one writes nothing and ends nothing
void write_dump_only(const std::string &)
{
    DBG_COUNT_LOAD("CRASH_DUMP_HELPER_UNSUPPORTED");
    BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the request is not acted on: no dump is written on this platform";
}

// No dump is written on Linux: the notice's .dmp never exists, so the notice names only the .txt and the .ini
void dump_crashed_process(const crash::RestartNotice &) {}

// Starts the restart, this executable with its own arguments, the cleaned environment, an empty signal mask, every
// signal at its default action and only the standard descriptors; returns its PID as the process handle
crash::os::ProcessHandle start_restart(const std::vector<std::string> &arguments)
{
    // argv[0] is the resolved executable, as the application's own relaunch passes it
    char exe[PATH_MAX];
    const ssize_t length = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    const std::string argv0 = length > 0 ? std::string(exe, size_t(length)) : std::string("/proc/self/exe");
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 2);
    argv.push_back(const_cast<char *>(argv0.c_str()));
    for (const std::string &arg : arguments)
        argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
#ifdef PREFLIGHT_TEST_HOOKS
    std::vector<char *> environment = environment_without_test_variables();
    char *const *envp = environment.data();
#else
    char *const *envp = environ; // this process's own environment
#endif

    SpawnSetup setup;
    const char *step = "posix_spawnattr_init";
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
        rc = ::posix_spawnattr_setflags(&setup.attr, short(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF));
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
    pid_t child = 0;
    if (rc == 0)
    {
        step = "posix_spawn";
        rc = ::posix_spawn(&child, "/proc/self/exe", &setup.actions, &setup.attr, argv.data(), envp);
    }
    if (rc != 0 || child <= 0)
    {
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: the restart did not start, " << step << " failed, error " << rc
                                 << " (" << std::strerror(rc) << ")";
        return nullptr;
    }
    return reinterpret_cast<crash::os::ProcessHandle>(static_cast<intptr_t>(child));
}

// The clipboard gets exactly `text`, and keeps it after this process exits where a clipboard manager stores it
void copy_to_clipboard(wxWindow *, const std::string &text)
{
    if (!wxTheClipboard->Open())
        return;
    wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text.data(), text.size())));
    wxTheClipboard->Flush();
    wxTheClipboard->Close();
}

// The file manager opens the folder that holds the file, or the folder itself; it has no portable way to select a
// file, and the notice prints the full path
void reveal_in_file_manager(const std::string &path)
{
    const fs::path target(path);
    boost::system::error_code ec;
    desktop_open_folder(fs::is_directory(target, ec) ? target : target.parent_path());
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

void os::watch_display_loss()
{
    if (s_previous_io_error != nullptr)
        return; // chained already
    GdkDisplay *display = gdk_display_get_default();
    if (display == nullptr || !GDK_IS_X11_DISPLAY(display))
    {
        DBG_COUNT_LOAD("CRASH_DISPLAY_LOSS_NOT_HOOKED");
        return;
    }
    s_previous_io_error = XSetIOErrorHandler(on_display_lost);
}

} // namespace CrashRecovery
} // namespace DSKY

#endif // __linux__ && PREFLIGHT_CRASH_REPORT
