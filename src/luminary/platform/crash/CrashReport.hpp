///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// preFlight crash report: a build with PREFLIGHT_CRASH_REPORT (Windows) writes a short text report (and on Windows
// the restarted instance, or for a GUI fault with a damaged heap a dump-only helper, a small dump) describing where
// it faulted and what the slicer and the user were doing. Without it every entry point here is an inline no-op, so
// the shared call sites (the activity scopes, the breadcrumb notes, the taint gates) build unchanged and nothing is
// captured; the two filters then hand every fault to their caller's own handler.
//
// The whole crash path touches only static memory prepared at install(): it takes no lock,
// allocates nothing, calls no printf-family function, no CreateFileW and no loader function (the module
// table it names modules from is refreshed off the crash path), and runs every stage under its own
// stage guard (__try on Windows). Once the report is on disk, a GUI fault with a damaged heap starts the dump-only
// helper with CreateProcessW, which uses the system's process heap and never the allocator's. The two filters below
// are written for the slicing thread's __except expressions and the CGAL boolean guard; the application calls
// install(), the note functions, the scopes and the taint and recovery queries against the names here.

#include <cstdint>
#include <cstdlib> // std::abort in the terminate_now stub
#include <string>
#include <string_view>
#include <typeinfo> // typeid at the catch sites that hand a caught exception's type name to the report
#include <vector>

// EXCEPTION_POINTERS without pulling <windows.h> into every includer: the real tag name, so a caller
// that already has <windows.h> passes its EXCEPTION_POINTERS* unchanged.
struct _EXCEPTION_POINTERS;

