///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The pending-file protocol and folder roots, shared between the install step (which pre-opens the
// pending file and, on the crash path, writes the report into it) and the file side (which reads
// pending files at a later launch and moves them into the crash folder). The same on every platform:
// the file calls go through os::.

#include <cstddef>
#include <cstdint>
#include <string>

#include "CrashOs.hpp"
#include "CrashReport.hpp"

namespace Luminary::crash::detail
{

// Fixed on-disk state marker, at a known offset so it is rewritten in place with one byte.
constexpr size_t kStateOffset = 8; // after the 8-byte magic
// The crash ID field of the header line "id=XXXX-XXXX", right after the state line, so it is written in
// place once a report is; "---------" until then.
constexpr size_t kIdOffset = 13; // "PFCRASH1" + state + "\nid="
constexpr const char *kIdPlaceholder = "---------";
constexpr char kStateOpen = 'o';    // header only, no report yet (a session marker)
constexpr char kStateReport = 'r';  // the report has been written
constexpr char kStateCopied = 'c';  // copied into the crash folder
constexpr char kStateSeen = 's';    // the notice has been shown
constexpr char kStateExiting = 'x'; // a clean exit began; a shutdown fault may still write a report
// The notice has been shown, the report not yet moved into the crash folder
constexpr char kStateShownUnmoved = 'u';
// The process was ended by a signal that asks it to end
constexpr char kStateEndedByRequest = 'q';
// The process ended because its connection to the display broke
constexpr char kStateDisplayLost = 'd';

// A report shown but never moved into the crash folder is given up once its pending file has waited this long
// (FILETIME units)
constexpr int64_t kShownReportMaxAge = int64_t(7) * 24 * 3600 * 10000000;

// `dir` and `leaf` with the platform's separator between them, none added when `dir` already ends with a separator,
// and `leaf` alone when `dir` is empty.
std::string join(const std::string &dir, const std::string &leaf) noexcept;

// Records the roots crash_folder() and recovery_folder() choose between, and reads them back. Whether the executable's
// folder is writable is probed here, once, and both folders keep that answer for the process.
void set_folder_roots(const std::string &exe_dir, const std::string &data_dir);
const std::string &exe_dir_root();
const std::string &data_dir_root();

// Pre-opens <data_dir>\pending-<pid>-<start>.crash with its header (magic, state 'o', the ID placeholder, kind,
// pid, start time), creating the data directory if missing. Returns the file (kept open for the
// process's life) and the path, or os::invalid_file() on failure. The file is shared for reading so
// a later launch can read a live or dead process's file.
os::FileHandle open_pending_file(ProcessKind kind, const std::string &data_dir, int64_t start_time, uint32_t pid,
                                 std::string &path_out) noexcept;

// On the crash path: writes the crash ID into the header, then the report (and, if any, the settings
// .ini after an ---INI--- marker) into the pre-opened file, then flips the state to 'r'.
// Allocation-free: it only calls the os:: pending-file writes on `handle` with the caller's static
// buffers.
bool write_report_to_pending(os::FileHandle handle, const char *crash_id, const char *report, size_t report_len,
                             const char *ini, size_t ini_len) noexcept;

// Rewrites the one-byte state marker in place.
void set_pending_state(os::FileHandle handle, char state) noexcept;

// Cuts the pending file back to its header (everything from the report marker on is removed), sets the
// state to 'o' and the ID back to its placeholder, so the file reads as a bare session marker again. False
// when the file is not open or holds no report marker in its first bytes.
bool reset_pending_to_header(os::FileHandle handle) noexcept;

// Writes <crash folder>\<base><ext> with ordinary I/O, creating the folder, then prunes the folder.
// Returns the file's path, or empty on failure. Not for the crash path.
std::string write_crash_text(const std::string &base, const char *ext, const std::string &text);

// The crash sets the crash folder keeps, and apart from them the guard reports (crash-<ID>-guard.txt, a fault the
// process caught and survived), so a run of guard reports never evicts a real crash's files
constexpr size_t kCrashSetsKept = 20;
constexpr size_t kGuardReportsKept = 10;

// Keeps the newest `keep_sets` crash sets and the newest `keep_guard_reports` guard reports in the folder and
// deletes every file of the older ones, each count apart. A set is all files named crash-<ID> followed by '.' or
// '-', a guard report's files (crash-<ID>-guard.<ext>) a set of their own; a set's age is its newest file's. Files
// whose name carries no crash ID are left alone.
void prune_crash_folder(const std::string &folder, size_t keep_sets = kCrashSetsKept,
                        size_t keep_guard_reports = kGuardReportsKept);

// The current process's own creation time as an int64 FILETIME.
using os::own_start_time;

// The logon time `logon` (os::logon_time()) that the pending collection measures a marker against, or 0 when it says
// nothing: 0 when it was not read, and 0 when it is later than `own_start`, this process's own start (or that start is
// unknown), which a process of that session cannot be; that case is counted (CRASH_LOGON_TIME_AFTER_START).
int64_t trusted_logon_time(int64_t logon, int64_t own_start);

// A new crash ID from a fresh seed, for a crash whose own ID is unknown. Not for the crash path.
std::string new_crash_id();

} // namespace Luminary::crash::detail
