///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's os:: layer on Linux: the pending file's writes, the text files and folders, the process
// identity, the clocks and the random seed. A FileHandle holds a file descriptor and a ProcessHandle a process id.
// The pending-file writes, the thread and process ids, the tick and the sleep run on the crash path, so they make
// only async-signal-safe calls and allocate nothing; everything else runs in a healthy process and may allocate. A
// process holds an exclusive flock on its pending file for its whole life and the kernel drops it when the process
// ends, so a pending file whose lock can be taken belongs to a process that has ended. A process is identified by its
// start in clock ticks since boot (field 22 of /proc/<pid>/stat), compared exactly; its start in FILETIME units adds
// the boot time from /proc/stat, which moves under a clock step, so that form is compared with a 2 s tolerance. The
// monotonic tick counts nanoseconds, so the report's tick frequency is 1 000 000 000.

#if defined(__linux__)

#include "CrashOs.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Luminary::crash
{

namespace
{

constexpr int64_t kFiletimePerSecond = 10000000;            // FILETIME counts 100 ns
constexpr int64_t kFiletimeEpoch = 116444736000000000;      // 1601-01-01 to 1970-01-01 in FILETIME units
constexpr int64_t kStartTolerance = 2 * kFiletimePerSecond; // the boot time moves under a clock step or a suspend
constexpr int64_t kNanosPerSecond = 1000000000;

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

// Reads up to `cap - 1` bytes of `path` into `buf` and ends them with a NUL; the count, or -errno.
long read_small(const char *path, char *buf, size_t cap) noexcept
{
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -long(errno);
    size_t n = 0;
    while (n + 1 < cap)
    {
        const ssize_t r = ::read(fd, buf + n, cap - 1 - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
        {
            const long err = errno;
            ::close(fd);
            return -err;
        }
        if (r == 0)
            break;
        n += size_t(r);
    }
    ::close(fd);
    buf[n] = '\0';
    return long(n);
}

// "/proc/<pid>/stat" into `out`, without allocating.
void proc_stat_path(uint32_t pid, char (&out)[32]) noexcept
{
    char digits[10];
    size_t n = 0;
    do
    {
        digits[n++] = char('0' + pid % 10);
        pid /= 10;
    } while (pid != 0 && n < sizeof(digits));
    size_t k = 0;
    for (const char *s = "/proc/"; *s != '\0'; ++s)
        out[k++] = *s;
    while (n > 0)
        out[k++] = digits[--n];
    for (const char *s = "/stat"; *s != '\0'; ++s)
        out[k++] = *s;
    out[k] = '\0';
}

struct ProcStat
{
    char state = 0;           // field 3; 'Z' and 'X' mean the process has ended
    uint64_t start_ticks = 0; // field 22, the start in clock ticks since boot
};

enum class StatRead
{
    Read,
    Absent, // no such process
    Unreadable,
};

// Fields 3 and 22 of /proc/<pid>/stat, or of /proc/self/stat when `pid` is 0, counted after the last ')' because the
// command name may hold spaces and parentheses.
StatRead read_proc_stat(uint32_t pid, ProcStat &out) noexcept
{
    char path[32];
    if (pid == 0)
        std::memcpy(path, "/proc/self/stat", sizeof("/proc/self/stat"));
    else
        proc_stat_path(pid, path);
    char buf[2048];
    const long n = read_small(path, buf, sizeof(buf));
    if (n == -ENOENT || n == -ESRCH)
        return StatRead::Absent;
    if (n <= 0)
        return StatRead::Unreadable;
    const char *p = std::strrchr(buf, ')');
    if (p == nullptr)
        return StatRead::Unreadable;
    ++p;
    for (int field = 3; field <= 22; ++field)
    {
        while (*p == ' ')
            ++p;
        if (*p == '\0')
            return StatRead::Unreadable;
        if (field == 3)
            out.state = *p;
        if (field == 22)
        {
            uint64_t ticks = 0;
            const char *digits = p;
            while (*p >= '0' && *p <= '9')
                ticks = ticks * 10 + uint64_t(*p++ - '0');
            if (p == digits)
                return StatRead::Unreadable;
            out.start_ticks = ticks;
            return StatRead::Read;
        }
        while (*p != '\0' && *p != ' ')
            ++p;
    }
    return StatRead::Unreadable;
}

// The boot time in seconds since 1970 from the "btime" line of /proc/stat, read in small pieces because the lines
// before it grow with the CPU and interrupt counts; 0 when it cannot be read.
uint64_t read_btime() noexcept
{
    const int fd = ::open("/proc/stat", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    static constexpr char kKey[] = "\nbtime ";
    constexpr size_t kKeyLength = sizeof(kKey) - 1;
    size_t matched = 0;
    bool in_value = false, any = false, done = false;
    uint64_t value = 0;
    char chunk[512];
    while (!done)
    {
        const ssize_t r = ::read(fd, chunk, sizeof(chunk));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        for (ssize_t i = 0; i < r && !done; ++i)
        {
            const char c = chunk[i];
            if (in_value)
            {
                if (c >= '0' && c <= '9')
                {
                    value = value * 10 + uint64_t(c - '0');
                    any = true;
                }
                else
                    done = true;
            }
            else if (c == kKey[matched])
                in_value = ++matched == kKeyLength;
            else
                matched = c == kKey[0] ? 1 : 0; // the key holds its first character only once
        }
    }
    ::close(fd);
    return any ? value : 0;
}

// A start in clock ticks since boot as FILETIME units: (btime * CLK_TCK + ticks) * (10^7 / CLK_TCK) + the epoch.
int64_t start_filetime(uint64_t btime, uint64_t ticks) noexcept
{
    const long clk = ::sysconf(_SC_CLK_TCK);
    const uint64_t per_second = clk > 0 ? uint64_t(clk) : 100;
    return int64_t((btime * per_second + ticks) * (uint64_t(kFiletimePerSecond) / per_second) +
                   uint64_t(kFiletimeEpoch));
}

enum class ProcessMatch
{
    Gone,    // no such process, or one that has ended and waits for its parent to reap it
    Same,    // alive, with the start asked for
    Other,   // alive, with another start: the PID was reused
    Unknown, // alive, but its start could not be compared
};

// Whether `pid` started at `start_ticks` exactly or, when they are 0, within 2 s of `start`.
ProcessMatch match_process(uint32_t pid, int64_t start, uint64_t start_ticks) noexcept
{
    if (!valid_pid(pid))
        return ProcessMatch::Gone;
    ProcStat st;
    const StatRead read = read_proc_stat(pid, st);
    if (read == StatRead::Absent)
        return ProcessMatch::Gone;
    if (read != StatRead::Read)
        return ProcessMatch::Unknown;
    if (st.state == 'Z' || st.state == 'X')
        return ProcessMatch::Gone;
    if (start_ticks != 0)
        return st.start_ticks == start_ticks ? ProcessMatch::Same : ProcessMatch::Other;
    const uint64_t btime = read_btime();
    if (start == 0 || btime == 0)
        return ProcessMatch::Unknown;
    const int64_t d = start_filetime(btime, st.start_ticks) - start;
    return (d < 0 ? -d : d) <= kStartTolerance ? ProcessMatch::Same : ProcessMatch::Other;
}

// Polls /proc/<pid> until the process has ended (gone, or a zombie its parent has not reaped) or `timeout_ms` passes.
bool wait_until_ended(uint32_t pid, uint32_t timeout_ms) noexcept
{
    const int64_t deadline = monotonic_ns() + int64_t(timeout_ms) * 1000000;
    for (;;)
    {
        ProcStat st;
        const StatRead read = read_proc_stat(pid, st);
        if (read == StatRead::Absent || (read == StatRead::Read && (st.state == 'Z' || st.state == 'X')))
            return true;
        const int64_t left_ms = (deadline - monotonic_ns()) / 1000000;
        if (left_ms <= 0)
            return false;
        os::sleep_ms(left_ms < 5 ? uint32_t(left_ms) : 5);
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

// This process's start, cached on first use (at install) so every later call returns the same value.
std::atomic<uint64_t> s_own_start_ticks{0};
std::atomic<int64_t> s_own_start_time{0};

} // namespace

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
    // process holds is left untouched; on a file system that takes no lock, liveness falls back to /proc.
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
    int rc = ::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE);
    if (rc != 0 && (errno == EINVAL || errno == ENOSYS))
    {
        // The file system or the kernel refuses the no-replace flag: an existing target still fails.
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
    const int dfd = ::dirfd(d);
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
        entry.write_time = filetime_of(st.st_mtim);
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

// Can a subfolder be created under dir? Probe by creating and removing a throwaway directory.
bool probe_writable(const std::string &dir) noexcept
{
    if (dir.empty() || !directory_exists(dir))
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

uint32_t current_tid() noexcept
{
    return uint32_t(::gettid());
}

int64_t own_start_time() noexcept
{
    const int64_t cached = s_own_start_time.load(std::memory_order_acquire);
    if (cached != 0)
        return cached;
    const uint64_t ticks = own_start_ticks();
    const uint64_t btime = read_btime();
    if (ticks == 0 || btime == 0)
        return 0;
    // The first value computed is kept, so a boot time that moves later never changes it.
    int64_t expected = 0;
    s_own_start_time.compare_exchange_strong(expected, start_filetime(btime, ticks), std::memory_order_acq_rel);
    return s_own_start_time.load(std::memory_order_acquire);
}

uint64_t own_start_ticks() noexcept
{
    const uint64_t cached = s_own_start_ticks.load(std::memory_order_acquire);
    if (cached != 0)
        return cached;
    ProcStat st;
    if (read_proc_stat(0, st) != StatRead::Read || st.start_ticks == 0)
        return 0;
    uint64_t expected = 0;
    s_own_start_ticks.compare_exchange_strong(expected, st.start_ticks, std::memory_order_acq_rel);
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
    // Without the lock: gone from /proc, or a process under the same PID that started more than 2 s away.
    const ProcessMatch match = match_process(pid, start, 0);
    return match == ProcessMatch::Gone || match == ProcessMatch::Other;
}

bool is_same_process(uint32_t pid, int64_t start, uint64_t start_ticks) noexcept
{
    return match_process(pid, start, start_ticks) == ProcessMatch::Same;
}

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

// The boot time less the 2 s it may move by, so a process started in this boot is never taken for one before it.
int64_t boot_time() noexcept
{
    const uint64_t btime = read_btime();
    if (btime == 0)
        return 0;
    return int64_t(btime) * kFiletimePerSecond + kFiletimeEpoch - kStartTolerance;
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
    ssize_t got = 0;
    do
    {
        got = ::getrandom(&seed, sizeof(seed), GRND_NONBLOCK);
    } while (got < 0 && errno == EINTR);
    if (got == ssize_t(sizeof(seed)) && seed != 0)
        return seed;
    timespec mono{}, real{};
    ::clock_gettime(CLOCK_MONOTONIC, &mono);
    ::clock_gettime(CLOCK_REALTIME, &real);
    return (uint64_t(mono.tv_sec) * 1000000000ull + uint64_t(mono.tv_nsec)) ^ (uint64_t(::getpid()) << 32) ^
           (uint64_t(real.tv_sec) * 1000000000ull + uint64_t(real.tv_nsec)) ^
           uint64_t(reinterpret_cast<uintptr_t>(&seed));
}

// No system crash report is collected on this platform.
bool system_report_available() noexcept
{
    return false;
}
bool system_report_find(uint32_t, int64_t, int64_t, std::string &)
{
    return false;
}
bool copy_file(const std::string &, const std::string &) noexcept
{
    return false;
}

} // namespace os

// The system keeps no record of a process's fault that the report could add.
bool read_application_error_values(uint32_t, int64_t, std::string &values)
{
    values.clear();
    return false;
}

} // namespace Luminary::crash

#endif // __linux__