namespace Luminary::crash
{

enum class ProcessKind : uint8_t
{
    Gui,
    Console,
    Viewer,
};

// What mark_ended_by_request() and mark_display_lost() did with the pending file
enum class EndMark : uint8_t
{
    Marked,       // the file carries the mark
    NotEnabled,   // the crash report is switched off
    NoMarker,     // no pending file is open (a debugger, or the open failed)
    OtherProcess, // called in a child forked from the process that owns the file
    FaultPending, // a fault is being captured or its report is in the file: left as it is
    Exiting,      // a clean exit marked the file already
};

struct InstallParams
{
    ProcessKind kind = ProcessKind::Gui;
    std::string data_dir;                  // <datadir>, where the pending file lives
    std::string exe_dir;                   // the folder holding the executable (portable install)
    bool started_by_crash_restart = false; // started by a crash restart: it does not restart again right away
};

// The untranslated user-action ids noted at the workflow call sites, before take_snapshot's
// suppression check. Never a display name, so the ring carries no object or file name and no locale.
enum class Action : uint16_t
{
    Paste,
    Copy,
    Mirror,
    Move,
    Rotate,
    Scale,
    Delete,
    AddPart,
    LoadProject,
    Split,
    Cut,
    Arrange,
    Undo,
    Redo,
    EditOther,
    PrintApply,
    SliceStart,
    Cancel,
};

// Where the edited setting was set, as the scope code of a setting edit's payload. None (0) marks a payload that is
// not a setting edit's.
enum class SettingScope : uint8_t
{
    None = 0,
    Print = 1,
    Filament = 2,
    Printer = 3,
    Object = 4,
    Part = 5,
    Modifier = 6,
    LayerRange = 7,
};

// A setting edit noted as EditOther stores no key, name, path or value, only numbers in its payload: the edited
// setting's place among the print configuration's definitions in key order (the order the console's
// --dump-config-defs prints them), the scope, a 16-bit hash of every definition's key in that order, and how many
// settings the edit changed. When it changed several, the place is that of the first in key order. The hash lets the
// triage name a setting only with a console whose definitions are the same. Bits 0 to 15 are the place, 16 to 23 the
// scope, 24 to 39 the hash and 40 to 55 the count, and the rest are 0.
struct SettingEdit
{
    uint16_t ordinal = 0;
    SettingScope scope = SettingScope::None;
    uint16_t keys_hash = 0;
    uint16_t count = 0;
};

constexpr int64_t encode_setting_edit(const SettingEdit &edit) noexcept
{
    return int64_t(uint64_t(edit.ordinal) | (uint64_t(uint8_t(edit.scope)) << 16) | (uint64_t(edit.keys_hash) << 24) |
                   (uint64_t(edit.count) << 40));
}

// False when `a` is not a setting edit's payload: a known scope and a count of at least 1 are required, and the bits
// above the count must be 0, so the plain EditOther's 0 and every other action's payload decode to nothing.
constexpr bool decode_setting_edit(int64_t a, SettingEdit &edit) noexcept
{
    const uint64_t v = uint64_t(a);
    const uint8_t scope = uint8_t(v >> 16);
    const uint16_t count = uint16_t(v >> 40);
    if ((v >> 56) != 0 || scope == 0 || scope > uint8_t(SettingScope::LayerRange) || count == 0)
        return false;
    edit.ordinal = uint16_t(v);
    edit.scope = SettingScope(scope);
    edit.keys_hash = uint16_t(v >> 24);
    edit.count = count;
    return true;
}

// FNV-1a 32 of every key of `definitions` in its order, each followed by a line feed, folded to 16 bits by XOR of its
// halves. `definitions` is a map from key to definition that iterates in key order.
template<class Definitions>
uint16_t setting_keys_hash(const Definitions &definitions) noexcept
{
    uint32_t h = 2166136261u;
    for (const auto &entry : definitions)
    {
        for (const char c : entry.first)
        {
            h ^= uint8_t(c);
            h *= 16777619u;
        }
        h ^= uint8_t('\n');
        h *= 16777619u;
    }
    return uint16_t((h >> 16) ^ (h & 0xFFFFu));
}

// The payload of an edit of `count` settings at `scope` whose first setting is `key`, counted among `definitions`.
// Returns 0 when the key has no definition there, its place does not fit 16 bits, the scope is None or the count is 0.
// A count above 65535 is written as 65535.
template<class Definitions>
int64_t setting_edit_payload(const Definitions &definitions, std::string_view key, SettingScope scope, size_t count)
{
    if (count == 0 || scope == SettingScope::None)
        return 0;
    size_t ordinal = 0;
    for (const auto &entry : definitions)
    {
        if (std::string_view(entry.first) == key)
        {
            if (ordinal > 0xFFFFu)
                return 0;
            return encode_setting_edit(SettingEdit{uint16_t(ordinal), scope, setting_keys_hash(definitions),
                                                   uint16_t(count > 0xFFFFu ? 0xFFFFu : count)});
        }
        ++ordinal;
    }
    return 0;
}

// A crash ID names every file of one crash: 8 characters of Crockford base32 printed XXXX-XXXX, so
// crash-<ID>.txt, .ini and .dmp, crash-<ID>-guard.txt for a guard report (the boolean guard's, or a caught
// C++ exception's), and crash-<ID>-dump.txt for the reason the dump-only helper wrote no dump, which the
// next launch folds into the report and deletes, so a user never sends more than .txt, .ini and .dmp. On macOS the
// system's own report is copied in as crash-<ID>.ips, and crash-<ID>.ips-pending records that it is still owed.
inline constexpr char kCrashIdAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

inline bool is_crash_id(std::string_view id)
{
    if (id.size() != 9 || id[4] != '-')
        return false;
    for (size_t i = 0; i < id.size(); ++i)
    {
        if (i == 4)
            continue;
        if (std::string_view(kCrashIdAlphabet).find(id[i]) == std::string_view::npos)
            return false;
    }
    return true;
}

// crash-<ID>, or crash-<ID>-guard for a guard report: the base name without the extension.
inline std::string crash_file_base(std::string_view crash_id, bool guard = false)
{
    std::string base = "crash-";
    base.append(crash_id);
    if (guard)
        base += "-guard";
    return base;
}

// A pending report found at a later launch (dead processes only).
struct PendingCrash
{
    std::string crash_id;   // from the pending file's header once a report was written; empty when unknown
    std::string path;       // the pending-<pid>-<start>.crash file
    uint32_t pid = 0;       // the process that wrote it
    int64_t start_time = 0; // its creation time (FILETIME as int64), to match the event log
    ProcessKind kind = ProcessKind::Gui;
    bool has_report = false; // a report was written, versus a bare session marker
    bool is_reboot = false;  // the marker predates the last Windows boot: not a crash
    // Its process started before the logon of this process's session (Windows only), so a shutdown or a sign-out
    // ended that session. Read only for a marker with nothing recorded for it, so a recorded crash is still shown.
    bool before_logon = false;
    int64_t write_time = 0; // the file's last write (FILETIME as int64): about the report's time, when it holds one
    bool drawing = false;   // the report says a frame of the 3D view was being drawn at the fault
    bool foreign_thread = false; // the report says the fault was on a thread preFlight did not register
};

// Returns true when the launch notice of a process of kind `shown_by` must leave a pending crash of kind `crashed`
// alone, without showing, moving or marking it. That is the case while the crashed process belongs to the other
// application and still owes its graphics question, which `render_marker` says by its render marker existing: that
// application's next start asks the question from the report and shows the notice after it. Every other crash is
// shown by whichever application starts next.
constexpr bool leave_for_graphics_question(ProcessKind shown_by, ProcessKind crashed, bool render_marker) noexcept
{
    return render_marker && crashed != shown_by && crashed != ProcessKind::Console;
}

// What the restarted instance needs from the crashed process. One tab-free key-value file in
// <datadir>, written by the parent, validated by the child before it acts.
struct RestartNotice
{
    std::string crash_id;      // the crash's ID (XXXX-XXXX), or empty
    std::string crash_txt;     // the report file in the crash folder
    std::string crash_ini;     // the settings file, or empty
    std::string crash_dmp;     // the dump path the child will write, or empty
    std::string crash_ips;     // the system's report the restart copied in, or empty; macOS
    std::string crash_folder;  // the folder holding them (a directory)
    std::string recovery_copy; // the .3mf recovery copy, or empty
    uint64_t object_count = 0; // counts the child compares after loading the copy
    uint64_t volume_count = 0;
    uint64_t triangle_count = 0; // information only: loading a 3MF may repair a mesh
    uint64_t instance_count = 0;
    uint32_t old_pid = 0;            // the crashed process, for the out-of-process dump
    int64_t old_start_time = 0;      // its creation time, so a reused PID is not dumped
    uint64_t old_start_ticks = 0;    // its start in the platform's exact units; 0 when the platform has none
    uint32_t fault_tid = 0;          // the faulting thread, for the dump
    uint64_t exception_pointers = 0; // address of the static EXCEPTION_POINTERS in the old process
    uint32_t signature = 0;          // the crash signature
    ProcessKind kind = ProcessKind::Gui;
    std::string original_project; // the project the copy was made from, or empty when never saved
    std::string calibration;      // the title of the calibration test that was open, or empty
    std::string upload_file;      // an upload the crash cut off: its file on the printer, or empty
    std::string upload_printer;   // and the printer it was going to
};

// What the GUI needs to drive recovery after a taint. The exception_pointers address names a static
// EXCEPTION_POINTERS in this process that points at the captured record and context, so the
// out-of-process dump can be written with ClientPointers.
struct RecoveryInfo
{
    std::string crash_id;     // the crash's ID, XXXX-XXXX
    std::string crash_base;   // crash-<ID>, without extension
    std::string pending_path; // the pending file the report was written into
    std::string report_text;  // the report, already captured, for Copy report and the .txt
    uint32_t fault_tid = 0;
    uint64_t exception_pointers = 0; // &a static EXCEPTION_POINTERS in this process
    uint32_t signature = 0;
    uint32_t pid = 0; // this process, and its creation time, for the restart notice
    int64_t start_time = 0;
    std::string settings_text;       // the settings of the slice that faulted, empty when none was complete
    int64_t settings_slice_time = 0; // that slice's start (seconds since the epoch)
};

#if defined(PREFLIGHT_CRASH_REPORT)

// --- lifecycle -------------------------------------------------------------------------------------

// Creates the data directory if missing, pre-opens <datadir>\pending-<pid>-<start>.crash with its header,
// prepares every static buffer and path, records preFlight's own module identity, fills the module
// table, and installs the top-level filter, the SIGABRT handler, the purecall and invalid-parameter
// handlers, the vectored handler for 0xC0000374, and the stack guarantee for the calling thread. No-op when
// PREFLIGHT_NO_CRASH_REPORT=1. A process started under a debugger opens no pending file, so stopping the
// debugger leaves no marker for the next launch to show as a crash; the handlers are installed all the same.
void install(const InstallParams &params);
// Marks the pending file "exiting" at a clean exit and keeps it open, so a fault later in the teardown still
// writes its report into it; the next launch of the same kind deletes an "exiting" file that holds no report. A
// tainted process, or one that has written a report, keeps its file as it is. A second call does nothing.
void clean_exit();
// Undoes the last clean_exit() that marked the file, for a session that goes on after all (a process image
// replacement that failed): the file reads open again, the phase returns to the one clean_exit() replaced unless it
// has been set since, and the next clean_exit() acts again. A state a fault's report wrote meanwhile is kept. Does
// nothing when clean_exit() marked nothing, or after a first call.
void cancel_clean_exit();

// A signal that asks the process to end is being handled. Marks the pending file "ended by request", so the next
// launch of the same kind deletes it without a notice and counts it. A file a fault or a clean exit owns is left as
// it is. Reads atomics and makes one positioned write on the open file, so it is safe in a signal handler on any
// thread.
EndMark mark_ended_by_request() noexcept;

// The process is about to end because its connection to the display broke. Marks the pending file "display lost",
// which the next launch deletes without a notice and counts apart. The refusals and the safety of
// mark_ended_by_request().
EndMark mark_display_lost() noexcept;

// Re-asserts the top-level filter (a later DLL can replace it); counts a replacement. Also refreshes the
// module table, on the healthy thread that starts a slice.
void reassert_filter();
// The header's phase reads "startup" until this is called: the console once it starts its work, the
// GUI once its event loop runs. Also refreshes the module table with the modules start-up loaded.
void set_phase_running();

// --- breadcrumbs -----------------------------------------------------------------------------------

// The 32-entry user-action ring, never written by the slicer. Lock-free, per-entry seqlock, QPC tick. `a` is the bed
// for PrintApply and SliceStart, and for EditOther 0 or a setting edit's payload (encode_setting_edit).
void note_action(Action action, int64_t a = 0);
// The 128-entry pipeline ring, written only on a real step transition. `what_literal` must be a
// string literal in this module's image; it is printed only when the pointer lies inside it.
void note_pipeline(const char *what_literal, int bed, uint64_t object_id, int64_t a = 0);

// --- activity --------------------------------------------------------------------------------------

// RAII scope on the calling thread's activity slot. Up to 4 nested entries are kept innermost-first;
// a deeper push only bumps the depth counter. The slot is claimed on first use through a
// constant-initialised thread_local pointer and released on thread exit.
class Scope
{
public:
    Scope(const char *what_literal, int bed, uint64_t object_id) noexcept;
    ~Scope() noexcept;
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

private:
    bool m_pushed = false;
};

// Copies the name into the calling thread's slot (claiming one if needed).
void set_thread_name(const char *name);
// SetThreadStackGuarantee(64 KB) on the calling thread, so the capture has room after a stack overflow.
void set_stack_guarantee();

// --- drawing ---------------------------------------------------------------------------------------

// RAII mark on a frame of the 3D view, from its GL setup to the swap. A fault while one is open, on the UI thread or
// on a thread preFlight did not create (a driver's), writes the report's "drawing" line, which the next launch reads
// (PendingCrash::drawing). Nested frames are counted. One atomic increment and one decrement, no allocation.
class DrawingScope
{
public:
    DrawingScope() noexcept;
    ~DrawingScope() noexcept;
    DrawingScope(const DrawingScope &) = delete;
    DrawingScope &operator=(const DrawingScope &) = delete;
};

// --- settings --------------------------------------------------------------------------------------

// Double-buffered full config text, taken at each Print::process start (the slicing thread is healthy
// then) and scrubbed with scrub_settings before it is kept. The crash path writes only a complete buffer. A config
// that does not fit the buffer is counted and reported, never truncated silently.
void publish_settings(std::string_view ini_text, int64_t slice_time);
// The "key = value" lines of a config text as the crash report's .ini keeps them, in their order: a line whose key
// starts with print_host or printhost_, and the three notes lines, are dropped, a post_process with a value is
// written as removed, and each directory path in a line is reduced to its last component. The text is the config encoder's, which writes a backslash as two, a line break as \n or \r and a
// quote inside a quoted list item as \"; a lone backslash before any other character stands for itself. A
// directory path starts at a drive root (a letter not preceded by a letter or a digit, so a URL's scheme is none, a
// colon and a backslash or slash), a UNC root (two backslashes followed by neither a backslash nor a space) or a
// slash followed by Users, home, tmp, var, mnt, opt, private, media, run/media or Volumes and another slash. It
// runs to the end of the line, a quote, a semicolon, a control character, an escaped line break
// or quote, or a space before the next root; every backslash and slash in it is a separator, and the text after the
// last one is kept. Every other line is returned unchanged.
std::string scrub_settings(std::string_view ini_text);

// --- filters ---------------------------------------------------------------------------------------

// For the slicing thread's __except expressions. Before install() or under a debugger returns
// EXCEPTION_CONTINUE_SEARCH.
// Otherwise it runs the owner protocol, captures, writes the report into the pending file, then either
// waits for GUI recovery (when recovery is available) or terminates at once (a GUI fault with a damaged heap
// after the dump-only helper wrote its dump). It never returns EXCEPTION_EXECUTE_HANDLER for a hardware fault.
long slicing_filter(struct _EXCEPTION_POINTERS *info);
// For the CGAL boolean guard: writes a flagged report through the owner protocol (none before install()) and returns
// EXCEPTION_EXECUTE_HANDLER, never waits or terminates.
long guard_filter(struct _EXCEPTION_POINTERS *info);

// --- caught C++ exceptions -------------------------------------------------------------------------

// Both run inside a catch block, with the caught exception's type name (typeid(e).name(), or "unknown") and its
// what() text (or ""). The report's code is 0xE06D7363 and its stack starts at the catch site; the what text is
// copied without paths or file names.
//
// For the UI thread's main-loop catch: writes the report into the pending file and ends the process at once, so the
// next launch shows the crash notice. Returns false without acting when the report is switched off or not
// installed, no pending file is open, a debugger is present, or the capture declines (a re-entry); the caller's own
// handling then runs. Never returns otherwise.
bool report_cpp_exception_and_end(const char *type, const char *what) noexcept;
// For a catch-all that goes on after an exception of a type preFlight does not throw itself (the slicing thread's,
// the console's): the CGAL guard's path (no taint, no wait, no end), then the report is written into the crash
// folder as crash-<ID>-guard.txt before it returns. Counted by CRASH_CPP_EXCEPTION_GUARD.
void report_cpp_exception_guarded(const char *type, const char *what) noexcept;

// --- taint and recovery ----------------------------------------------------------------------------

bool tainted();
bool report_written(); // the faulting thread's report is on disk
void set_recovery_available(bool available);
bool take_recovery(RecoveryInfo &out); // true once after a taint
void mark_copied();                    // the report has been copied into the crash folder
[[noreturn]] void terminate_now(unsigned code);
// The owner of the fault has written its report and waits for the GUI's recovery. False while the report is
// still being written, and for a fault that ends the process at once.
bool recovery_requested();
// Called from the UI while it defers the recovery (waiting for the top-level event loop): each call extends
// the parked owner's 60 s watchdog from now, to no more than 180 s from the fault.
void recovery_heartbeat();
// Called by the UI once take_recovery() succeeded and the recovery runs: from then on the parked owner's watchdog
// is a flat deadline kRecoveryCapSeconds (180 s) from this call, and the rolling 60 s rule and the 180 s deferral
// cap no longer apply. The UI ends the process itself when the recovery ends, so the deadline covers only a
// recovery step that blocks.
void recovery_started();
// The header's phase reads "shutdown" from here on.
void set_phase_shutdown();
// The faulting thread has started the dump-only helper (a GUI fault whose recovery would need the damaged heap)
// and waits for it: the helper writes the dump and ends the process, or the faulting thread ends it within 65 s.
bool dump_helper_running();
// After the CGAL boolean guard recovered, on the guard's thread (and inside report_cpp_exception_guarded): writes
// the report the guard path captured into the crash folder as a flagged file of its own with ordinary I/O, and
// returns the pending file to its bare header, so no later launch takes the handled fault for a crash. A copy or
// write that fails, an allocation included, is counted (CRASH_GUARD_WRITE_FAILED) and never thrown.
void flush_guard_report();
// Writes the recovered fault's report (.txt) and its settings (.ini, when captured, headed with the slice's
// time) into the crash folder, creating it, then prunes the folder. False when the report was not written;
// a path is empty when its file was not written.
bool write_crash_files(const RecoveryInfo &info, std::string &txt_path, std::string &ini_path);
// <datadir>\restart-<pid>.notice, the restart notice of the process `pid`.
std::string restart_notice_path(uint32_t pid);
// The process `pid` is alive and was created at `start_time`, so a reused PID never matches. A non-zero
// `start_ticks` (the start in the platform's exact units) is compared too, where the platform has them.
bool is_same_process(uint32_t pid, int64_t start_time, uint64_t start_ticks = 0);
// Ends the crashed process, only when it is the one created at `start_time` (and `start_ticks`, when non-zero),
// and waits up to 5 s for it. True when it has ended or was gone already.
bool end_crashed_process(uint32_t pid, int64_t start_time, uint64_t start_ticks = 0);

// --- folders and files -----------------------------------------------------------------------------

// `crashdump` beside the executable when it was writable at install, else <datadir>\crashdump.
std::string crash_folder(bool create);
// `recovery` with the same place rule; created with an access list granting only the current user.
std::string recovery_folder(bool create);

// Dead processes only; applies the reboot rule. The GUI collects GUI markers, never console ones. A report whose
// notice was shown while the crash folder could not take it is not returned again: it is moved into the crash folder
// now, or deleted once it has waited 7 days (CRASH_PENDING_REPORT_EXPIRED).
std::vector<PendingCrash> collect_pending(ProcessKind kind);
// After the notice: deletes the pending file of a bare marker or of a report moved into the crash folder. A GUI or
// viewer report not yet moved keeps its file, marked shown; a console report keeps its file as it is.
void mark_seen(const PendingCrash &pending);
// Moves a pending report into the crash folder as its .txt (and splits out the trailing .ini), and
// marks the pending file handled. Returns the crash base name crash-<ID>, or empty on failure. A marker with no
// report moves nothing and returns empty; where the system writes its own crash report it is left owing that report
// (write_marker_system_report_debt).
std::string move_pending_to_crash_folder(const PendingCrash &pending);
// The Application Error event (1000) whose process id and creation time are `pid` and `start_time`, as
// "name: value" lines without the directory paths; false when Windows recorded none for that process.
bool read_application_error_values(uint32_t pid, int64_t start_time, std::string &values);
// Writes what Windows recorded for a pending crash that has no report as that crash's .txt in the crash
// folder, under the pending crash's ID or a new one. Returns the crash base name crash-<ID>, or empty on
// failure.
std::string write_event_report(const PendingCrash &pending, const std::string &values);

// Where the system writes its own report of a crash (os::system_report_available(), macOS), the crash folder owes a
// copy of it: crash-<ID>.ips-pending beside the crash's report `txt_path` (crash-<ID>.txt) records the crashed
// process `pid`, its creation time `start` (FILETIME as int64) and `fault_unix`, a time at or before its death in
// seconds since 1970. False when nothing was written: the platform has no such report, `txt_path` names no crash's
// report, or the write failed (counted).
bool write_system_report_debt(const std::string &txt_path, uint32_t pid, int64_t start, int64_t fault_unix);
// A dead process's session marker with no report, where the system writes its own crash report: a fault the handler
// did not report (on a thread preFlight did not create) still ended the process by its signal, so the crash folder
// owes the system's report of that end, under the marker's crash ID or, without one, an ID made from the marker's
// pid and start, the same at every sweep; one the system has written already is copied in now. Returns the crash
// base name crash-<ID>, or empty when nothing is owed: the platform has no such report, the marker holds a report or
// predates the last boot, or the write failed.
std::string write_marker_system_report_debt(const PendingCrash &pending);
// Looks for the system's report of every crash `crash_folder` owes one: a report found is copied in as
// crash-<ID>.ips and its debt deleted; a debt that has waited 7 days is deleted and counted. Returns the number of
// reports copied, 0 at once where the platform has no such report. collect_pending() runs it at every launch.
size_t collect_system_reports(const std::string &crash_folder);

bool write_restart_notice(const std::string &path, const RestartNotice &notice);
bool read_restart_notice(const std::string &path, RestartNotice &notice, std::string &error);

// The out-of-process dump, written by the restarted instance or the dump-only helper (MiniDumpWriteDump,
// ClientPointers TRUE, dbghelp loaded from System32). `error` carries a reason on failure. When `expected_start`
// is non-zero, the opened process must have that creation time, so a reused PID is never dumped. With
// `referenced_memory` the dump also holds the memory the threads' stacks point at
// (MiniDumpWithIndirectlyReferencedMemory), so a damaged allocator block and its neighbours are in the file.
bool write_dump_of_process(uint32_t pid, uint32_t tid, uint64_t exception_pointers_address, const std::string &dmp_path,
                           std::string &error, int64_t expected_start = 0, bool referenced_memory = false);

#if defined(PREFLIGHT_TEST_HOOKS)
// Reads PREFLIGHT_CRASH_TEST=<kind>@<point> once; when `point` matches, triggers the kind from a
// noinline function with a volatile target. See the kinds below.
void crash_test_point(const char *point);
// Makes the static object behind the point static_dtor, whose destructor calls crash_test_point("static_dtor"). It is
// destroyed with the program's other static objects, after main has returned and after the main thread's
// thread_local objects, so its fault comes after the clean exit. Called once, at start-up.
void arm_static_destructor_test_point();
#endif

#else // !PREFLIGHT_CRASH_REPORT: inline no-op stubs so the shared call sites build unchanged.

inline void install(const InstallParams &) {}
inline void clean_exit() {}
inline void cancel_clean_exit() {}
inline EndMark mark_ended_by_request() noexcept
{
    return EndMark::NotEnabled;
}
inline EndMark mark_display_lost() noexcept
{
    return EndMark::NotEnabled;
}
inline void reassert_filter() {}
inline void set_phase_running() {}
inline void note_action(Action, int64_t = 0) {}
inline void note_pipeline(const char *, int, uint64_t, int64_t = 0) {}
class Scope
{
public:
    Scope(const char *, int, uint64_t) noexcept {}
    ~Scope() noexcept {}
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};
inline void set_thread_name(const char *) {}
inline void set_stack_guarantee() {}
class DrawingScope
{
public:
    DrawingScope() noexcept {}
    ~DrawingScope() noexcept {}
    DrawingScope(const DrawingScope &) = delete;
    DrawingScope &operator=(const DrawingScope &) = delete;
};
inline void publish_settings(std::string_view, int64_t) {}
inline std::string scrub_settings(std::string_view)
{
    return {};
}
// Both filters return EXCEPTION_EXECUTE_HANDLER (1): the caller's __except takes the fault, so the slice ends with its
// HardCrash error and the CGAL guard recovers.
inline long slicing_filter(struct _EXCEPTION_POINTERS *)
{
    return 1;
}
inline long guard_filter(struct _EXCEPTION_POINTERS *)
{
    return 1;
}
inline bool report_cpp_exception_and_end(const char *, const char *) noexcept
{
    return false;
}
inline void report_cpp_exception_guarded(const char *, const char *) noexcept {}
inline bool tainted()
{
    return false;
}
inline bool report_written()
{
    return false;
}
inline void set_recovery_available(bool) {}
inline bool take_recovery(RecoveryInfo &)
{
    return false;
}
inline void mark_copied() {}
[[noreturn]] inline void terminate_now(unsigned)
{
    std::abort();
}
inline bool recovery_requested()
{
    return false;
}
inline void recovery_heartbeat() {}
inline void recovery_started() {}
inline void set_phase_shutdown() {}
inline bool dump_helper_running()
{
    return false;
}
inline void flush_guard_report() {}
inline bool write_crash_files(const RecoveryInfo &, std::string &, std::string &)
{
    return false;
}
inline std::string restart_notice_path(uint32_t)
{
    return {};
}
inline bool is_same_process(uint32_t, int64_t, uint64_t = 0)
{
    return false;
}
inline bool end_crashed_process(uint32_t, int64_t, uint64_t = 0)
{
    return false;
}
inline std::string crash_folder(bool)
{
    return {};
}
inline std::string recovery_folder(bool)
{
    return {};
}
inline std::vector<PendingCrash> collect_pending(ProcessKind)
{
    return {};
}
inline void mark_seen(const PendingCrash &) {}
inline std::string move_pending_to_crash_folder(const PendingCrash &)
{
    return {};
}
inline bool read_application_error_values(uint32_t, int64_t, std::string &)
{
    return false;
}
inline std::string write_event_report(const PendingCrash &, const std::string &)
{
    return {};
}
inline bool write_system_report_debt(const std::string &, uint32_t, int64_t, int64_t)
{
    return false;
}
inline std::string write_marker_system_report_debt(const PendingCrash &)
{
    return {};
}
inline size_t collect_system_reports(const std::string &)
{
    return 0;
}
inline bool write_restart_notice(const std::string &, const RestartNotice &)
{
    return false;
}
inline bool read_restart_notice(const std::string &, RestartNotice &, std::string &)
{
    return false;
}
inline bool write_dump_of_process(uint32_t, uint32_t, uint64_t, const std::string &, std::string &, int64_t = 0,
                                  bool = false)
{
    return false;
}

#endif // PREFLIGHT_CRASH_REPORT

// Nest a named activity scope around a block, tagged with its bed and object id.
#define CRASH_SCOPE_CAT2(a, b) a##b
#define CRASH_SCOPE_CAT(a, b) CRASH_SCOPE_CAT2(a, b)
#if defined(PREFLIGHT_CRASH_REPORT)
#define CRASH_SCOPE(what_literal, bed, object_id) \
    ::Luminary::crash::Scope CRASH_SCOPE_CAT(crash_scope_, __LINE__)((what_literal), (bed), (object_id))
#else
#define CRASH_SCOPE(what_literal, bed, object_id) ((void) 0)
#endif

} // namespace Luminary::crash

