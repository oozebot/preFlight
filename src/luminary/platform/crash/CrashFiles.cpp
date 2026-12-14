///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The folder side of the crash report, the same on every platform: the place rule for the crash and recovery
// folders and the restart notice's text and file. None of this runs on the no-allocation crash path: everything
// here runs in a healthy process (install, the recovering UI thread, the restarted instance, or a later launch),
// so it may allocate; the file and folder calls go through os::.

#include "CrashFilesInternal.hpp"
#include "CrashOs.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>

namespace Luminary::crash
{

namespace detail
{

std::string join(const std::string &dir, const std::string &leaf) noexcept
{
    if (dir.empty())
        return leaf;
    char last = dir.back();
    if (last == '\\' || last == '/')
        return dir + leaf;
    return dir + os::path_separator() + leaf;
}

} // namespace detail

namespace
{

bool has_suffix_ci(const std::string &s, const char *suffix) noexcept
{
    const size_t n = std::strlen(suffix);
    if (s.size() < n)
        return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower((unsigned char) s[s.size() - n + i]) != std::tolower((unsigned char) suffix[i]))
            return false;
    return true;
}

} // namespace

namespace detail
{

std::string choose_folder(const std::string &exe_dir, const std::string &data_dir, const char *sub,
                          bool (*writable)(const std::string &))
{
    if (!exe_dir.empty() && writable(exe_dir))
        return join(exe_dir, sub);
    return join(data_dir, sub);
}

namespace
{
std::string g_exe_dir;
std::string g_data_dir;
// Whether the crash and recovery folders go beside the executable, decided once in set_folder_roots(), so every file
// of one crash lands in the same folder even when a later probe would answer otherwise
bool g_exe_dir_writable = false;

bool exe_dir_writable(const std::string &)
{
    return g_exe_dir_writable;
}
} // namespace

void set_folder_roots(const std::string &exe_dir, const std::string &data_dir)
{
    g_exe_dir = exe_dir;
    g_data_dir = data_dir;
    g_exe_dir_writable = !exe_dir.empty() && os::probe_writable(exe_dir);
}

const std::string &exe_dir_root()
{
    return g_exe_dir;
}
const std::string &data_dir_root()
{
    return g_data_dir;
}

} // namespace detail

std::string crash_folder(bool create)
{
    const std::string dir = detail::choose_folder(detail::exe_dir_root(), detail::data_dir_root(), "crashdump",
                                                  &detail::exe_dir_writable);
    if (create)
        os::create_dir_tree(dir);
    return dir;
}

std::string recovery_folder(bool create)
{
    const bool exe_ok = !detail::exe_dir_root().empty() && detail::exe_dir_writable(detail::exe_dir_root());
    std::string dir = detail::join(exe_ok ? detail::exe_dir_root() : detail::data_dir_root(), "recovery");
    if (create)
    {
        const bool acl_applied = os::create_dir_user_only(dir);
        if (exe_ok && !acl_applied)
        {
            // A folder beside a shared executable without the per-user access list would expose the user's
            // project to other accounts: fall back to the per-user data directory, where the OS already
            // restricts access.
            DBG_COUNT_LOAD("CRASH_RECOVERY_ACL_FAILED");
            dir = detail::join(detail::data_dir_root(), "recovery");
            os::create_dir_tree(dir);
        }
    }
    return dir;
}

namespace detail
{

namespace
{
// The recovery renames its copy into place less than 180 s (its deadline) after the time in the copy's name; one more
// minute is allowed to spare
constexpr int64_t kCopyWriteSeconds = 240;
} // namespace

bool recovery_copy_prunable(std::string_view name, int64_t write_time)
{
    constexpr std::string_view end = ").3mf";
    constexpr size_t stamp_len = 19; // YYYY-MM-DD HH-MM-SS
    if (name.size() < stamp_len + end.size() || name.substr(name.size() - end.size()) != end)
        return false;
    const std::string_view stamp = name.substr(name.size() - end.size() - stamp_len, stamp_len);
    if (stamp[4] != '-' || stamp[7] != '-' || stamp[10] != ' ' || stamp[13] != '-' || stamp[16] != '-')
        return false;
    // The digits at `at`, or -1 when one of them is not a digit
    auto number = [&stamp](size_t at, size_t len)
    {
        int value = 0;
        for (size_t i = at; i < at + len; ++i)
        {
            if (stamp[i] < '0' || stamp[i] > '9')
                return -1;
            value = value * 10 + (stamp[i] - '0');
        }
        return value;
    };
    const int fields[6] = {number(0, 4), number(5, 2), number(8, 2), number(11, 2), number(14, 2), number(17, 2)};
    for (const int field : fields)
        if (field < 0)
            return false;
    // The stamp is local time; mktime applies the summer time rule of that date
    std::tm local{};
    local.tm_year = fields[0] - 1900;
    local.tm_mon = fields[1] - 1;
    local.tm_mday = fields[2];
    local.tm_hour = fields[3];
    local.tm_min = fields[4];
    local.tm_sec = fields[5];
    local.tm_isdst = -1;
    const std::time_t stamped = std::mktime(&local);
    if (stamped == std::time_t(-1))
        return false;
    // The last write in seconds since 1970, from FILETIME units
    const int64_t written = write_time / 10000000 - 11644473600;
    return written <= int64_t(stamped) + kCopyWriteSeconds;
}

} // namespace detail

