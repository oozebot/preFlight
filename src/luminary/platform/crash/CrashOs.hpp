///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The platform layer under the crash report's core: the file, folder, process and clock calls the core and the
// GUI's recovery make, declared once here and implemented once per platform (CrashOsWin.cpp on Windows). Paths are
// UTF-8. The pending-file writes, reads and cuts run on the crash path, so each platform implements them without
// allocation and without a lock; everything else runs in a healthy process.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Luminary::crash::os
{

// An open file: a HANDLE on Windows, a file descriptor elsewhere, held in a pointer-sized value.
using FileHandle = void *;

// The value of a file that is not open.
inline FileHandle invalid_file() noexcept
{
    return reinterpret_cast<FileHandle>(intptr_t(-1));
}

// The separator a path puts between a folder and a name.
char path_separator() noexcept;

// --- the pending file ------------------------------------------------------------------------------

// Creates `path`, or empties it, for reading and writing; other processes may read it while it is open. Called at
// install, never on the crash path.
FileHandle open_pending(const std::string &path) noexcept;
// Writes `len` bytes at `offset`; the next append still goes to the end. False when not all were written.
bool pwrite_all(FileHandle file, uint64_t offset, const void *data, size_t len) noexcept;
// Writes `len` bytes at the end. False when not all were written.
bool append(FileHandle file, const void *data, size_t len) noexcept;
// Reads up to `cap` bytes from `offset` into `buf`; `got` says how many were read.
bool pread(FileHandle file, uint64_t offset, void *buf, size_t cap, size_t &got) noexcept;
// Cuts the file to its first `length` bytes.
bool truncate(FileHandle file, uint64_t length) noexcept;
// Puts what was written on disk.
void flush(FileHandle file) noexcept;

// --- files and folders -----------------------------------------------------------------------------

enum class ReadStatus
{
    Ok,
    CannotOpen,
    BadSize, // smaller than the minimum or larger than the maximum
    CannotRead,
};

// Reads the whole of `path`, which must hold `min_size` to `max_size` bytes, into `out`. With `writer_may_hold` the
// file is read while another process holds it open for writing (a live process's pending file); without it such a
// file cannot be opened.
ReadStatus read_file(const std::string &path, size_t min_size, size_t max_size, bool writer_may_hold, std::string &out);
// Creates or replaces `path` with `len` bytes of `data`; with `flush_to_disk` they are on disk when it returns.
bool write_text_file(const std::string &path, const char *data, size_t len, bool flush_to_disk = false) noexcept;
// Rewrites `len` bytes at `offset` of the existing file `path`.
bool write_in_place(const std::string &path, uint64_t offset, const void *data, size_t len) noexcept;
// Renames `from` to `to`, which must not exist yet, and puts the rename on disk before it returns. On failure
// `error` holds the platform's error code.
bool rename(const std::string &from, const std::string &to, unsigned long &error) noexcept;
// Deletes the file `path`.
bool remove(const std::string &path) noexcept;

struct DirEntry
{
    std::string name;       // the entry's name, without its folder
    int64_t write_time = 0; // its last write in FILETIME units (100 ns since 1601); a larger value is newer
    bool is_dir = false;
};
// Appends the entries of `dir` whose names match `pattern` (a '*' stands for any run of characters) to `out`.
// False when the folder cannot be read or nothing matches.
bool list_dir(const std::string &dir, const char *pattern, std::vector<DirEntry> &out);
bool directory_exists(const std::string &dir) noexcept;
// Creates `dir` and its missing parents; true when it exists afterwards.
bool create_dir_tree(const std::string &dir) noexcept;
// Creates `dir` so that only the current user can open it. True only when the directory exists and that
// restriction was applied.
bool create_dir_user_only(const std::string &dir) noexcept;
// Whether a subfolder can be created under `dir`.
bool probe_writable(const std::string &dir) noexcept;
// Copies the file `from` to `to`, which must not exist yet. On failure it returns false and leaves no file at `to`,
// since a file there is taken for a finished copy.
bool copy_file(const std::string &from, const std::string &to) noexcept;

// --- the system's own crash report -----------------------------------------------------------------

// True where the operating system writes its own report of a crash, which the crash folder collects beside
// preFlight's (macOS); false elsewhere, where the two calls here are never needed.
bool system_report_available() noexcept;
// The path of the system's report of the process `pid` that started at `start` (FILETIME units, as the pending file
// and the restart notice record it) and faulted at about `fault_unix_seconds` (seconds since 1970; a time at or
// before the process's death), in `path`. False while the system has written none for that process.
bool system_report_find(uint32_t pid, int64_t start, int64_t fault_unix_seconds, std::string &path);

// --- processes -------------------------------------------------------------------------------------

uint32_t current_pid() noexcept;
uint32_t current_tid() noexcept;
// This process's creation time in FILETIME units (100 ns since 1601), on every platform; 0 when unknown. The same
// value on every call, since the pending file's name and header record it and later calls compare against it.
int64_t own_start_time() noexcept;
// This process's start in the platform's exact units, compared without tolerance; 0 on a platform that has none.
uint64_t own_start_ticks() noexcept;
// The process `pid`, created at `start`, that wrote the pending file `pending_path`, has ended.
bool process_is_dead(uint32_t pid, int64_t start, const std::string &pending_path) noexcept;
// The process `pid` is alive and was created at `start`, so a reused PID never matches. A non-zero `start_ticks`
// (own_start_ticks() of that process) is compared too, where the platform has them.
bool is_same_process(uint32_t pid, int64_t start, uint64_t start_ticks = 0) noexcept;
// Ends the process `pid`, only when it was created at `start` (and `start_ticks`, when non-zero), and waits up to
// 5 s for it. True when it has ended or was gone already.
bool end_process(uint32_t pid, int64_t start, uint64_t start_ticks = 0) noexcept;

// A started process: a HANDLE on Windows, held in a pointer-sized value.
using ProcessHandle = void *;
// Waits up to `timeout_ms` for `process` to end; true when it has.
bool wait_process(ProcessHandle process, uint32_t timeout_ms) noexcept;

// --- clocks and randomness -------------------------------------------------------------------------

// The last boot, in FILETIME units.
int64_t boot_time() noexcept;
// The logon of the session this process runs in, in FILETIME units: a shutdown, a Fast Startup one included, and a
// sign-out each end that session, so the next one has a later logon. 0 when it cannot be read; always 0 on Linux and
// macOS, which have no such time.
int64_t logon_time() noexcept;
// A monotonic tick, in the units the report's tick frequency counts.
int64_t monotonic_tick() noexcept;
// A plain kernel wait: no lock, no allocation.
void sleep_ms(uint32_t ms) noexcept;
// The UTC year, month, day, hour, minute and second of `seconds` since 1970.
void utc_from_unix(int64_t seconds, uint16_t out[6]) noexcept;
// 64 random bits from the system generator, with a fallback mix of the clock, the PID and an address when it
// fails. Not for the crash path.
uint64_t random_seed() noexcept;

} // namespace Luminary::crash::os
