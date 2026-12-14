///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The pending-file protocol, the same on every platform: the per-process marker file that doubles as the session
// marker, the crash-path write into it, and the next-launch collection, move and seen-marking. The only part that
// runs on the no-allocation crash path is write_report_to_pending / set_pending_state / reset_pending_to_header,
// which call only the os:: pending-file calls on the pre-opened file. Where the system writes its own crash report
// (macOS), the debt records that the crash folder still owes a copy of it, and their collection, live here too.

#include "CrashFilesInternal.hpp"
#include "CrashCore.hpp"
#include "CrashOs.hpp"
#include "CrashState.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary::crash
{

using detail::join;

namespace
{

constexpr const char *kReportMarker = "\n---REPORT---\n";
constexpr const char *kIniMarker = "\n---INI---\n";

// The system's own report copied in, crash-<ID>.ips, and the debt that says it is still owed, crash-<ID>.ips-pending
constexpr const char *kSystemReportExt = ".ips";
constexpr const char *kSystemReportDebtExt = ".ips-pending";
constexpr size_t kCrashBaseLen = 15; // crash-<ID>

constexpr int64_t kFiletimePerSecond = 10000000;     // FILETIME counts 100 ns
constexpr int64_t kFiletimeUnixOffset = 11644473600; // seconds from 1601 to 1970
// A debt not paid within this time is given up: the system wrote no report of that death, or removed it unread
constexpr int64_t kSystemReportDebtMaxAge = int64_t(7) * 24 * 3600 * kFiletimePerSecond;

int64_t unix_from_filetime(int64_t filetime) noexcept
{
    return filetime / kFiletimePerSecond - kFiletimeUnixOffset;
}

int64_t filetime_now() noexcept
{
    return (int64_t(std::time(nullptr)) + kFiletimeUnixOffset) * kFiletimePerSecond;
}

// The folder (with its trailing separator) and the crash ID of a crash's report, <folder>crash-<ID>.txt; false for
// any other path
bool split_report_path(const std::string &txt_path, std::string &folder, std::string &id)
{
    const size_t cut = txt_path.find_last_of(os::path_separator() == '\\' ? "\\/" : "/");
    const std::string_view leaf = std::string_view(txt_path).substr(cut == std::string::npos ? 0 : cut + 1);
    if (leaf.size() != kCrashBaseLen + 4 || leaf.substr(0, 6) != "crash-" || leaf.substr(kCrashBaseLen) != ".txt" ||
        !is_crash_id(leaf.substr(6, 9)))
        return false;
    folder = cut == std::string::npos ? std::string() : txt_path.substr(0, cut + 1);
    id.assign(leaf.substr(6, 9));
    return true;
}

// The fields of a debt, "pid=", "start=" and "fault=" lines; false when one is missing
bool parse_system_report_debt(const std::string &text, uint32_t &pid, int64_t &start, int64_t &fault)
{
    const std::string lines = "\n" + text;
    auto field = [&lines](const char *key, int64_t &dst)
    {
        const std::string k = std::string("\n") + key + "=";
        size_t pos = lines.find(k);
        if (pos == std::string::npos)
            return false;
        dst = 0;
        bool any = false;
        for (pos += k.size(); pos < lines.size() && lines[pos] >= '0' && lines[pos] <= '9'; ++pos)
        {
            dst = dst * 10 + (lines[pos] - '0');
            any = true;
        }
        return any;
    };
    int64_t pid_value = 0;
    if (!field("pid", pid_value) || !field("start", start) || !field("fault", fault))
        return false;
    pid = uint32_t(pid_value);
    return true;
}

// A process that ended itself after a caught C++ exception (the report's code 0xe06d7363) did not end by its fault,
// so the system wrote no report of its end
bool ended_by_caught_exception(const std::string &report)
{
    constexpr const char *line = "exception: 0xe06d7363";
    return report.rfind(line, 0) == 0 || report.find(std::string("\n") + line) != std::string::npos;
}

} // namespace

namespace detail
{

std::string new_crash_id()
{
    const int64_t tick = os::monotonic_tick();
    char id[10];
    make_crash_id(os::random_seed(), uint64_t(tick), os::current_pid(), os::current_tid(), id);
    return id;
}

os::FileHandle open_pending_file(ProcessKind kind, const std::string &data_dir, int64_t start_time, uint32_t pid,
                                 std::string &path_out) noexcept
{
    // The data directory must exist before the open; create it recursively.
    os::create_dir_tree(data_dir);
    char leaf[64];
    // The creation time is in the name, so a process that reuses a dead one's PID opens its own file
    // (created anew) and never wipes the dead process's unseen report.
    std::snprintf(leaf, sizeof(leaf), "pending-%u-%lld.crash", pid, (long long) start_time);
    path_out = join(data_dir, leaf);

    const os::FileHandle h = os::open_pending(path_out);
    if (h == os::invalid_file())
        return h;

    char header[256];
    const int n = std::snprintf(header, sizeof(header), "PFCRASH1%c\nid=%s\nkind=%u\npid=%u\nstart=%lld\n", kStateOpen,
                                kIdPlaceholder, unsigned((uint8_t) kind), pid, (long long) start_time);
    os::append(h, header, size_t(n));
    os::flush(h);
    return h;
}

void set_pending_state(os::FileHandle handle, char state) noexcept
{
    if (handle == os::invalid_file())
        return;
    // Rewritten in place; the next append still goes to the end.
    os::pwrite_all(handle, kStateOffset, &state, 1);
}

bool write_report_to_pending(os::FileHandle handle, const char *crash_id, const char *report, size_t report_len,
                             const char *ini, size_t ini_len) noexcept
{
    if (handle == os::invalid_file())
        return false;
    // The ID first, so a file that holds a report always names it.
    if (crash_id && std::strlen(crash_id) == 9)
        os::pwrite_all(handle, kIdOffset, crash_id, 9);
    os::append(handle, kReportMarker, std::strlen(kReportMarker));
    os::append(handle, report, report_len);
    if (ini && ini_len)
    {
        os::append(handle, kIniMarker, std::strlen(kIniMarker));
        os::append(handle, ini, ini_len);
    }
    os::flush(handle);
    set_pending_state(handle, kStateReport);
    return true;
}

bool reset_pending_to_header(os::FileHandle handle) noexcept
{
    if (handle == os::invalid_file())
        return false;
    // The header is a few short text lines and the report marker follows it directly.
    char head[512];
    size_t read = 0;
    if (!os::pread(handle, 0, head, sizeof(head) - 1, read) || read < 10)
        return false;
    head[read] = '\0';
    const char *marker = std::strstr(head, kReportMarker);
    if (marker == nullptr)
        return false;
    const bool cut = os::truncate(handle, uint64_t(marker - head));
    // The cut report's ID goes with it, so a later marker is never named after the handled fault.
    if (read >= kIdOffset + 9 && std::memcmp(head + kStateOffset + 1, "\nid=", 4) == 0)
        os::pwrite_all(handle, kIdOffset, kIdPlaceholder, 9);
    set_pending_state(handle, kStateOpen); // also leaves the pointer at the end
    os::flush(handle);
    return cut;
}

} // namespace detail

namespace
{

// A parsed pending file on disk.
struct Parsed
{
    bool ok = false;
    char state = 'o';
    ProcessKind kind = ProcessKind::Gui;
    uint32_t pid = 0;
    int64_t start = 0;
    std::string crash_id; // empty while the header holds the placeholder
    std::string full;     // the whole file text
};

Parsed read_pending(const std::string &path)
{
    Parsed p;
    // A live process's file is open for writing by its owner
    if (os::read_file(path, 10, 2 * 1024 * 1024, /*writer_may_hold*/ true, p.full) != os::ReadStatus::Ok)
        return p;
    if (p.full.size() < 10 || p.full.compare(0, 8, "PFCRASH1") != 0)
        return p;
    p.state = p.full[detail::kStateOffset];

    auto field = [&](const char *key, int64_t &dst)
    {
        const std::string k = std::string("\n") + key + "=";
        size_t pos = p.full.find(k);
        if (pos == std::string::npos)
            return false;
        pos += k.size();
        dst = 0;
        bool any = false;
        for (; pos < p.full.size() && p.full[pos] >= '0' && p.full[pos] <= '9'; ++pos)
        {
            dst = dst * 10 + (p.full[pos] - '0');
            any = true;
        }
        return any;
    };
    int64_t kind = 0, pid = 0, start = 0;
    field("kind", kind);
    const bool have_pid = field("pid", pid);
    field("start", start);
    p.kind = kind <= 2 ? ProcessKind(uint8_t(kind)) : ProcessKind::Gui;
    p.pid = (uint32_t) pid;
    p.start = start;
    // The ID lives in the header, before any report text.
    const size_t header_end = p.full.find(kReportMarker);
    const size_t id_at = p.full.find("\nid=");
    if (id_at != std::string::npos && (header_end == std::string::npos || id_at < header_end) &&
        id_at + 4 + 9 <= p.full.size())
    {
        const std::string id = p.full.substr(id_at + 4, 9);
        if (is_crash_id(id))
            p.crash_id = id;
    }
    p.ok = have_pid;
    return p;
}

// The file holds a report: its state says so, or the report marker is present although the state byte
// was never flipped (the process ended between the two writes).
bool report_written(const Parsed &p)
{
    if (p.state == detail::kStateReport || p.state == detail::kStateCopied)
        return true;
    return p.full.find(kReportMarker) != std::string::npos;
}

// The report's header, its lines up to the first blank one, holds `whole_line` (the drawing or the foreign thread line)
bool report_header_has(const Parsed &p, const char *whole_line)
{
    const size_t report = p.full.find(kReportMarker);
    if (report == std::string::npos)
        return false;
    const size_t start = report + std::strlen(kReportMarker) - 1; // the marker's last line break starts the header
    const size_t header_end = p.full.find("\n\n", start);
    const size_t line = p.full.find(std::string("\n") + whole_line + "\n", start);
    return line != std::string::npos && (header_end == std::string::npos || line < header_end);
}

void set_state_on_disk(const std::string &path, char state) noexcept
{
    os::write_in_place(path, detail::kStateOffset, &state, 1);
}

} // namespace

namespace detail
{

void prune_crash_folder(const std::string &folder, size_t keep_sets, size_t keep_guard_reports)
{
    std::vector<os::DirEntry> entries;
    if (!os::list_dir(folder, "crash-*", entries))
        return;
    struct File
    {
        std::string id;
        std::string name;
        int64_t time;
        bool guard;
    };
    std::vector<File> files;
    for (const os::DirEntry &entry : entries)
    {
        if (entry.is_dir)
            continue;
        const std::string &name = entry.name;
        // crash-<ID> followed by '.' or '-': a file of that crash's set
        if (name.size() < 16 || !is_crash_id(std::string_view(name).substr(6, 9)) ||
            (name[15] != '.' && name[15] != '-'))
            continue;
        // crash-<ID>-guard followed by '.': a file of a guard report
        const std::string guard_base = crash_file_base(std::string_view(name).substr(6, 9), /*guard*/ true);
        const bool guard = name.size() > guard_base.size() && name.compare(0, guard_base.size(), guard_base) == 0 &&
                           name[guard_base.size()] == '.';
        files.push_back({name.substr(6, 9), name, entry.write_time, guard});
    }

    // Real crash sets and guard reports are counted apart, so neither evicts the other
    for (const bool guard : {false, true})
    {
        // A set's age is its newest file's.
        std::vector<std::pair<int64_t, std::string>> sets;
        for (const File &f : files)
        {
            if (f.guard != guard)
                continue;
            auto it = std::find_if(sets.begin(), sets.end(), [&](const auto &s) { return s.second == f.id; });
            if (it == sets.end())
                sets.emplace_back(f.time, f.id);
            else if (f.time > it->first)
                it->first = f.time;
        }
        const size_t keep = guard ? keep_guard_reports : keep_sets;
        if (sets.size() <= keep)
            continue;
        std::sort(sets.begin(), sets.end(), [](const auto &a, const auto &b)
                  { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (size_t i = keep; i < sets.size(); ++i)
            for (const File &f : files)
                if (f.guard == guard && f.id == sets[i].second)
                    os::remove(join(folder, f.name));
    }
}

int64_t trusted_logon_time(int64_t logon, int64_t own_start)
{
    if (logon <= 0)
        return 0;
    // This process runs in that session, so it cannot have started before its logon: such a value is wrong. An unknown
    // start (0) is earlier than any logon, so it is refused the same way.
    if (logon > own_start)
    {
        DBG_COUNT_LOAD("CRASH_LOGON_TIME_AFTER_START");
        return 0;
    }
    return logon;
}

} // namespace detail

namespace
{

// A report whose notice was shown at an earlier launch while the crash folder could not take it: moved now without
// a notice, and given up once its pending file, last written when it was marked, has waited kShownReportMaxAge
void move_shown_report(PendingCrash pending, int64_t marked_at)
{
    // The mark moved the file's time past the process's end; its start is at or before it
    pending.write_time = pending.start_time;
    if (!move_pending_to_crash_folder(pending).empty())
    {
        mark_seen(pending);
        return;
    }
    if (filetime_now() - marked_at <= detail::kShownReportMaxAge)
        return;
    DBG_COUNT_LOAD("CRASH_PENDING_REPORT_EXPIRED");
    if (!os::remove(pending.path))
        set_state_on_disk(pending.path, detail::kStateSeen);
}

std::vector<PendingCrash> collect_pending_markers(ProcessKind kind)
{
    std::vector<PendingCrash> out;
    std::vector<os::DirEntry> entries;
    if (!os::list_dir(detail::data_dir_root(), "pending-*.crash", entries))
        return out;
    const int64_t boot = os::boot_time();
    const uint32_t own_pid = os::current_pid();
    const int64_t own_start = os::own_start_time();
    // Read when the first marker with no report needs it; -1 until then
    int64_t logon = -1;
    for (const os::DirEntry &entry : entries)
    {
        const std::string path = join(detail::data_dir_root(), entry.name);
        Parsed p = read_pending(path);
        // This process's own file has its PID and its start: a dead process that had the same PID is still collected
        if (!p.ok || (p.pid == own_pid && p.start == own_start))
            continue;
        // Console reports are collected by the console (which moves them into the crash folder) and never
        // reach a GUI notice; the GUI collects GUI and viewer files.
        if ((p.kind == ProcessKind::Console) != (kind == ProcessKind::Console))
            continue;
        if (p.state == detail::kStateSeen)
            continue;
        if (!os::process_is_dead(p.pid, p.start, path))
            continue;
        // A clean exit left an "exiting" marker, an end from outside an "ended by request" or a "display lost" one;
        // with no report it is just that, so delete it silently. With a report, a fault wrote one: show it like any
        // other.
        const bool ended_from_outside = p.state == detail::kStateEndedByRequest || p.state == detail::kStateDisplayLost;
        if ((p.state == detail::kStateExiting || ended_from_outside) && !report_written(p))
        {
            if (p.state == detail::kStateEndedByRequest)
                DBG_COUNT_LOAD("CRASH_MARKER_ENDED_BY_REQUEST");
            else if (p.state == detail::kStateDisplayLost)
                DBG_COUNT_LOAD("CRASH_MARKER_DISPLAY_LOST");
            os::remove(path);
            continue;
        }
        PendingCrash pc;
        pc.crash_id = p.crash_id;
        pc.path = path;
        pc.pid = p.pid;
        pc.start_time = p.start;
        pc.kind = p.kind;
        pc.has_report = report_written(p);
        pc.drawing = pc.has_report && report_header_has(p, detail::kDrawingLine);
        pc.foreign_thread = pc.has_report && report_header_has(p, detail::kForeignThreadLine);
        pc.is_reboot = p.start != 0 && p.start < boot;
        if (!pc.has_report)
        {
            if (logon < 0)
                logon = detail::trusted_logon_time(os::logon_time(), own_start);
            pc.before_logon = logon != 0 && p.start != 0 && p.start < logon;
        }
        pc.write_time = entry.write_time;
        // Its notice was shown once already
        if (p.state == detail::kStateShownUnmoved)
        {
            move_shown_report(std::move(pc), entry.write_time);
            continue;
        }
        out.push_back(std::move(pc));
    }
    return out;
}

} // namespace

std::vector<PendingCrash> collect_pending(ProcessKind kind)
{
    std::vector<PendingCrash> out = collect_pending_markers(kind);
    // Every launch's sweep also looks for the system's reports the crash folder still owes
    if (os::system_report_available())
        collect_system_reports(crash_folder(false));
    return out;
}

void mark_seen(const PendingCrash &pending)
{
    const Parsed p = read_pending(pending.path);
    if (!p.ok)
        return;
    // A report not yet moved into the crash folder keeps its file, so a later launch can still move it. A GUI or
    // viewer report is marked shown, so later launches move it without showing its notice again; the console shows
    // none and keeps its own retry.
    if (report_written(p) && p.state != detail::kStateCopied)
    {
        if (p.kind != ProcessKind::Console && p.state != detail::kStateShownUnmoved)
            set_state_on_disk(pending.path, detail::kStateShownUnmoved);
        return;
    }
    // Moved, or a bare session marker: the file has served its purpose. If it cannot be deleted, the
    // seen state keeps it out of every later collection.
    if (!os::remove(pending.path))
        set_state_on_disk(pending.path, detail::kStateSeen);
}

std::string move_pending_to_crash_folder(const PendingCrash &pending)
{
    Parsed p = read_pending(pending.path);
    if (!p.ok)
        return {};
    if (!report_written(p))
    {
        // A bare marker moves nothing; where the system writes its own crash report, the crash folder owes it
        if (os::system_report_available())
            write_marker_system_report_debt(pending);
        return {};
    }
    // The ID the crashed process wrote; a file without one (written before IDs existed) gets a new one.
    const std::string id = !p.crash_id.empty()         ? p.crash_id
                           : !pending.crash_id.empty() ? pending.crash_id
                                                       : detail::new_crash_id();
    const std::string base = crash_file_base(id);
    if (p.state == detail::kStateCopied)
        return base; // already in the crash folder: never copied twice
    // Split the report (and optional .ini) out of the pending file.
    const size_t rpos = p.full.find(kReportMarker);
    if (rpos == std::string::npos)
        return {};
    const size_t rstart = rpos + std::strlen(kReportMarker);
    size_t rend = p.full.find(kIniMarker, rstart);
    std::string report = p.full.substr(rstart, (rend == std::string::npos ? p.full.size() : rend) - rstart);
    std::string ini;
    if (rend != std::string::npos)
        ini = p.full.substr(rend + std::strlen(kIniMarker));

    const std::string folder = crash_folder(true);
    const std::string txt = join(folder, base + ".txt");
    if (!os::write_text_file(txt, report.data(), report.size()))
    {
        // The report stays in its pending file for a later launch
        DBG_COUNT_LOAD("CRASH_PENDING_MOVE_FAILED");
        return {};
    }
    if (!ini.empty())
        os::write_text_file(join(folder, base + ".ini"), ini.data(), ini.size());
    // The process ended by its fault without a restart: the system's own report of that end is owed to the crash
    // folder, timed by the report's write, and one the system has written already is copied in now. A process that
    // ended itself after a caught C++ exception ended by no fault, and the system wrote none.
    if (os::system_report_available() && !ended_by_caught_exception(report))
    {
        const int64_t fault = pending.write_time != 0 ? unix_from_filetime(pending.write_time)
                                                      : int64_t(std::time(nullptr));
        if (write_system_report_debt(txt, p.pid, p.start, fault))
            collect_system_reports(folder);
    }

    set_state_on_disk(pending.path, detail::kStateCopied);
    detail::prune_crash_folder(folder);
    return base;
}

namespace detail
{

std::string write_crash_text(const std::string &base, const char *ext, const std::string &text)
{
    const std::string folder = crash_folder(true);
    const std::string path = join(folder, base + ext);
    if (!os::write_text_file(path, text.data(), text.size()))
        return {};
    prune_crash_folder(folder);
    return path;
}

} // namespace detail

bool write_crash_files(const RecoveryInfo &info, std::string &txt_path, std::string &ini_path)
{
    txt_path.clear();
    ini_path.clear();
    const std::string crash_base = !info.crash_base.empty() ? info.crash_base
                                   : !info.crash_id.empty() ? crash_file_base(info.crash_id)
                                                            : std::string();
    if (crash_base.empty() || info.report_text.empty())
        return false;
    const std::string folder = crash_folder(true);
    const std::string txt = join(folder, crash_base + ".txt");
    if (!os::write_text_file(txt, info.report_text.data(), info.report_text.size()))
        return false;
    txt_path = txt;
    if (!info.settings_text.empty())
    {
        // Headed with the UTC start of the slice the settings belong to; a comment line, so Import Config
        // still loads the file.
        uint16_t utc[6] = {};
        os::utc_from_unix(info.settings_slice_time, utc);
        char head[128];
        const int n = std::snprintf(head, sizeof(head),
                                    "; preFlight settings of the slice started %04u-%02u-%02u %02u:%02u:%02u UTC\n",
                                    utc[0], utc[1], utc[2], utc[3], utc[4], utc[5]);
        std::string text(head, n > 0 ? size_t(n) : 0);
        text += info.settings_text;
        const std::string ini = join(folder, crash_base + ".ini");
        if (os::write_text_file(ini, text.data(), text.size()))
            ini_path = ini;
    }
    detail::prune_crash_folder(folder);
    return true;
}

std::string restart_notice_path(uint32_t pid)
{
    return join(detail::data_dir_root(), "restart-" + std::to_string(pid) + ".notice");
}

bool is_same_process(uint32_t pid, int64_t start_time, uint64_t start_ticks)
{
    if (pid == 0 || start_time == 0)
        return false;
    return os::is_same_process(pid, start_time, start_ticks);
}

bool end_crashed_process(uint32_t pid, int64_t start_time, uint64_t start_ticks)
{
    return os::end_process(pid, start_time, start_ticks);
}

std::string write_event_report(const PendingCrash &pending, const std::string &values)
{
    if (values.empty())
        return {};
    const std::string id = pending.crash_id.empty() ? detail::new_crash_id() : pending.crash_id;
    const std::string base = crash_file_base(id);
    const std::string text = "preFlight crash report " + id +
                             "\npreFlight closed unexpectedly and could not record the details itself.\n"
                             "Windows recorded this Application Error event (1000):\n\n" +
                             values;
    return detail::write_crash_text(base, ".txt", text).empty() ? std::string() : base;
}

bool write_system_report_debt(const std::string &txt_path, uint32_t pid, int64_t start, int64_t fault_unix)
{
    if (!os::system_report_available())
        return false;
    std::string folder, id;
    char text[96];
    const int n = std::snprintf(text, sizeof(text), "pid=%u\nstart=%lld\nfault=%lld\n", pid, (long long) start,
                                (long long) fault_unix);
    if (!split_report_path(txt_path, folder, id) || n <= 0 || size_t(n) >= sizeof(text) ||
        !os::write_text_file(join(folder, crash_file_base(id) + kSystemReportDebtExt), text, size_t(n)))
    {
        DBG_COUNT_LOAD("CRASH_APPLE_REPORT_DEBT_FAILED");
        return false;
    }
    return true;
}

std::string write_marker_system_report_debt(const PendingCrash &pending)
{
    if (!os::system_report_available() || pending.has_report || pending.is_reboot || pending.pid == 0)
        return {};
    std::string id = pending.crash_id;
    if (id.empty())
    {
        // Made from the marker's process alone, so a marker swept again owes under the same ID
        char made[10];
        detail::make_crash_id(uint64_t(pending.start_time), 0, pending.pid, 0, made);
        id = made;
    }
    const std::string base = crash_file_base(id);
    const std::string folder = crash_folder(true);
    // The marker's last write is at or before the process's end
    const int64_t fault = pending.write_time != 0 ? unix_from_filetime(pending.write_time)
                                                  : int64_t(std::time(nullptr));
    if (!write_system_report_debt(join(folder, base + ".txt"), pending.pid, pending.start_time, fault))
        return {};
    collect_system_reports(folder);
    detail::prune_crash_folder(folder);
    return base;
}

size_t collect_system_reports(const std::string &folder)
{
    if (!os::system_report_available())
        return 0;
    size_t copied = 0;
    try
    {
        // One listing holds both the debts and the reports copied in already
        std::vector<os::DirEntry> entries;
        if (!os::list_dir(folder, "crash-*.ips*", entries))
            return 0;
        const auto is_named = [](const os::DirEntry &entry, const char *ext)
        {
            const std::string &name = entry.name;
            return !entry.is_dir && name.size() == kCrashBaseLen + std::strlen(ext) &&
                   name.compare(kCrashBaseLen, std::string::npos, ext) == 0 &&
                   is_crash_id(std::string_view(name).substr(6, 9));
        };
        const int64_t now = filetime_now();
        for (const os::DirEntry &debt : entries)
        {
            if (!is_named(debt, kSystemReportDebtExt))
                continue;
            const std::string base = debt.name.substr(0, kCrashBaseLen);
            const std::string debt_path = join(folder, debt.name);
            // Copied by an earlier look that could not delete the debt
            if (std::any_of(
                    entries.begin(), entries.end(), [&](const os::DirEntry &entry)
                    { return is_named(entry, kSystemReportExt) && entry.name.compare(0, kCrashBaseLen, base) == 0; }))
            {
                os::remove(debt_path);
                continue;
            }
            std::string text, found;
            uint32_t pid = 0;
            int64_t start = 0, fault = 0;
            if (os::read_file(debt_path, 1, 4096, /*writer_may_hold*/ false, text) == os::ReadStatus::Ok &&
                parse_system_report_debt(text, pid, start, fault) && os::system_report_find(pid, start, fault, found))
            {
                // Moved, not copied, so the crash folder is the one place the user sends and the system's own list
                // does not fill with ours. The system's limit on reports (about 25 of a process, a count it keeps
                // itself for more than an hour) is not freed by this move or by anything else here.
                if (os::copy_file(found, join(folder, base + kSystemReportExt)))
                {
                    os::remove(found);
                    os::remove(debt_path);
                    ++copied;
                    continue;
                }
                DBG_COUNT_LOAD("CRASH_APPLE_REPORT_COPY_FAILED"); // the debt stays for the next look
            }
            if (now - debt.write_time > kSystemReportDebtMaxAge)
            {
                os::remove(debt_path);
                detail::bump(detail::g_c_apple_report_not_found);
            }
        }
    }
    catch (...)
    {
        // A file call that threw, or memory that ran out: the debts not yet looked at stay for the next look
        DBG_COUNT_LOAD("CRASH_APPLE_REPORT_LOOKUP_FAILED");
    }
    return copied;
}

} // namespace Luminary::crash