// --- restart notice --------------------------------------------------------------------------------

namespace detail
{

namespace
{

// A value is written with each '%', tab, carriage return and line feed as %25, %09, %0D and %0A, so a path that holds
// any of them reads back whole; every other byte is written as it is
void kv(std::string &out, const char *key, const std::string &value)
{
    out += key;
    out += '\t';
    for (const char c : value)
    {
        switch (c)
        {
        case '%':
            out += "%25";
            break;
        case '\t':
            out += "%09";
            break;
        case '\r':
            out += "%0D";
            break;
        case '\n':
            out += "%0A";
            break;
        default:
            out += c;
            break;
        }
    }
    out += '\n';
}

// The value as it was before kv() wrote it. Only the four sequences kv() writes are read back; any other '%' is kept
// as it is, so a notice written before the escapes existed still reads its paths.
std::string unescape_value(std::string_view raw)
{
    std::string value;
    value.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i)
    {
        const std::string_view code = raw[i] == '%' ? raw.substr(i + 1, 2) : std::string_view();
        const char c = code == "25" ? '%' : code == "09" ? '\t' : code == "0D" ? '\r' : code == "0A" ? '\n' : '\0';
        if (c != '\0')
        {
            value += c;
            i += 2;
        }
        else
            value += raw[i];
    }
    return value;
}

void kv(std::string &out, const char *key, uint64_t value)
{
    kv(out, key, std::to_string(value));
}

} // namespace

void serialize_restart_notice(const RestartNotice &n, std::string &out)
{
    out.clear();
    out += "PFNOTICE1\n";
    kv(out, "kind", uint64_t((uint8_t) n.kind));
    kv(out, "crash_id", n.crash_id);
    kv(out, "crash_txt", n.crash_txt);
    kv(out, "crash_ini", n.crash_ini);
    kv(out, "crash_dmp", n.crash_dmp);
    // Only where the system's own report was copied in, so a notice without one keeps its form
    if (!n.crash_ips.empty())
        kv(out, "crash_ips", n.crash_ips);
    kv(out, "crash_folder", n.crash_folder);
    kv(out, "recovery_copy", n.recovery_copy);
    kv(out, "object_count", n.object_count);
    kv(out, "volume_count", n.volume_count);
    kv(out, "triangle_count", n.triangle_count);
    kv(out, "instance_count", n.instance_count);
    kv(out, "old_pid", uint64_t(n.old_pid));
    kv(out, "old_start_time", uint64_t(n.old_start_time));
    // Only where the platform has start ticks, so a notice without them keeps its form
    if (n.old_start_ticks != 0)
        kv(out, "old_start_ticks", n.old_start_ticks);
    kv(out, "fault_tid", uint64_t(n.fault_tid));
    kv(out, "exception_pointers", n.exception_pointers);
    kv(out, "signature", uint64_t(n.signature));
    kv(out, "original_project", n.original_project);
    // Only where a calibration was open, so the notice of an ordinary project keeps its form
    if (!n.calibration.empty())
        kv(out, "calibration", n.calibration);
    kv(out, "upload_file", n.upload_file);
    kv(out, "upload_printer", n.upload_printer);
}

