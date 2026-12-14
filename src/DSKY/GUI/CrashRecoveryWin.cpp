///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The Windows half of the GUI's crash recovery, its os:: layer: the dump-only helper (--write-crash-dump), the
// restarted instance's dump of the crashed process, the Win32 half of the top-level check, the restart through
// CreateProcessW with the test hooks' variables taken out of its environment, Explorer, the clipboard, the path
// length limit and the local time.

#include "CrashRecovery.hpp"

#if defined(_WIN32)

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/platform/crash/CrashReport.hpp"

#include <wx/dialog.h>
#include <wx/window.h>
#include <wx/msw/wrapwin.h>

#include <shellapi.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <string>
#include <vector>

namespace DSKY
{
namespace CrashRecovery
{

namespace crash = Luminary::crash;
namespace fs = boost::filesystem;

namespace
{

// --- the dump-only helper ---------------------------------------------------------------------------------

// What a GUI fault whose recovery would need the damaged heap asks of the dump-only helper, from the one value of
// --write-crash-dump: "<pid> <start time> <thread> <exception pointers> <dump path>", the exception pointers in
// hexadecimal and the other numbers in decimal; the path is the rest of the value
struct DumpRequest
{
    uint32_t pid = 0;
    int64_t start_time = 0;
    uint32_t tid = 0;
    uint64_t exception_pointers = 0;
    std::string dmp_path;
};

bool parse_dump_request(const std::string &value, DumpRequest &out, std::string &error)
{
    const char *p = value.c_str();
    uint64_t numbers[4] = {0, 0, 0, 0};
    for (int k = 0; k < 4; ++k)
    {
        const bool hex = k == 3;
        if (!(hex ? std::isxdigit((unsigned char) *p) : std::isdigit((unsigned char) *p)))
        {
            error = "the value does not start with four numbers";
            return false;
        }
        char *end = nullptr;
        errno = 0;
        numbers[k] = std::strtoull(p, &end, hex ? 16 : 10);
        if (errno != 0 || end == p || *end != ' ' || numbers[k] == 0)
        {
            error = "the value does not start with four numbers";
            return false;
        }
        p = end + 1;
    }
    if (numbers[0] > UINT32_MAX || numbers[1] > uint64_t(INT64_MAX) || numbers[2] > UINT32_MAX)
    {
        error = "a number is out of range";
        return false;
    }
    out.pid = uint32_t(numbers[0]);
    out.start_time = int64_t(numbers[1]);
    out.tid = uint32_t(numbers[2]);
    out.exception_pointers = numbers[3];
    out.dmp_path = p;
    // crash-<ID>.dmp in one of the two crash folders, nothing else
    const fs::path dmp(out.dmp_path);
    const std::string name = dmp.filename().string();
    if (name.size() != 19 || !boost::starts_with(name, "crash-") || !boost::ends_with(name, ".dmp") ||
        !crash::is_crash_id(name.substr(6, 9)))
    {
        error = "the dump is not named crash-<ID>.dmp";
        return false;
    }
    if (!is_crash_folder(dmp.parent_path()))
    {
        error = "the dump is not in a crash folder";
        return false;
    }
    return true;
}

// A dump the helper did not write leaves its reason beside the crash's report, as crash-<ID>-dump.txt, which the
// next launch adds to the report as its last line and deletes
void write_dump_reason(const std::string &dmp_path, const std::string &reason)
{
    const std::string path = dmp_path.substr(0, dmp_path.size() - 4) + "-dump.txt";
    boost::nowide::ofstream out(path, std::ios::trunc | std::ios::binary);
    out << "dump: not written: " << reason << '\n';
}

// --- the top-level check ----------------------------------------------------------------------------------

// What the UI thread's visible dialog windows (class #32770) are
struct DialogScan
{
    bool system = false; // one no dialog of the application owns, which runs a loop of its own
    bool modal = false;  // a dialog of the application in its modal loop
    bool shown = false;  // a dialog of the application shown without a modal loop
};

// The application's dialog whose window `hwnd` is, or null. A message box, a task dialog and the common dialogs are
// #32770 windows that no top-level wx window owns: their wx wrappers never create a window of their own.
const wxDialog *application_dialog(HWND hwnd)
{
    for (wxWindow *window : wxTopLevelWindows)
        if (const auto *dialog = dynamic_cast<const wxDialog *>(window);
            dialog != nullptr && static_cast<HWND>(dialog->GetHWND()) == hwnd)
            return dialog;
    return nullptr;
}

// EnumThreadWindows callback: sorts each visible dialog window into `scan`, stopping at the first one that refuses
BOOL CALLBACK scan_dialog(HWND hwnd, LPARAM scan_ptr)
{
    wchar_t cls[16] = {0};
    if (!::IsWindowVisible(hwnd) || !::GetClassNameW(hwnd, cls, 16) || wcscmp(cls, L"#32770") != 0)
        return TRUE;
    DialogScan &scan = *reinterpret_cast<DialogScan *>(scan_ptr);
    const wxDialog *dialog = application_dialog(hwnd);
    if (dialog == nullptr)
        scan.system = true;
    else if (dialog->IsModal())
        scan.modal = true;
    else
    {
        scan.shown = true;
        return TRUE;
    }
    return FALSE;
}

#ifdef PREFLIGHT_TEST_HOOKS
// The test hooks' variables that act on the application (replay edits, press keys, open panels, switch printers,
// fault or fail on purpose, dump and exit). The restarted instance gets none of them, so it replays nothing and arms no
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
    const wchar_t *text;
};
const DroppedVariable DROPPED_TEST_VARIABLES[] = {
    {DroppedVariable::Match::Name, L"PREFLIGHT_CRASH_TEST"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_CRASH_DUMP_FAIL"},
    {DroppedVariable::Match::Suffix, L"_AT_MS"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_OPEN_OVERRIDES"},
    {DroppedVariable::Match::Prefix, L"PREFLIGHT_CYCLE_"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_RENDER_STEPS"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_RENDER_OUT"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_RENDER_FAIL"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_RENDER_CRASH_AFTER_ARM"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_SELECT_PRINTER"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_SET_EXTRUDERS"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_SIDEBAR_TAB"},
    {DroppedVariable::Match::Prefix, L"PREFLIGHT_DUMP_SIDEBAR"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_GUI_PROBE"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_KEY_SCRIPT"},
    {DroppedVariable::Match::Name, L"PREFLIGHT_CAL_SCRIPT"},
};

// `entry` is NAME=value
bool is_dropped_test_variable(const wchar_t *entry)
{
    const wchar_t *eq = wcschr(entry, L'=');
    const std::wstring name(entry, eq != nullptr ? size_t(eq - entry) : wcslen(entry));
    if (_wcsnicmp(name.c_str(), L"PREFLIGHT_", 10) != 0)
        return false;
    for (const DroppedVariable &dropped : DROPPED_TEST_VARIABLES)
    {
        const size_t n = wcslen(dropped.text);
        switch (dropped.match)
        {
        case DroppedVariable::Match::Name:
            if (_wcsicmp(name.c_str(), dropped.text) == 0)
                return true;
            break;
        case DroppedVariable::Match::Prefix:
            if (_wcsnicmp(name.c_str(), dropped.text, n) == 0)
                return true;
            break;
        case DroppedVariable::Match::Suffix:
            if (name.size() >= n && _wcsicmp(name.c_str() + name.size() - n, dropped.text) == 0)
                return true;
            break;
        }
    }
    return false;
}

// The environment of the process that faulted without the test hooks that act on the application
std::wstring environment_without_test_variables()
{
    std::wstring block;
    wchar_t *strings = ::GetEnvironmentStringsW();
    for (const wchar_t *entry = strings; entry != nullptr && *entry != L'\0'; entry += wcslen(entry) + 1)
    {
        if (is_dropped_test_variable(entry))
            continue;
        block += entry;
        block.push_back(L'\0');
    }
    if (strings != nullptr)
        ::FreeEnvironmentStringsW(strings);
    if (block.empty())
        block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}
#endif // PREFLIGHT_TEST_HOOKS

} // namespace

namespace os
{

// The Win32 half of the top-level check: a tracked menu or window move, a captured mouse, or a system dialog (a
// message box, the file dialog), which runs a loop of its own. A dialog of the application shown without a modal
// loop does not hold the recovery back.
bool at_top_level_native(std::string &why)
{
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (::GetGUIThreadInfo(::GetCurrentThreadId(), &info) &&
        (info.flags & (GUI_INMENUMODE | GUI_INMOVESIZE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0)
    {
        why = "a menu or a window move is tracked";
        return false;
    }
    if (::GetCapture() != nullptr)
    {
        why = "the mouse is captured";
        return false;
    }
    // A system dialog (a message box, a task dialog, the common dialogs, one a shell extension or driver opened) runs
    // a loop of its own. Every wxDialog is a #32770 window too: one in its modal loop is refused, one shown without
    // a modal loop runs none and is not waited for.
    DialogScan scan;
    ::EnumThreadWindows(::GetCurrentThreadId(), scan_dialog, reinterpret_cast<LPARAM>(&scan));
    if (scan.system)
    {
        why = "a system dialog is open";
        return false;
    }
    if (scan.modal)
    {
        why = "a modal dialog is open";
        return false;
    }
    if (scan.shown)
        DBG_COUNT_LOAD("CRASH_RECOVERY_DIALOG_OPEN");
    return true;
}

// The dump-only helper's whole run: the crashed process waits with its faulting thread intact while its dump is
// written (with the memory its stacks point at, so a damaged allocator block is in the file), then it is ended.
// Nothing else of the application starts.
void write_dump_only(const std::string &value)
{
    DumpRequest request;
    std::string error;
    if (!parse_dump_request(value, request, error))
    {
        DBG_COUNT_LOAD("CRASH_DUMP_HELPER_ARGS_INVALID");
        BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the request is not acted on: " << error;
        return;
    }
    if (!crash::is_same_process(request.pid, request.start_time))
    {
        DBG_COUNT_LOAD("CRASH_DUMP_NO_PROCESS");
        BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the crashed process has already ended, no dump";
        write_dump_reason(request.dmp_path, "the crashed process had ended before the dump was written");
        return;
    }
    std::string dump_error;
    bool forced_failure = false;
#ifdef PREFLIGHT_TEST_HOOKS
    // PREFLIGHT_CRASH_DUMP_FAIL=1 takes the failed dump's path without writing the dump
    if (const char *fail = std::getenv("PREFLIGHT_CRASH_DUMP_FAIL"); fail != nullptr && std::string(fail) == "1")
    {
        forced_failure = true;
        dump_error = "forced by the test hook";
    }
#endif
    if (forced_failure || !crash::write_dump_of_process(request.pid, request.tid, request.exception_pointers,
                                                        request.dmp_path, dump_error, request.start_time,
                                                        /*referenced_memory*/ true))
    {
        // A failed dump leaves no file the notice could name, only its reason
        DBG_COUNT_LOAD("CRASH_DUMP_FAILED");
        BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the dump was not written: " << dump_error;
        boost::system::error_code ec;
        fs::remove(request.dmp_path, ec);
        write_dump_reason(request.dmp_path, dump_error);
    }
    if (!crash::end_crashed_process(request.pid, request.start_time))
    {
        DBG_COUNT_LOAD("CRASH_OLD_PROCESS_NOT_ENDED");
        BOOST_LOG_TRIVIAL(error) << "Crash dump helper: the crashed process could not be ended";
    }
}

// The restarted instance writes the crashed process's dump into the crash folder, through the static
// EXCEPTION_POINTERS the notice names
void dump_crashed_process(const crash::RestartNotice &notice)
{
    if (!notice.crash_dmp.empty())
    {
        std::string dump_error;
        if (!crash::write_dump_of_process(notice.old_pid, notice.fault_tid, notice.exception_pointers, notice.crash_dmp,
                                          dump_error, notice.old_start_time))
        {
            // A failed dump leaves no file the notice could name
            DBG_COUNT_LOAD("CRASH_DUMP_FAILED");
            BOOST_LOG_TRIVIAL(error) << "Crash restart: the dump was not written: " << dump_error;
            boost::system::error_code ec;
            fs::remove(notice.crash_dmp, ec);
        }
    }
}

// Starts the restart, with its own command line and the cleaned environment; returns its process handle
crash::os::ProcessHandle start_restart(const std::vector<std::string> &arguments)
{
    wchar_t exe[MAX_PATH + 1] = {0};
    if (::GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0)
        return nullptr;
    std::wstring command_line = quote_argument(exe);
    for (const std::string &arg : arguments)
        command_line += L" " + quote_argument(boost::nowide::widen(arg));
#ifdef PREFLIGHT_TEST_HOOKS
    std::wstring environment = environment_without_test_variables();
    wchar_t *environment_block = environment.data();
#else
    wchar_t *environment_block = nullptr; // this process's own environment
#endif
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(exe, command_line.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                          environment_block, nullptr, &startup, &process))
    {
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: the restart did not start, error " << ::GetLastError();
        return nullptr;
    }
    // The new window may come to the front
    ::AllowSetForegroundWindow(process.dwProcessId);
    ::CloseHandle(process.hThread);
    return process.hProcess;
}

// The clipboard gets exactly `text`; wx's text object would turn its line ends into CRLF
void copy_to_clipboard(wxWindow *owner_window, const std::string &text)
{
    const HWND owner = owner_window != nullptr ? static_cast<HWND>(owner_window->GetHWND()) : nullptr;
    const std::wstring wide = boost::nowide::widen(text);
    if (!::OpenClipboard(owner))
        return;
    ::EmptyClipboard();
    if (HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t)); mem != nullptr)
    {
        if (void *dst = ::GlobalLock(mem); dst != nullptr)
        {
            std::memcpy(dst, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
            ::GlobalUnlock(mem);
            if (::SetClipboardData(CF_UNICODETEXT, mem) == nullptr)
                ::GlobalFree(mem);
        }
        else
            ::GlobalFree(mem);
    }
    ::CloseClipboard();
}

// Explorer opens the file's folder with the file selected
void reveal_in_file_manager(const std::string &path)
{
    const std::wstring args = L"/select,\"" + boost::nowide::widen(path) + L"\"";
    ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

// The executable is not long-path aware
bool path_too_long(const std::wstring &path)
{
    return path.size() >= MAX_PATH;
}

void local_time(std::time_t t, std::tm &out)
{
    localtime_s(&out, &t);
}

} // namespace os

} // namespace CrashRecovery
} // namespace DSKY

#endif // _WIN32