// The restart-notice serialization is platform-neutral text, so it is testable without files and
// without the platform's headers. The file wrappers above call these.
#if defined(PREFLIGHT_CRASH_REPORT)
namespace Luminary::crash::detail
{
void serialize_restart_notice(const RestartNotice &notice, std::string &out);
bool parse_restart_notice(std::string_view text, RestartNotice &notice, std::string &error);
// The place rule for crash_folder / recovery_folder, with the writability test injected so it is
// testable without touching the file system. `probe_writable(dir)` says whether a subfolder may be
// created under dir.
std::string choose_folder(const std::string &exe_dir, const std::string &data_dir, const char *sub,
                          bool (*probe_writable)(const std::string &));
// Whether the recovery copy `name` (UTF-8, "<stem> (recovered YYYY-MM-DD HH-MM-SS).3mf" with the time in local time),
// last written at `write_time` (FILETIME units), may be deleted to keep the newest copies. A copy last written more
// than four minutes after the time in its name was saved into after the recovery wrote it, so it holds the user's
// work and is never deleted; neither is a name whose time cannot be read.
bool recovery_copy_prunable(std::string_view name, int64_t write_time);
// An Application Error event rendered as XML (UTF-8): true when its process id and creation time are `pid`
// and `start_time`; `values` then holds its fields as "name: value" lines, without the directory paths.
// Named fields and the older positional form are both read.
bool match_application_error_xml(std::string_view xml, uint32_t pid, int64_t start_time, std::string &values);
} // namespace Luminary::crash::detail
#endif