bool parse_restart_notice(std::string_view text, RestartNotice &n, std::string &error)
{
    n = RestartNotice{};
    size_t pos = text.find('\n');
    if (pos == std::string_view::npos || text.substr(0, pos) != "PFNOTICE1")
    {
        error = "not a restart notice";
        return false;
    }
    bool have_txt = false, have_folder = false;
    for (size_t start = pos + 1; start < text.size();)
    {
        size_t eol = text.find('\n', start);
        if (eol == std::string_view::npos)
            eol = text.size();
        std::string_view line = text.substr(start, eol - start);
        start = eol + 1;
        if (line.empty())
            continue;
        size_t tab = line.find('\t');
        if (tab == std::string_view::npos)
        {
            error = "line without a separator";
            return false;
        }
        std::string_view key = line.substr(0, tab);
        const std::string_view raw = line.substr(tab + 1);
        if (raw.find('\t') != std::string_view::npos)
        {
            error = "value contains a tab";
            return false;
        }
        const std::string val = unescape_value(raw);
        auto as_u64 = [&](uint64_t &dst)
        {
            dst = 0;
            for (char c : val)
            {
                if (c < '0' || c > '9')
                    return false;
                dst = dst * 10 + uint64_t(c - '0');
            }
            return !val.empty();
        };
        uint64_t num = 0;
        if (key == "kind")
        {
            if (as_u64(num) && num <= 2)
                n.kind = ProcessKind(uint8_t(num));
        }
        else if (key == "crash_id")
        {
            // Empty when the crash's ID is unknown; otherwise it must have the XXXX-XXXX form.
            if (!val.empty() && !is_crash_id(val))
            {
                error = "malformed crash id";
                return false;
            }
            n.crash_id.assign(val);
        }
        else if (key == "crash_txt")
        {
            n.crash_txt.assign(val);
            have_txt = !val.empty();
        }
        else if (key == "crash_ini")
            n.crash_ini.assign(val);
        else if (key == "crash_dmp")
            n.crash_dmp.assign(val);
        else if (key == "crash_ips")
            n.crash_ips.assign(val);
        else if (key == "crash_folder")
        {
            n.crash_folder.assign(val);
            have_folder = !val.empty();
        }
        else if (key == "recovery_copy")
            n.recovery_copy.assign(val);
        else if (key == "object_count")
            as_u64(n.object_count);
        else if (key == "volume_count")
            as_u64(n.volume_count);
        else if (key == "triangle_count")
            as_u64(n.triangle_count);
        else if (key == "instance_count")
            as_u64(n.instance_count);
        else if (key == "old_pid" && as_u64(num))
            n.old_pid = uint32_t(num);
        else if (key == "old_start_time" && as_u64(num))
            n.old_start_time = int64_t(num);
        else if (key == "old_start_ticks" && as_u64(num))
            n.old_start_ticks = num;
        else if (key == "fault_tid" && as_u64(num))
            n.fault_tid = uint32_t(num);
        else if (key == "exception_pointers")
            as_u64(n.exception_pointers);
        else if (key == "signature" && as_u64(num))
            n.signature = uint32_t(num);
        else if (key == "original_project")
            n.original_project.assign(val);
        else if (key == "calibration")
            n.calibration.assign(val);
        else if (key == "upload_file")
            n.upload_file.assign(val);
        else if (key == "upload_printer")
            n.upload_printer.assign(val);
    }
    if (!have_txt || !have_folder)
    {
        error = "missing the report file or its folder";
        return false;
    }
    return true;
}

} // namespace detail

bool write_restart_notice(const std::string &path, const RestartNotice &notice)
{
    std::string text;
    detail::serialize_restart_notice(notice, text);
    return os::write_text_file(path, text.data(), text.size(), /*flush_to_disk*/ true);
}

bool read_restart_notice(const std::string &path, RestartNotice &notice, std::string &error)
{
    // Read only while no other process writes it
    std::string text;
    switch (os::read_file(path, 1, 64 * 1024, /*writer_may_hold*/ false, text))
    {
    case os::ReadStatus::Ok:
        break;
    case os::ReadStatus::CannotOpen:
        error = "cannot open the restart notice";
        return false;
    case os::ReadStatus::BadSize:
        error = "restart notice has an implausible size";
        return false;
    case os::ReadStatus::CannotRead:
        error = "cannot read the restart notice";
        return false;
    }
    if (!detail::parse_restart_notice(text, notice, error))
        return false;

    // Validation: the crash folder is a directory, and the recovery copy, when present, is a .3mf in
    // one of the two recovery places.
    if (!os::directory_exists(notice.crash_folder))
    {
        error = "the crash folder is not a directory";
        return false;
    }
    if (!notice.recovery_copy.empty())
    {
        if (!has_suffix_ci(notice.recovery_copy, ".3mf"))
        {
            error = "the recovery copy is not a .3mf";
            return false;
        }
    }
    return true;
}

} // namespace Luminary::crash
