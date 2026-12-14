///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's os:: layer on macOS: the pending file's writes, the text files and folders, the process
// identity, the clocks and the random seed, and the lookup and copy of Apple's own report of a crash. A FileHandle
// holds a file descriptor and a ProcessHandle a process id. The pending-file writes, the thread and process ids, the
// tick and the sleep run on the crash path, so they make only async-signal-safe calls and allocate nothing;
// everything else runs in a healthy process and may allocate. A process holds an exclusive flock on its pending file
// for its whole life and the kernel drops it when the process ends, so a pending file whose lock can be taken belongs
// to a process that has ended. A process is identified by its start from proc_pidinfo (PROC_PIDTBSDINFO), which the
// kernel records from the wall clock once at the fork and never moves: in microseconds since 1970 it is compared
// exactly, and its FILETIME form, derived from the same value with no boot-time arithmetic, within 2 s. The monotonic
// tick counts nanoseconds, so the report's tick frequency is 1 000 000 000.

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#include "CrashOs.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <libproc.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <sys/types.h> // before <sys/random.h>, which uses size_t without declaring it
#include <sys/file.h>
#include <sys/proc.h>
#include <sys/proc_info.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/stdio.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace Luminary::crash
{

namespace
{

constexpr int64_t kFiletimePerSecond = 10000000;            // FILETIME counts 100 ns
constexpr int64_t kFiletimeEpoch = 116444736000000000;      // 1601-01-01 to 1970-01-01 in FILETIME units
constexpr int64_t kStartTolerance = 2 * kFiletimePerSecond; // the boot time moves when the wall clock is set
constexpr int64_t kNanosPerSecond = 1000000000;
constexpr uint32_t kPollMs = 10;            // the wait for a process to end checks it this often
constexpr size_t kReportMaxBytes = 4 << 20; // a report is read up to this size; its identity lies in its first lines
constexpr int64_t kReportLateness = 5;      // seconds a report's date may lie before the fault's own

int fd_of(os::FileHandle file) noexcept
{
    return int(reinterpret_cast<intptr_t>(file));
}

os::FileHandle handle_of(int fd) noexcept
{
    return reinterpret_cast<os::FileHandle>(intptr_t(fd));
}

// A value the kernel can hold as a process id; a larger one would turn negative as a pid_t.
bool valid_pid(uint32_t pid) noexcept
{
    return pid != 0 && pid <= uint32_t(INT_MAX);
}

int64_t monotonic_ns() noexcept
{
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * kNanosPerSecond + int64_t(ts.tv_nsec);
}

int64_t filetime_of(const timespec &t) noexcept
{
    return int64_t(t.tv_sec) * kFiletimePerSecond + int64_t(t.tv_nsec) / 100 + kFiletimeEpoch;
}

// Microseconds since 1970 as FILETIME units.
int64_t filetime_of_us(uint64_t us) noexcept
{
    return int64_t(us) * 10 + kFiletimeEpoch;
}

// Writes all `len` bytes at the file offset, retrying an interrupted or partial write.
bool write_all(int fd, const void *data, size_t len) noexcept
{
    const char *p = static_cast<const char *>(data);
    while (len > 0)
    {
        const ssize_t n = ::write(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        len -= size_t(n);
    }
    return true;
}

// Writes all `len` bytes at `offset` without moving the file offset.
bool pwrite_at(int fd, uint64_t offset, const void *data, size_t len) noexcept
{
    const char *p = static_cast<const char *>(data);
    size_t done = 0;
    while (done < len)
    {
        const ssize_t n = ::pwrite(fd, p + done, len - done, off_t(offset + done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        done += size_t(n);
    }
    return true;
}

enum class FileLock
{
    Taken,
    Held,        // another open file holds a conflicting lock
    Unsupported, // the file system takes no lock
};

// Takes the flock `kind` without waiting; a lock taken is released when the descriptor is closed.
FileLock try_flock(int fd, int kind) noexcept
{
    for (;;)
    {
        if (::flock(fd, kind | LOCK_NB) == 0)
            return FileLock::Taken;
        if (errno == EINTR)
            continue;
        return errno == EWOULDBLOCK ? FileLock::Held : FileLock::Unsupported;
    }
}

struct ProcInfo
{
    uint32_t status = 0;   // pbi_status; SZOMB means the process has ended and waits for its parent to reap it
    uint64_t start_us = 0; // pbi_start_tvsec and pbi_start_tvusec, in microseconds since 1970
};

enum class InfoRead
{
    Read,
    Absent, // no such process
    Unreadable,
};

// The status and start of `pid` from proc_pidinfo, which answers for a zombie too. It allocates nothing.
InfoRead read_proc_info(uint32_t pid, ProcInfo &out) noexcept
{
    proc_bsdinfo info;
    std::memset(&info, 0, sizeof(info));
    errno = 0;
    const int n = ::proc_pidinfo(int(pid), PROC_PIDTBSDINFO, 0, &info, int(sizeof(info)));
    if (n == int(sizeof(info)))
    {
        out.status = info.pbi_status;
        out.start_us = uint64_t(info.pbi_start_tvsec) * 1000000 + uint64_t(info.pbi_start_tvusec);
        return InfoRead::Read;
    }
    return errno == ESRCH ? InfoRead::Absent : InfoRead::Unreadable;
}

enum class ProcessMatch
{
    Gone,    // no such process, or one that has ended and waits for its parent to reap it
    Same,    // alive, with the start asked for
    Other,   // alive, with another start: the PID was reused
    Unknown, // alive, but its start could not be compared
};

// Whether `pid` started at `start_ticks` (microseconds since 1970) exactly or, when they are 0, within 2 s of `start`.
ProcessMatch match_process(uint32_t pid, int64_t start, uint64_t start_ticks) noexcept
{
    if (!valid_pid(pid))
        return ProcessMatch::Gone;
    ProcInfo info;
    const InfoRead read = read_proc_info(pid, info);
    if (read == InfoRead::Absent)
        return ProcessMatch::Gone;
    if (read != InfoRead::Read)
        return ProcessMatch::Unknown;
    if (info.status == uint32_t(SZOMB))
        return ProcessMatch::Gone;
    if (start_ticks != 0)
        return info.start_us == start_ticks ? ProcessMatch::Same : ProcessMatch::Other;
    if (start == 0 || info.start_us == 0)
        return ProcessMatch::Unknown;
    const int64_t d = filetime_of_us(info.start_us) - start;
    return (d < 0 ? -d : d) <= kStartTolerance ? ProcessMatch::Same : ProcessMatch::Other;
}

// Polls proc_pidinfo every 10 ms until the process has ended (gone, or a zombie its parent has not reaped) or
// `timeout_ms` passes.
bool wait_until_ended(uint32_t pid, uint32_t timeout_ms) noexcept
{
    const int64_t deadline = monotonic_ns() + int64_t(timeout_ms) * 1000000;
    for (;;)
    {
        ProcInfo info;
        const InfoRead read = read_proc_info(pid, info);
        if (read == InfoRead::Absent || (read == InfoRead::Read && info.status == uint32_t(SZOMB)))
            return true;
        const int64_t left_ms = (deadline - monotonic_ns()) / 1000000;
        if (left_ms <= 0)
            return false;
        os::sleep_ms(left_ms < int64_t(kPollMs) ? uint32_t(left_ms) : kPollMs);
    }
}

// `name` matches `pattern`, in which '*' stands for any run of characters and every other character for itself, so a
// project name holding '?' or '[' is matched literally.
bool name_matches(const char *name, const char *pattern) noexcept
{
    const char *star = nullptr;
    const char *resume = nullptr;
    while (*name != '\0')
    {
        if (*pattern == '*')
        {
            star = pattern++;
            resume = name;
        }
        else if (*pattern == *name)
        {
            ++pattern;
            ++name;
        }
        else if (star != nullptr)
        {
            pattern = star + 1;
            name = ++resume;
        }
        else
            return false;
    }
    while (*pattern == '*')
        ++pattern;
    return *pattern == '\0';
}

// Puts the directory entry of `path` on disk with its folder.
void sync_parent_dir(const std::string &path) noexcept
{
    const size_t slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? std::string(".")
                            : slash == 0               ? std::string("/")
                                                       : path.substr(0, slash);
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0)
    {
        ::fsync(fd);
        ::close(fd);
    }
}

// A path inside an application bundle. A file written under a bundle's Contents folder breaks the bundle's signature
// seal, and the system then refuses to launch it. Matched without regard to case, as the default macOS volume is, and
// with a separator appended so a path that ends at the Contents folder matches too.
bool inside_bundle(const std::string &dir) noexcept
{
    std::string path = dir;
    path += '/';
    for (char &c : path)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return path.find(".app/contents/") != std::string::npos;
}

// --- Apple's report -------------------------------------------------------------------------------

// The user's home folder from the password database, or HOME when it has no entry.
std::string home_dir()
{
    std::vector<char> buf(16384);
    passwd pw{};
    passwd *found = nullptr;
    if (::getpwuid_r(::getuid(), &pw, buf.data(), buf.size(), &found) == 0 && found != nullptr &&
        found->pw_dir != nullptr && found->pw_dir[0] != '\0')
        return std::string(found->pw_dir);
    const char *env = ::getenv("HOME");
    return env != nullptr ? std::string(env) : std::string();
}

// The whole of the report `path`, up to kReportMaxBytes; false when it cannot be opened or is empty.
bool read_report(const std::string &path, std::string &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(kReportMaxBytes, '\0');
    in.read(out.data(), std::streamsize(out.size()));
    out.resize(size_t(in.gcount()));
    return !out.empty();
}

// The fault's time less the lateness a report's date may show, in FILETIME units; with an unknown fault time (0), a
// time no report is earlier than.
int64_t report_after(int64_t fault_unix_seconds) noexcept
{
    return (fault_unix_seconds - kReportLateness) * kFiletimePerSecond + kFiletimeEpoch;
}

// Reads `count` decimal digits at `i` of `s` into `out`, moving `i` past them.
bool read_digits(const std::string &s, size_t &i, size_t count, int64_t &out) noexcept
{
    out = 0;
    for (size_t k = 0; k < count; ++k, ++i)
    {
        if (i >= s.size() || s[i] < '0' || s[i] > '9')
            return false;
        out = out * 10 + (s[i] - '0');
    }
    return true;
}

// Moves `i` past the character `c` at `i` of `s`; false when another character is there.
bool skip_char(const std::string &s, size_t &i, char c) noexcept
{
    if (i >= s.size() || s[i] != c)
        return false;
    ++i;
    return true;
}

// The days from 1970-01-01 to the civil date, by integer arithmetic only (eras of 400 years from 0000-03-01).
int64_t days_from_civil(int64_t year, int64_t month, int64_t day) noexcept
{
    year -= month <= 2 ? 1 : 0;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const int64_t yoe = year - era * 400;
    const int64_t doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// The date and time Apple's reports write ("2026-10-27 09:12:33.0000 -0400": local time with any number of fraction
// digits, then the zone as an offset from UTC) as FILETIME units; false for any other form.
bool parse_report_time(const std::string &s, int64_t &filetime) noexcept
{
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        ++i;
    int64_t year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!read_digits(s, i, 4, year) || !skip_char(s, i, '-') || !read_digits(s, i, 2, month) || !skip_char(s, i, '-') ||
        !read_digits(s, i, 2, day) || !skip_char(s, i, ' ') || !read_digits(s, i, 2, hour) || !skip_char(s, i, ':') ||
        !read_digits(s, i, 2, minute) || !skip_char(s, i, ':') || !read_digits(s, i, 2, second))
        return false;
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
        return false;
    int64_t fraction = 0; // in FILETIME units; digits past the seventh are below its resolution
    if (skip_char(s, i, '.'))
        for (int64_t scale = kFiletimePerSecond / 10; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i, scale /= 10)
            fraction += int64_t(s[i] - '0') * scale;
    if (i >= s.size() || s[i] != ' ')
        return false;
    while (i < s.size() && s[i] == ' ')
        ++i;
    if (i >= s.size() || (s[i] != '+' && s[i] != '-'))
        return false;
    const int64_t sign = s[i++] == '-' ? -1 : 1;
    int64_t zone_hours = 0, zone_minutes = 0;
    if (!read_digits(s, i, 2, zone_hours))
        return false;
    skip_char(s, i, ':');
    if (!read_digits(s, i, 2, zone_minutes) || zone_hours > 23 || zone_minutes > 59)
        return false;
    if (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n')
        return false;
    // The local time less its offset from UTC
    const int64_t utc = days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second -
                        sign * (zone_hours * 3600 + zone_minutes * 60);
    filetime = utc * kFiletimePerSecond + fraction + kFiletimeEpoch;
    return true;
}

size_t skip_json_space(const std::string &s, size_t i) noexcept
{
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
        ++i;
    return i;
}

// The JSON string that opens with the quote at `i` of `s`, into `out`, with `i` moved past its closing quote. An
// escape keeps the character after the backslash (\" \\ \/ decode exactly; the names and the date read here hold no
// other). False when the text ends inside the string.
bool read_json_string(const std::string &s, size_t &i, std::string &out)
{
    out.clear();
    for (++i; i < s.size(); ++i)
    {
        char c = s[i];
        if (c == '"')
        {
            ++i;
            return true;
        }
        if (c == '\\')
        {
            if (++i >= s.size())
                return false;
            c = s[i];
        }
        out += c;
    }
    return false;
}

struct IpsIdentity
{
    bool has_pid = false;
    uint64_t pid = 0;
    bool has_launch = false;
    std::string launch; // "procLaunch", the process's start as Apple's report writes it
};

// The first "pid" and "procLaunch" members of the report's top-level objects: the summary line and the body after it,
// whether the body is on one line or spread over many. A name counts only where it opens a member of a top-level
// object, outside every string and followed by a colon, so the same words inside a value or a nested object never
// match. The scan stops once both are found.
void scan_ips_identity(const std::string &s, IpsIdentity &id)
{
    int depth = 0;
    size_t i = 0;
    std::string token;
    while (i < s.size() && !(id.has_pid && id.has_launch))
    {
        const char c = s[i];
        if (c == '"')
        {
            if (!read_json_string(s, i, token))
                return;
            if (depth != 1)
                continue;
            size_t j = skip_json_space(s, i);
            if (j >= s.size() || s[j] != ':')
                continue; // a value, not a member's name
            j = skip_json_space(s, j + 1);
            if (token == "pid" && !id.has_pid)
            {
                uint64_t value = 0;
                size_t k = j;
                while (k < s.size() && k - j < 10 && s[k] >= '0' && s[k] <= '9')
                    value = value * 10 + uint64_t(s[k++] - '0');
                if (k > j)
                {
                    id.has_pid = true;
                    id.pid = value;
                }
                i = k;
            }
            else if (token == "procLaunch" && !id.has_launch && j < s.size() && s[j] == '"')
            {
                if (!read_json_string(s, j, id.launch))
                    return;
                id.has_launch = true;
                i = j;
            }
            else
                i = j; // the value is scanned as any other text
            continue;
        }
        if (c == '{' || c == '[')
            ++depth;
        else if ((c == '}' || c == ']') && depth > 0)
            --depth;
        ++i;
    }
}

// This process's start, cached on first use (at install) so every later call returns the same value.
std::atomic<uint64_t> s_own_start_ticks{0};
std::atomic<int64_t> s_own_start_time{0};

} // namespace

namespace detail
{

// The text of a JSON report (.ips) of the process `pid` started at `start` (FILETIME units): its "pid" is that pid and
// its "procLaunch" lies within 2 s of the start. A start of 0 matches nothing, since a pid alone may name a later
// process.
bool ips_report_matches(const std::string &text, uint32_t pid, int64_t start)
{
    if (start == 0)
        return false;
    IpsIdentity id;
    scan_ips_identity(text, id);
    int64_t launch = 0;
    if (!id.has_pid || id.pid != pid || !id.has_launch || !parse_report_time(id.launch, launch))
        return false;
    const int64_t d = launch - start;
    return (d < 0 ? -d : d) <= kStartTolerance;
}

// The text of a text report (.crash, the form of macOS 10.15 and 11) of the process `pid` that faulted at
// `fault_unix_seconds`: its first "Process:" line ends with "[<pid>]" and its first "Date/Time:" line is at most 5 s
// before the fault, or later.
bool crash_report_matches(const std::string &text, uint32_t pid, int64_t fault_unix_seconds)
{
    const int64_t after = report_after(fault_unix_seconds);
    bool seen_process = false, seen_date = false, pid_ok = false, date_ok = false;
    size_t pos = 0;
    while (pos < text.size() && !(seen_process && seen_date))
    {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (!seen_process && line.compare(0, 8, "Process:") == 0)
        {
            seen_process = true;
            const size_t open = line.rfind('[');
            if (open != std::string::npos && line.back() == ']' && open + 2 < line.size())
            {
                uint64_t value = 0;
                bool digits = true;
                for (size_t k = open + 1; k + 1 < line.size(); ++k)
                {
                    if (line[k] < '0' || line[k] > '9' || k - open > 10)
                    {
                        digits = false;
                        break;
                    }
                    value = value * 10 + uint64_t(line[k] - '0');
                }
                pid_ok = digits && value == pid;
            }
        }
        else if (!seen_date && line.compare(0, 10, "Date/Time:") == 0)
        {
            seen_date = true;
            int64_t date = 0;
            date_ok = parse_report_time(line.substr(10), date) && date >= after;
        }
    }
    return pid_ok && date_ok;
}

} // namespace detail

namespace os
{

char path_separator() noexcept
{
    return '/';
}

// --- the pending file ------------------------------------------------------------------------------

FileHandle open_pending(const std::string &path) noexcept
{
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return invalid_file();
    // Held for the life of the process, so a collector that can take it knows this process has ended. A file another
    // process holds is left untouched; on a file system that takes no lock, liveness falls back to proc_pidinfo.
    if (try_flock(fd, LOCK_EX) == FileLock::Held || ::ftruncate(fd, 0) != 0)
    {
        ::close(fd);
        return invalid_file();
    }
    return handle_of(fd);
}

bool pwrite_all(FileHandle file, uint64_t offset, const void *data, size_t len) noexcept
{
    return pwrite_at(fd_of(file), offset, data, len);
}

bool append(FileHandle file, const void *data, size_t len) noexcept
{
    const int fd = fd_of(file);
    return ::lseek(fd, 0, SEEK_END) >= 0 && write_all(fd, data, len);
}

bool pread(FileHandle file, uint64_t offset, void *buf, size_t cap, size_t &got) noexcept
{
    const int fd = fd_of(file);
    char *p = static_cast<char *>(buf);
    got = 0;
    while (got < cap)
    {
        const ssize_t n = ::pread(fd, p + got, cap - got, off_t(offset + got));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        if (n == 0)
            break;
        got += size_t(n);
    }
    return true;
}

bool truncate(FileHandle file, uint64_t length) noexcept
{
    for (;;)
    {
        if (::ftruncate(fd_of(file), off_t(length)) == 0)
            return true;
        if (errno != EINTR)
            return false;
    }
}

void flush(FileHandle file) noexcept
{
    ::fsync(fd_of(file));
}

// --- files and folders -----------------------------------------------------------------------------

ReadStatus read_file(const std::string &path, size_t min_size, size_t max_size, bool writer_may_hold, std::string &out)
{
    out.clear();
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ReadStatus::CannotOpen;
    // Without `writer_may_hold` a file another process holds locked is not read, and the shared lock taken here keeps
    // a writer out until the read is done.
    struct stat st{};
    if ((!writer_may_hold && try_flock(fd, LOCK_SH) == FileLock::Held) || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    {
        ::close(fd);
        return ReadStatus::CannotOpen;
    }
    const uint64_t size = uint64_t(st.st_size);
    if (size < min_size || size > max_size)
    {
        ::close(fd);
        return ReadStatus::BadSize;
    }
    out.resize(size_t(size));
    size_t got = 0;
    bool ok = true;
    while (got < out.size())
    {
        const ssize_t n = ::read(fd, out.data() + got, out.size() - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
        {
            ok = false;
            break;
        }
        if (n == 0)
            break;
        got += size_t(n);
    }
    ::close(fd);
    if (!ok)
    {
        out.clear();
        return ReadStatus::CannotRead;
    }
    out.resize(got);
    return ReadStatus::Ok;
}

bool write_text_file(const std::string &path, const char *data, size_t len, bool flush_to_disk) noexcept
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    // A file another process holds locked is left alone; the lock taken here keeps readers out until it is written.
    const bool ok = try_flock(fd, LOCK_EX) != FileLock::Held && ::ftruncate(fd, 0) == 0 && write_all(fd, data, len);
    if (ok && flush_to_disk)
        ::fsync(fd);
    ::close(fd);
    return ok;
}

bool write_in_place(const std::string &path, uint64_t offset, const void *data, size_t len) noexcept
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    // A live process holds its pending file locked, so its file is never rewritten from outside.
    const bool ok = try_flock(fd, LOCK_EX) != FileLock::Held && pwrite_at(fd, offset, data, len);
    ::close(fd);
    return ok;
}

bool rename(const std::string &from, const std::string &to, unsigned long &error) noexcept
{
    // The file's data reaches the disk before its new name does.
    const int fd = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0)
    {
        ::fsync(fd);
        ::close(fd);
    }
    int rc = ::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL);
    if (rc != 0 && (errno == ENOTSUP || errno == EOPNOTSUPP || errno == EINVAL))
    {
        // The file system refuses the exclusive flag: an existing target still fails.
        struct stat st{};
        if (::lstat(to.c_str(), &st) == 0)
        {
            error = EEXIST;
            return false;
        }
        rc = ::rename(from.c_str(), to.c_str());
    }
    if (rc != 0)
    {
        error = (unsigned long) errno;
        return false;
    }
    sync_parent_dir(to);
    return true;
}

bool remove(const std::string &path) noexcept
{
    return ::unlink(path.c_str()) == 0;
}

// Copies `from` into the new file `to` (mode 0600) through a read and write loop. The copy is written under a name of
// this process's own beside `to`, put on disk, and only then renamed to `to`, so a file at `to` is always a whole copy,
// even when this process or the machine stops during the copy. A file that exists at `to` is never replaced; a partial
// copy is removed.
bool copy_file(const std::string &from, const std::string &to) noexcept
{
    struct stat st{};
    if (to.empty() || ::lstat(to.c_str(), &st) == 0)
        return false;
    const int in = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    if (::fstat(in, &st) != 0 || !S_ISREG(st.st_mode))
    {
        ::close(in);
        return false;
    }
    std::string part = to;
    part += ".part-";
    part += std::to_string(::getpid());
    ::unlink(part.c_str()); // one left by an ended process that had this PID
    const int out = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0)
    {
        ::close(in);
        return false;
    }
    bool ok = true;
    char buf[16384];
    for (;;)
    {
        const ssize_t n = ::read(in, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
        {
            ok = false;
            break;
        }
        if (n == 0)
            break;
        if (!write_all(out, buf, size_t(n)))
        {
            ok = false;
            break;
        }
    }
    ::close(in);
    if (ok && ::fsync(out) != 0)
        ok = false;
    if (::close(out) != 0)
        ok = false;
    // The rename refuses an existing `to` and puts the new name on disk with its folder.
    unsigned long error = 0;
    if (!ok || !os::rename(part, to, error))
    {
        ::unlink(part.c_str());
        return false;
    }
    return true;
}

bool list_dir(const std::string &dir, const char *pattern, std::vector<DirEntry> &out)
{
    DIR *d = ::opendir(dir.empty() ? "." : dir.c_str());
    if (d == nullptr)
        return false;
    struct Closer
    {
        DIR *d;
        ~Closer() { ::closedir(d); }
    } closer{d};
    const int dfd = dirfd(d); // unqualified: an SDK may define it as a macro
    bool any = false;
    while (const dirent *e = ::readdir(d))
    {
        const char *name = e->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
            continue;
        if (pattern != nullptr && !name_matches(name, pattern))
            continue;
        // The entry itself, never a link's target; one removed since the listing is skipped.
        struct stat st{};
        if (::fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        DirEntry entry;
        entry.name = name;
        entry.write_time = filetime_of(st.st_mtimespec);
        entry.is_dir = S_ISDIR(st.st_mode);
        out.push_back(std::move(entry));
        any = true;
    }
    return any;
}

bool directory_exists(const std::string &dir) noexcept
{
    struct stat st{};
    return !dir.empty() && ::stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool create_dir_tree(const std::string &dir) noexcept
{
    if (dir.empty() || directory_exists(dir))
        return directory_exists(dir);
    // Each parent in turn, then the folder itself; one that exists already is skipped by mkdir.
    std::string path = dir;
    for (size_t i = 1; i < path.size(); ++i)
        if (path[i] == '/' && path[i - 1] != '/')
        {
            path[i] = '\0';
            ::mkdir(path.c_str(), 0777);
            path[i] = '/';
        }
    ::mkdir(path.c_str(), 0777);
    return directory_exists(dir);
}

// Creates `dir` with mode 0700 and sets that mode again on what exists, through a descriptor that never follows a
// link. True only when it is a directory this user owns that no one else can open.
bool create_dir_user_only(const std::string &dir) noexcept
{
    std::string path = dir;
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    if (path.empty())
        return false;
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0)
        create_dir_tree(path.substr(0, slash));
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)
        return false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st{};
    const bool ok = ::fchmod(fd, 0700) == 0 && ::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) &&
                    st.st_uid == ::geteuid() && (st.st_mode & 077) == 0;
    ::close(fd);
    return ok;
}

// Can a subfolder be created under dir? Never inside an application bundle; elsewhere, probe by creating and removing
// a throwaway directory.
bool probe_writable(const std::string &dir) noexcept
{
    if (dir.empty() || inside_bundle(dir) || !directory_exists(dir))
        return false;
    const std::string probe = detail::join(dir, ".pf_wtest");
    ::rmdir(probe.c_str());
    if (::mkdir(probe.c_str(), 0700) != 0)
        return false;
    ::rmdir(probe.c_str());
    return true;
}

// --- processes -------------------------------------------------------------------------------------

uint32_t current_pid() noexcept
{
    return uint32_t(::getpid());
}

// The low 32 bits of the system's 64-bit thread id. For the calling thread it is read from the thread's own record,
// with no lock.
uint32_t current_tid() noexcept
{
    uint64_t id = 0;
    ::pthread_threadid_np(nullptr, &id);
    return uint32_t(id);
}

int64_t own_start_time() noexcept
{
    const int64_t cached = s_own_start_time.load(std::memory_order_acquire);
    if (cached != 0)
        return cached;
    const uint64_t us = own_start_ticks();
    if (us == 0)
        return 0;
    int64_t expected = 0;
    s_own_start_time.compare_exchange_strong(expected, filetime_of_us(us), std::memory_order_acq_rel);
    return s_own_start_time.load(std::memory_order_acquire);
}

// The start in microseconds since 1970, as the kernel recorded it at the fork.
uint64_t own_start_ticks() noexcept
{
    const uint64_t cached = s_own_start_ticks.load(std::memory_order_acquire);
    if (cached != 0)
        return cached;
    ProcInfo info;
    if (read_proc_info(current_pid(), info) != InfoRead::Read || info.start_us == 0)
        return 0;
    uint64_t expected = 0;
    s_own_start_ticks.compare_exchange_strong(expected, info.start_us, std::memory_order_acq_rel);
    return s_own_start_ticks.load(std::memory_order_acquire);
}

bool process_is_dead(uint32_t pid, int64_t start, const std::string &pending_path) noexcept
{
    // The owner holds its pending file's lock for its whole life, and the kernel drops the lock when it ends.
    if (!pending_path.empty())
    {
        const int fd = ::open(pending_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0)
        {
            const FileLock lock = try_flock(fd, LOCK_EX);
            if (lock == FileLock::Taken)
                ::flock(fd, LOCK_UN);
            ::close(fd);
            if (lock != FileLock::Unsupported)
                return lock == FileLock::Taken;
        }
    }
    // Without the lock: unknown to proc_pidinfo, a zombie, or a process under the same PID that started more than 2 s
    // away.
    const ProcessMatch match = match_process(pid, start, 0);
    return match == ProcessMatch::Gone || match == ProcessMatch::Other;
}

bool is_same_process(uint32_t pid, int64_t start, uint64_t start_ticks) noexcept
{
    return match_process(pid, start, start_ticks) == ProcessMatch::Same;
}

// The process is asked to finish with SIGUSR2: its parked faulting thread then lets the fault run again, so the
// process dies by its own signal and Apple's reporter writes its report. One that has not ended within 5 s is
// killed, after its start is compared again so a PID reused meanwhile is never signalled, and is waited for up to
// 5 s more.
bool end_process(uint32_t pid, int64_t start, uint64_t start_ticks) noexcept
{
    if (pid == current_pid())
        return false; // never this process
    switch (match_process(pid, start, start_ticks))
    {
    case ProcessMatch::Gone:
    case ProcessMatch::Other: // the PID names another process now: the crashed one is gone
        return true;
    case ProcessMatch::Unknown:
        return false;
    case ProcessMatch::Same:
        break;
    }
    if (::kill(pid_t(pid), SIGUSR2) != 0)
        return errno == ESRCH;
    if (wait_until_ended(pid, 5000))
        return true;
    switch (match_process(pid, start, start_ticks))
    {
    case ProcessMatch::Gone:
    case ProcessMatch::Other:
        return true;
    case ProcessMatch::Unknown:
        return false;
    case ProcessMatch::Same:
        break;
    }
    if (::kill(pid_t(pid), SIGKILL) != 0)
        return errno == ESRCH;
    return wait_until_ended(pid, 5000);
}

// The handle holds the process id of the started process.
bool wait_process(ProcessHandle process, uint32_t timeout_ms) noexcept
{
    const intptr_t pid = reinterpret_cast<intptr_t>(process);
    if (pid <= 0 || pid > intptr_t(INT_MAX))
        return false;
    return wait_until_ended(uint32_t(pid), timeout_ms);
}

// --- clocks and randomness -------------------------------------------------------------------------

// kern.boottime less the 2 s it may move by when the wall clock is set, so a process started in this boot is never
// taken for one before it.
int64_t boot_time() noexcept
{
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    timeval tv{};
    size_t len = sizeof(tv);
    if (::sysctl(mib, 2, &tv, &len, nullptr, 0) != 0 || len != sizeof(tv) || tv.tv_sec <= 0)
        return 0;
    return int64_t(tv.tv_sec) * kFiletimePerSecond + int64_t(tv.tv_usec) * 10 + kFiletimeEpoch - kStartTolerance;
}

// No session logon time is read on this platform.
int64_t logon_time() noexcept
{
    return 0;
}

// CLOCK_MONOTONIC in nanoseconds.
int64_t monotonic_tick() noexcept
{
    return monotonic_ns();
}

void sleep_ms(uint32_t ms) noexcept
{
    timespec left{time_t(ms / 1000), long(ms % 1000) * 1000000L};
    while (::nanosleep(&left, &left) != 0 && errno == EINTR)
    {
    }
}

// The civil date by integer arithmetic only (eras of 400 years from 0000-03-01), so it needs no time-zone data.
void utc_from_unix(int64_t seconds, uint16_t out[6]) noexcept
{
    int64_t days = seconds / 86400;
    int64_t secs = seconds % 86400;
    if (secs < 0)
    {
        secs += 86400;
        --days;
    }
    days += 719468; // 0000-03-01 to 1970-01-01
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const int64_t doe = days - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153; // months from March
    const int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    out[0] = uint16_t(year);
    out[1] = uint16_t(month);
    out[2] = uint16_t(day);
    out[3] = uint16_t(secs / 3600);
    out[4] = uint16_t(secs % 3600 / 60);
    out[5] = uint16_t(secs % 60);
}

uint64_t random_seed() noexcept
{
    uint64_t seed = 0;
    if (::getentropy(&seed, sizeof(seed)) == 0 && seed != 0)
        return seed;
    timespec mono{}, real{};
    ::clock_gettime(CLOCK_MONOTONIC, &mono);
    ::clock_gettime(CLOCK_REALTIME, &real);
    return (uint64_t(mono.tv_sec) * 1000000000ull + uint64_t(mono.tv_nsec)) ^ (uint64_t(::getpid()) << 32) ^
           (uint64_t(real.tv_sec) * 1000000000ull + uint64_t(real.tv_nsec)) ^
           uint64_t(reinterpret_cast<uintptr_t>(&seed));
}

// --- Apple's report of a crash ---------------------------------------------------------------------

// Apple's reporter writes its own report of a process that dies by its signal, which the crash folder collects.
bool system_report_available() noexcept
{
    return true;
}

// Apple's report of the process `pid` started at `start` (FILETIME units) that faulted at `fault_unix_seconds`, in
// ~/Library/Logs/DiagnosticReports or its Retired subfolder: an .ips whose "pid" and "procLaunch" name that process,
// or an older .crash whose "Process:" line names the pid and whose date is after the fault. Every name ending in
// ".ips" or ".crash" is a candidate and nothing is read from the name, since reports of one second carry a numeric
// suffix in no time order. A report is written after the fault, so a file last written more than 5 s before it is not
// read. The newest match wins.
bool system_report_find(uint32_t pid, int64_t start, int64_t fault_unix_seconds, std::string &path)
{
    path.clear();
    if (!valid_pid(pid))
        return false;
    const std::string home = home_dir();
    if (home.empty())
        return false;
    const std::string reports = detail::join(home, "Library/Logs/DiagnosticReports");
    const std::string folders[] = {reports, detail::join(reports, "Retired")};
    const int64_t after = report_after(fault_unix_seconds);
    bool found = false;
    int64_t newest = 0;
    std::string text;
    for (const std::string &folder : folders)
    {
        std::vector<DirEntry> entries;
        list_dir(folder, "*.ips", entries);
        const size_t ips_count = entries.size();
        list_dir(folder, "*.crash", entries);
        for (size_t k = 0; k < entries.size(); ++k)
        {
            const DirEntry &e = entries[k];
            if (e.is_dir || e.write_time < after || (found && e.write_time <= newest))
                continue;
            const std::string file = detail::join(folder, e.name);
            if (!read_report(file, text))
                continue;
            const bool match = k < ips_count ? detail::ips_report_matches(text, pid, start)
                                             : detail::crash_report_matches(text, pid, fault_unix_seconds);
            if (match)
            {
                found = true;
                newest = e.write_time;
                path = file;
            }
        }
    }
    return found;
}

} // namespace os

// Apple's report of a fault is collected as a file beside the report, not as values added to it.
bool read_application_error_values(uint32_t, int64_t, std::string &values)
{
    values.clear();
    return false;
}

} // namespace Luminary::crash

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
