///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's os:: layer on Windows (the pending file's writes, the text files and folders, the process
// identity, the clocks and the random seed), and the Windows-only parts of the file side: the per-user access list
// of the recovery folder, the Application Error event reader and the out-of-process dump. Only the pending-file
// writes run on the crash path, through the handle install() pre-opened; everything else runs in a healthy process
// (install, the recovering UI thread, the restarted instance, or a later launch), so it may allocate.

#if defined(_WIN32)

#include "CrashOs.hpp"
#include "CrashFilesInternal.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <windows.h>

#include <aclapi.h>
#include <bcrypt.h>
#include <dbghelp.h>
#include <winevt.h>
#include <wtsapi32.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Luminary::crash
{

namespace
{

std::wstring widen(const std::string &s) noexcept
{
    if (s.empty())
        return {};
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), w.data(), n);
    return w;
}

std::string narrow(const std::wstring &w) noexcept
{
    if (w.empty())
        return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

int64_t filetime_to_i64(const FILETIME &ft) noexcept
{
    return (int64_t) ((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
}

// The process creation time as an int64 FILETIME, 0 when the process cannot be opened.
int64_t process_start_time(uint32_t pid) noexcept
{
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return 0;
    FILETIME create{}, exit{}, kernel{}, user{};
    const bool ok = ::GetProcessTimes(h, &create, &exit, &kernel, &user);
    ::CloseHandle(h);
    return ok ? filetime_to_i64(create) : 0;
}

} // namespace

namespace os
{

char path_separator() noexcept
{
    return '\\';
}

// --- the pending file ------------------------------------------------------------------------------

FileHandle open_pending(const std::string &path) noexcept
{
    return ::CreateFileW(widen(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                         nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool pwrite_all(FileHandle file, uint64_t offset, const void *data, size_t len) noexcept
{
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG) offset;
    bool ok = false;
    if (::SetFilePointerEx(file, pos, nullptr, FILE_BEGIN))
    {
        DWORD written = 0;
        ok = ::WriteFile(file, data, (DWORD) len, &written, nullptr) && written == len;
    }
    // Restore the pointer to the end for any further append.
    LARGE_INTEGER end{};
    ::SetFilePointerEx(file, end, nullptr, FILE_END);
    return ok;
}

bool append(FileHandle file, const void *data, size_t len) noexcept
{
    LARGE_INTEGER end{};
    ::SetFilePointerEx(file, end, nullptr, FILE_END);
    DWORD written = 0;
    return ::WriteFile(file, data, (DWORD) len, &written, nullptr) && written == len;
}

bool pread(FileHandle file, uint64_t offset, void *buf, size_t cap, size_t &got) noexcept
{
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG) offset;
    DWORD read = 0;
    const bool ok = ::SetFilePointerEx(file, pos, nullptr, FILE_BEGIN) &&
                    ::ReadFile(file, buf, (DWORD) cap, &read, nullptr);
    got = read;
    LARGE_INTEGER end{};
    ::SetFilePointerEx(file, end, nullptr, FILE_END);
    return ok;
}

bool truncate(FileHandle file, uint64_t length) noexcept
{
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG) length;
    return ::SetFilePointerEx(file, pos, nullptr, FILE_BEGIN) && ::SetEndOfFile(file);
}

void flush(FileHandle file) noexcept
{
    ::FlushFileBuffers(file);
}

// --- files and folders -----------------------------------------------------------------------------

ReadStatus read_file(const std::string &path, size_t min_size, size_t max_size, bool writer_may_hold, std::string &out)
{
    out.clear();
    const DWORD share = writer_may_hold ? (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE) : FILE_SHARE_READ;
    HANDLE h = ::CreateFileW(widen(path).c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return ReadStatus::CannotOpen;
    LARGE_INTEGER size{};
    ::GetFileSizeEx(h, &size);
    if (size.QuadPart < (LONGLONG) min_size || size.QuadPart > (LONGLONG) max_size)
    {
        ::CloseHandle(h);
        return ReadStatus::BadSize;
    }
    out.resize((size_t) size.QuadPart);
    DWORD read = 0;
    const bool ok = ::ReadFile(h, out.data(), (DWORD) out.size(), &read, nullptr);
    ::CloseHandle(h);
    if (!ok)
    {
        out.clear();
        return ReadStatus::CannotRead;
    }
    out.resize(read);
    return ReadStatus::Ok;
}

bool write_text_file(const std::string &path, const char *data, size_t len, bool flush_to_disk) noexcept
{
    HANDLE h = ::CreateFileW(widen(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    const bool ok = ::WriteFile(h, data, (DWORD) len, &written, nullptr) && written == len;
    if (flush_to_disk)
        ::FlushFileBuffers(h);
    ::CloseHandle(h);
    return ok;
}

bool write_in_place(const std::string &path, uint64_t offset, const void *data, size_t len) noexcept
{
    HANDLE h = ::CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG) offset;
    bool ok = false;
    if (::SetFilePointerEx(h, pos, nullptr, FILE_BEGIN))
    {
        DWORD written = 0;
        ok = ::WriteFile(h, data, (DWORD) len, &written, nullptr) && written == len;
    }
    ::CloseHandle(h);
    return ok;
}

bool rename(const std::string &from, const std::string &to, unsigned long &error) noexcept
{
    if (::MoveFileExW(widen(from).c_str(), widen(to).c_str(), MOVEFILE_WRITE_THROUGH))
        return true;
    error = ::GetLastError();
    return false;
}

bool remove(const std::string &path) noexcept
{
    return ::DeleteFileW(widen(path).c_str()) != FALSE;
}

bool list_dir(const std::string &dir, const char *pattern, std::vector<DirEntry> &out)
{
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW(widen(detail::join(dir, pattern)).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    do
    {
        DirEntry e;
        e.name = narrow(fd.cFileName);
        e.write_time = filetime_to_i64(fd.ftLastWriteTime);
        e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out.push_back(std::move(e));
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return true;
}

bool directory_exists(const std::string &dir) noexcept
{
    const DWORD a = ::GetFileAttributesW(widen(dir).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool create_dir_tree(const std::string &dir) noexcept
{
    if (dir.empty() || directory_exists(dir))
        return directory_exists(dir);
    // Create parents first.
    size_t slash = dir.find_last_of("\\/");
    if (slash != std::string::npos && slash > 2)
        create_dir_tree(dir.substr(0, slash));
    const std::wstring w = widen(dir);
    return ::CreateDirectoryW(w.c_str(), nullptr) || directory_exists(dir);
}

// Creates `dir` with a DACL that grants only the current user. Returns true only when the directory
// exists and that access list was applied; false when it could not be (the caller then refuses an
// executable-side recovery folder, which would otherwise be world-readable in a shared install).
bool create_dir_user_only(const std::string &dir) noexcept
{
    if (!create_dir_tree(dir))
        return false;

    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD need = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &need);
    std::vector<uint8_t> buf(need);
    bool ok = need && ::GetTokenInformation(token, TokenUser, buf.data(), need, &need);
    ::CloseHandle(token);
    if (!ok)
        return false;
    PSID sid = reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid;

    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = GENERIC_ALL;
    ea.grfAccessMode = SET_ACCESS;
    ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);

    PACL dacl = nullptr;
    bool applied = false;
    if (::SetEntriesInAclW(1, &ea, nullptr, &dacl) == ERROR_SUCCESS && dacl)
    {
        applied = ::SetNamedSecurityInfoW(const_cast<LPWSTR>(widen(dir).c_str()), SE_FILE_OBJECT,
                                          DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                                          nullptr, dacl, nullptr) == ERROR_SUCCESS;
        ::LocalFree(dacl);
    }
    return applied;
}

// Can a subfolder be created under dir? Probe by creating and removing a throwaway directory.
bool probe_writable(const std::string &dir) noexcept
{
    if (dir.empty() || !directory_exists(dir))
        return false;
    const std::string probe = detail::join(dir, ".pf_wtest");
    const std::wstring wp = widen(probe);
    ::RemoveDirectoryW(wp.c_str());
    if (!::CreateDirectoryW(wp.c_str(), nullptr))
        return false;
    ::RemoveDirectoryW(wp.c_str());
    return true;
}

// --- processes -------------------------------------------------------------------------------------

uint32_t current_pid() noexcept
{
    return ::GetCurrentProcessId();
}

uint32_t current_tid() noexcept
{
    return ::GetCurrentThreadId();
}

int64_t own_start_time() noexcept
{
    FILETIME create{}, exit{}, kernel{}, user{};
    if (::GetProcessTimes(::GetCurrentProcess(), &create, &exit, &kernel, &user))
        return filetime_to_i64(create);
    return 0;
}

// The creation time is exact on Windows, so there are no separate start ticks.
uint64_t own_start_ticks() noexcept
{
    return 0;
}

namespace
{
enum class ProcessState
{
    Ended,   // no such process, or the PID names a process with another start time
    Exiting, // the exit code is set; the process's handles may still be open while it ends
    Running,
    Unknown, // the process could not be opened (access denied) or its exit code could not be read
};

// The NT status behind a failed call's last error, read from ntdll; null where the export is missing
using LastNtStatusFn = LONG(NTAPI *)();
LastNtStatusFn last_nt_status_reader() noexcept
{
    static const LastNtStatusFn reader = reinterpret_cast<LastNtStatusFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlGetLastNtStatus"));
    return reader;
}

// STATUS_DELETE_PENDING: the file is marked for deletion and goes once its last handle closes
constexpr LONG kStatusDeletePending = LONG(0xC0000056);

// Whether the process `pid`, created at `start`, has ended, judged by the process alone. Counts nothing.
ProcessState process_state(uint32_t pid, int64_t start) noexcept
{
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        // Only "no such process" means it has ended
        return ::GetLastError() == ERROR_INVALID_PARAMETER ? ProcessState::Ended : ProcessState::Unknown;
    DWORD code = 0;
    const bool got = ::GetExitCodeProcess(h, &code) != 0;
    const int64_t cur = process_start_time(pid);
    ::CloseHandle(h);
    if (!got)
        return ProcessState::Unknown;
    // A process with a different creation time is a PID reuse: the original is dead.
    if (start != 0 && cur != 0 && cur != start)
        return ProcessState::Ended;
    return code != STILL_ACTIVE ? ProcessState::Exiting : ProcessState::Running;
}
} // namespace

bool process_is_dead(uint32_t pid, int64_t start, const std::string &pending_path) noexcept
{
    // The owner holds its pending file with write access for its whole life and shares no writing (open_pending), so
    // a read that shares no writing opens the file only once the owner has ended. The file answers first, as its lock
    // does on Linux and macOS: a dead session whose PID now names a process this account may not open is still
    // collected, and an owner on another machine (a data directory on a network share) is never taken for a dead one.
    // Whether the fallback below counts what it cannot judge
    bool count_unknown = true;
    if (!pending_path.empty())
    {
        // Looked up before the open, so the lookup cannot overwrite the open's status
        const LastNtStatusFn last_nt_status = last_nt_status_reader();
        HANDLE file = ::CreateFileW(widen(pending_path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(file);
            return true;
        }
        const DWORD error = ::GetLastError();
        // Access denied also answers a file whose delete is pending, as it is while another launch deletes it
        const bool delete_pending = error == ERROR_ACCESS_DENIED && last_nt_status != nullptr &&
                                    last_nt_status() == kStatusDeletePending;
        if (error == ERROR_SHARING_VIOLATION)
        {
            // Held for writing: alive. Where the PID names no process or another one, another program holds the file,
            // and a later launch collects the marker once it is free. An owner that is ending still holds it.
            if (process_state(pid, start) == ProcessState::Ended)
                DBG_COUNT_LOAD("CRASH_MARKER_HELD_OWNER_GONE");
            return false;
        }
        // A file that is gone or being deleted was collected by another launch, or its name was deleted while its
        // owner holds it: the process decides, and nothing is counted, since no marker is left to show or delete
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || delete_pending)
            count_unknown = false;
        else
            DBG_COUNT_LOAD("CRASH_MARKER_FILE_UNKNOWN");
    }
    // The file gives no answer, so the process decides. One this account may not open is taken as alive, so its
    // marker is neither shown nor deleted.
    switch (process_state(pid, start))
    {
    case ProcessState::Ended:
    case ProcessState::Exiting:
        return true;
    case ProcessState::Running:
        return false;
    case ProcessState::Unknown:
        break;
    }
    if (count_unknown)
        DBG_COUNT_LOAD("CRASH_MARKER_PROCESS_UNKNOWN");
    return false;
}

bool is_same_process(uint32_t pid, int64_t start, uint64_t) noexcept
{
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    DWORD code = 0;
    FILETIME create{}, exit{}, kernel{}, user{};
    const bool alive = ::GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    const bool same = ::GetProcessTimes(h, &create, &exit, &kernel, &user) && filetime_to_i64(create) == start;
    ::CloseHandle(h);
    return alive && same;
}

bool end_process(uint32_t pid, int64_t start, uint64_t) noexcept
{
    HANDLE h = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return ::GetLastError() == ERROR_INVALID_PARAMETER; // no such process: it has ended
    // The creation time is read through the same handle, so a PID reused meanwhile is never ended.
    FILETIME create{}, exit{}, kernel{}, user{};
    DWORD code = 0;
    bool ended = false;
    if (::GetProcessTimes(h, &create, &exit, &kernel, &user))
    {
        if (filetime_to_i64(create) != start)
            ended = true; // the PID names another process now: the crashed one is gone
        else if (::GetExitCodeProcess(h, &code) && code != STILL_ACTIVE)
            ended = true;
        else
        {
            ::TerminateProcess(h, 1);
            ended = ::WaitForSingleObject(h, 5000) == WAIT_OBJECT_0;
        }
    }
    ::CloseHandle(h);
    return ended;
}

bool wait_process(ProcessHandle process, uint32_t timeout_ms) noexcept
{
    return ::WaitForSingleObject(process, timeout_ms) == WAIT_OBJECT_0;
}

// --- clocks and randomness -------------------------------------------------------------------------

int64_t boot_time() noexcept
{
    FILETIME now{};
    ::GetSystemTimeAsFileTime(&now);
    const int64_t n = filetime_to_i64(now);
    const int64_t uptime_100ns = (int64_t) ::GetTickCount64() * 10000;
    return n - uptime_100ns;
}

int64_t logon_time() noexcept
{
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    int64_t logon = 0;
    if (::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfo, &buffer, &bytes))
    {
        // LogonTime is a FILETIME held in a LARGE_INTEGER
        if (buffer != nullptr && bytes >= sizeof(WTSINFOW))
            logon = reinterpret_cast<const WTSINFOW *>(buffer)->LogonTime.QuadPart;
        if (buffer != nullptr)
            ::WTSFreeMemory(buffer);
    }
    // A failed query and a zero both leave the marker rule to the boot time alone
    if (logon <= 0)
    {
        DBG_COUNT_LOAD("CRASH_LOGON_TIME_UNREAD");
        return 0;
    }
    return logon;
}

int64_t monotonic_tick() noexcept
{
    LARGE_INTEGER t;
    ::QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void sleep_ms(uint32_t ms) noexcept
{
    ::Sleep(ms);
}

void utc_from_unix(int64_t seconds, uint16_t out[6]) noexcept
{
    const uint64_t ticks = (uint64_t(seconds) + 11644473600ull) * 10000000ull;
    FILETIME ft{};
    ft.dwHighDateTime = DWORD(ticks >> 32);
    ft.dwLowDateTime = DWORD(ticks & 0xFFFFFFFFu);
    SYSTEMTIME st{};
    ::FileTimeToSystemTime(&ft, &st);
    out[0] = st.wYear;
    out[1] = st.wMonth;
    out[2] = st.wDay;
    out[3] = st.wHour;
    out[4] = st.wMinute;
    out[5] = st.wSecond;
}

uint64_t random_seed() noexcept
{
    uint64_t seed = 0;
    if (::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&seed), sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG) ==
            0 &&
        seed != 0)
        return seed;
    LARGE_INTEGER t{};
    ::QueryPerformanceCounter(&t);
    return uint64_t(t.QuadPart) ^ (uint64_t(::GetCurrentProcessId()) << 32) ^ ::GetTickCount64() ^
           reinterpret_cast<uint64_t>(&seed);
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

// --- Application Error event (event 1000) ----------------------------------------------------------

namespace detail
{

namespace
{

// The few entities EvtRender writes into a value.
std::string xml_unescape(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] != '&')
        {
            out += s[i];
            continue;
        }
        static const struct
        {
            const char *entity;
            char ch;
        } entities[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
        bool matched = false;
        for (const auto &e : entities)
        {
            const size_t n = std::strlen(e.entity);
            if (s.compare(i, n, e.entity) == 0)
            {
                out += e.ch;
                i += n - 1;
                matched = true;
                break;
            }
        }
        if (!matched)
            out += '&';
    }
    return out;
}

// "0x1a2b" or "6699" as a number; false when it is neither.
bool parse_number(const std::string &s, uint64_t &v)
{
    v = 0;
    size_t i = 0;
    const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    if (hex)
        i = 2;
    if (i >= s.size())
        return false;
    for (; i < s.size(); ++i)
    {
        const char c = s[i];
        int d = -1;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (hex && c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (hex && c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        if (d < 0)
            return false;
        v = v * (hex ? 16 : 10) + uint64_t(d);
    }
    return true;
}

} // namespace

bool match_application_error_xml(std::string_view xml, uint32_t pid, int64_t start_time, std::string &values)
{
    values.clear();
    // The fields of event 1000 in their order, for an event that renders them without names.
    static const char *positional[] = {
        "AppName",         "AppVersion",    "AppTimeStamp",       "ModuleName",      "ModuleVersion",
        "ModuleTimeStamp", "ExceptionCode", "FaultingOffset",     "ProcessId",       "ProcessCreationTime",
        "AppPath",         "ModulePath",    "IntegratorReportId", "PackageFullName", "PackageRelativeAppId"};
    std::vector<std::pair<std::string, std::string>> fields;
    for (size_t pos = xml.find("<Data"); pos != std::string_view::npos; pos = xml.find("<Data", pos + 5))
    {
        const size_t tag_end = xml.find('>', pos);
        if (tag_end == std::string_view::npos)
            break;
        std::string_view tag = xml.substr(pos, tag_end - pos);
        if (tag.size() > 5 && tag[5] != ' ' && tag[5] != '/') // <DataItem> and the like
            continue;
        std::string name;
        if (const size_t at = tag.find("Name="); at != std::string_view::npos && at + 6 <= tag.size())
        {
            const char quote = tag[at + 5];
            const size_t close = tag.find(quote, at + 6);
            if (close != std::string_view::npos)
                name.assign(tag.substr(at + 6, close - at - 6));
        }
        std::string value;
        if (tag.back() != '/') // <Data .../> is empty
        {
            const size_t value_end = xml.find("</Data>", tag_end);
            if (value_end == std::string_view::npos)
                break;
            value = xml_unescape(xml.substr(tag_end + 1, value_end - tag_end - 1));
        }
        if (name.empty() && fields.size() < sizeof(positional) / sizeof(positional[0]))
            name = positional[fields.size()];
        fields.emplace_back(std::move(name), std::move(value));
    }

    bool pid_matches = false, time_matches = start_time == 0;
    for (const auto &[name, value] : fields)
    {
        uint64_t v = 0;
        if (name == "ProcessId" && parse_number(value, v))
            pid_matches = v == pid;
        else if (name == "ProcessCreationTime" && start_time != 0 && parse_number(value, v))
            time_matches = int64_t(v) == start_time;
    }
    if (!pid_matches || !time_matches)
        return false;

    // The directory paths name the user's folders; the file names are kept.
    for (const auto &[name, value] : fields)
    {
        if (name.empty() || value.empty() || (name.size() >= 4 && name.compare(name.size() - 4, 4, "Path") == 0))
            continue;
        values += name;
        values += ": ";
        values += value;
        values += '\n';
    }
    return true;
}

} // namespace detail

bool read_application_error_values(uint32_t pid, int64_t start_time, std::string &values)
{
    values.clear();
    HMODULE wevt = ::LoadLibraryExW(L"wevtapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wevt)
        return false;
    using EvtQueryFn = EVT_HANDLE(WINAPI *)(EVT_HANDLE, LPCWSTR, LPCWSTR, DWORD);
    using EvtNextFn = BOOL(WINAPI *)(EVT_HANDLE, DWORD, EVT_HANDLE *, DWORD, DWORD, PDWORD);
    using EvtRenderFn = BOOL(WINAPI *)(EVT_HANDLE, EVT_HANDLE, DWORD, DWORD, PVOID, PDWORD, PDWORD);
    using EvtCloseFn = BOOL(WINAPI *)(EVT_HANDLE);
    auto EvtQuery = (EvtQueryFn)::GetProcAddress(wevt, "EvtQuery");
    auto EvtNext = (EvtNextFn)::GetProcAddress(wevt, "EvtNext");
    auto EvtRender = (EvtRenderFn)::GetProcAddress(wevt, "EvtRender");
    auto EvtClose = (EvtCloseFn)::GetProcAddress(wevt, "EvtClose");
    if (!EvtQuery || !EvtNext || !EvtRender || !EvtClose)
    {
        ::FreeLibrary(wevt);
        return false;
    }

    // Application Error events of the last 30 days, newest first; the process id and its creation time in the
    // event's own fields decide which one is this process's.
    const wchar_t *query = L"*[System[Provider[@Name='Application Error'] and (EventID=1000) and "
                           L"TimeCreated[timediff(@SystemTime) <= 2592000000]]]";
    EVT_HANDLE results = EvtQuery(nullptr, L"Application", query, 0x1 | 0x200); // ChannelPath | ReverseDirection
    if (!results)
    {
        ::FreeLibrary(wevt);
        return false;
    }

    bool found = false;
    EVT_HANDLE events[16];
    DWORD returned = 0;
    const int EvtRenderEventXml = 1;
    // Bounded, so a bare marker at start-up cannot stall the UI thread walking 30 days of events: the
    // crash we want is among the newest (reverse order), and EvtNext never blocks longer than 2 s.
    int scanned = 0;
    while (!found && scanned < 400 && EvtNext(results, 16, events, 2000, 0, &returned))
    {
        for (DWORD i = 0; i < returned; ++i)
        {
            ++scanned;
            if (!found)
            {
                DWORD used = 0, props = 0;
                EvtRender(nullptr, events[i], EvtRenderEventXml, 0, nullptr, &used, &props);
                if (used)
                {
                    std::wstring xml(used / sizeof(wchar_t), L'\0');
                    if (EvtRender(nullptr, events[i], EvtRenderEventXml, used, xml.data(), &used, &props))
                        found = detail::match_application_error_xml(narrow(xml), pid, start_time, values);
                }
            }
            EvtClose(events[i]);
        }
        returned = 0;
    }
    EvtClose(results);
    ::FreeLibrary(wevt);
    return found;
}

// --- out-of-process dump ---------------------------------------------------------------------------

bool write_dump_of_process(uint32_t pid, uint32_t tid, uint64_t exception_pointers_address, const std::string &dmp_path,
                           std::string &error, int64_t expected_start, bool referenced_memory)
{
    HMODULE dbgcore = ::LoadLibraryExW(L"dbgcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE dbghelp = ::LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    // Every return frees both libraries, the early ones included.
    auto fail = [&](const char *why)
    {
        error = why;
        if (dbghelp)
            ::FreeLibrary(dbghelp);
        if (dbgcore)
            ::FreeLibrary(dbgcore);
        return false;
    };
    HMODULE src = dbghelp ? dbghelp : dbgcore;
    if (!src)
        return fail("dbghelp.dll not found in System32");
    using MiniDumpWriteDumpFn = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                               PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    auto write = (MiniDumpWriteDumpFn)::GetProcAddress(src, "MiniDumpWriteDump");
    if (!write && dbgcore)
        write = (MiniDumpWriteDumpFn)::GetProcAddress(dbgcore, "MiniDumpWriteDump");
    if (!write)
        return fail("MiniDumpWriteDump not found");

    HANDLE proc = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!proc)
        return fail("cannot open the crashed process");
    // Check the creation time through this one handle, so a PID reused between the caller's check and here
    // is never dumped as the crashed process.
    if (expected_start != 0)
    {
        FILETIME create{}, exit{}, kernel{}, user{};
        if (!::GetProcessTimes(proc, &create, &exit, &kernel, &user) || filetime_to_i64(create) != expected_start)
        {
            ::CloseHandle(proc);
            return fail("the process id has been reused");
        }
    }
    HANDLE file = ::CreateFileW(widen(dmp_path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        ::CloseHandle(proc);
        return fail("cannot create the dump file");
    }

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = tid;
    mei.ExceptionPointers = reinterpret_cast<PEXCEPTION_POINTERS>(exception_pointers_address);
    mei.ClientPointers = TRUE;
    // No MiniDumpWithUnloadedModules: it carries unloaded third-party DLL paths (the user's directory
    // names), which the text report deliberately leaves out. Stacks, registers and the loaded module list, and on
    // request the memory the stacks point at.
    const MINIDUMP_TYPE type = (MINIDUMP_TYPE) (MiniDumpNormal | MiniDumpWithThreadInfo |
                                                (referenced_memory ? MiniDumpWithIndirectlyReferencedMemory : 0));
    const BOOL ok = write(proc, pid, file, type, exception_pointers_address ? &mei : nullptr, nullptr, nullptr);
    if (!ok)
    {
        // MiniDumpWriteDump reports an HRESULT through the last error
        char why[64];
        std::snprintf(why, sizeof(why), "MiniDumpWriteDump failed, error 0x%08lx", (unsigned long) ::GetLastError());
        error = why;
    }

    ::CloseHandle(file);
    ::CloseHandle(proc);
    if (dbghelp)
        ::FreeLibrary(dbghelp);
    if (dbgcore)
        ::FreeLibrary(dbgcore);
    return ok != FALSE;
}

} // namespace Luminary::crash

#endif // _WIN32
