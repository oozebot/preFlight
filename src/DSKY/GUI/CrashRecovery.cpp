///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The GUI's crash recovery, the same on every platform: the notice validation, the recovery copy and its partial
// record, the recovery from the top-level event loop, the polling timer, the launch notice and its dialog. The
// process and desktop calls go through the crash report's os:: layer and this recovery's own os::, which its
// platform half implements.

#include "CrashRecovery.hpp"

#if defined(PREFLIGHT_CRASH_REPORT)

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "PrintHostDialogs.hpp"
#include "RenderCrashGuard.hpp"
#include "format.hpp"
#ifndef _WIN32
#include "InstanceCheck.hpp"
#endif

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/platform/concurrency/Thread.hpp"
#include "luminary/platform/crash/CrashOs.hpp"
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "viewer/include/ThreadStart.hpp"
#if defined(PREFLIGHT_TEST_HOOKS)
#include "luminary/model/scene/Model.hpp"
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>
#endif

#include <wx/button.h>
#include <wx/dcclient.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/evtloop.h>
#include <wx/sizer.h>
#include <wx/textctrl.h>
#include <wx/timer.h>

#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#endif

#include <boost/algorithm/string/predicate.hpp>
#include <boost/dll/runtime_symbol_info.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <exception>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#endif

namespace DSKY
{
namespace CrashRecovery
{

namespace crash = Luminary::crash;
namespace fs = boost::filesystem;

namespace
{

// Exit code of a process the recovery ends itself
constexpr unsigned EXIT_RECOVERY = 1;
// The newest copies of one project kept in a folder
constexpr size_t KEPT_COPIES = 3;
// The longest line, in characters, of a long paragraph of the notice: the notice's text is not wrapped as a whole,
// so a path keeps its line, and such a paragraph is wrapped where it is made
constexpr size_t NOTICE_LINE_CHARS = 100;

wxTimer *s_timer = nullptr; // never deleted at static destruction, which runs after wx is gone
bool s_recovery_made_available = false;
bool s_shutdown = false;
bool s_recovering = false;
std::string s_last_deferral;
uint64_t s_tainted_since_ms = 0; // the first tick that saw the taint without a request for the recovery

// The restarted instance's notice, validated at start-up
bool s_have_notice = false;
crash::RestartNotice s_notice;
std::string s_notice_path;

// The system's own reports this instance waits for (macOS): the files they are copied in as, looked for every 2 s
// until each is there or the deadline (steady-clock milliseconds) has passed
std::vector<std::string> s_owed_reports;
uint64_t s_owed_until_ms = 0;
unsigned s_owed_ticks = 0;

// Whether `path` names a file on disk that holds something
bool file_present(const std::string &path)
{
    boost::system::error_code ec;
    return !path.empty() && fs::is_regular_file(path, ec) && fs::file_size(path, ec) > 0 && !ec;
}

// Whether two existing folders are the same folder, whatever their spelling
bool same_folder(const fs::path &a, const fs::path &b)
{
    boost::system::error_code ec;
    return !a.empty() && !b.empty() && fs::equivalent(a, b, ec) && !ec;
}

// A recovery copy's name: "<stem> (recovered YYYY-MM-DD HH-MM-SS).3mf", with `stem` when it is given. Nothing else
// is taken for a copy, so the pruning and the validation never touch a file the user named. Off Windows the names
// are the bytes on disk, so a name that is not UTF-8 is still compared.
#if defined(_WIN32)
bool is_recovery_copy_name(const std::wstring &name, const std::wstring *stem)
{
    static const std::wstring tag = L" (recovered ";
    static const std::wstring end = L").3mf";
#else
bool is_recovery_copy_name(const std::string &name, const std::string *stem)
{
    static const std::string tag = " (recovered ";
    static const std::string end = ").3mf";
#endif
    constexpr size_t stamp_len = 19; // YYYY-MM-DD HH-MM-SS
    if (name.size() < tag.size() + stamp_len + end.size() ||
        name.compare(name.size() - end.size(), end.size(), end) != 0)
        return false;
    const size_t stamp_at = name.size() - end.size() - stamp_len;
    const size_t tag_at = stamp_at - tag.size();
    if (name.compare(tag_at, tag.size(), tag) != 0 || (stem != nullptr && name.compare(0, tag_at, *stem) != 0))
        return false;
    for (size_t i = 0; i < stamp_len; ++i)
    {
#if defined(_WIN32)
        const wchar_t c = name[stamp_at + i];
        const bool ok = i == 4 || i == 7 || i == 13 || i == 16 ? c == L'-' : (i == 10 ? c == L' ' : iswdigit(c) != 0);
#else
        const char c = name[stamp_at + i];
        const bool ok = i == 4 || i == 7 || i == 13 || i == 16 ? c == '-' : (i == 10 ? c == ' ' : c >= '0' && c <= '9');
#endif
        if (!ok)
            return false;
    }
    return true;
}

} // namespace

// The two places a crash folder can be: beside the executable, or in the data directory
bool is_crash_folder(const fs::path &folder)
{
    return same_folder(folder, boost::dll::program_location().parent_path() / "crashdump") ||
           same_folder(folder, fs::path(Luminary::data_dir()) / "crashdump");
}

namespace
{

// The two places the recovery folder can be: beside the executable, or in the data directory (also where a copy
// goes when the folder beside the executable could not be limited to the current user)
bool is_recovery_folder(const fs::path &folder)
{
    return same_folder(folder, boost::dll::program_location().parent_path() / "recovery") ||
           same_folder(folder, fs::path(Luminary::data_dir()) / "recovery");
}

// --- the restarted instance -------------------------------------------------------------------------------

// The places the crashed process may have named: its files in its crash folder, and the copy in the recovery
// folder or beside the project it was made from
bool notice_places_valid(const crash::RestartNotice &n, std::string &error)
{
    const fs::path folder(n.crash_folder);
    if (!is_crash_folder(folder))
    {
        error = "the crash folder is neither of the two crash folders";
        return false;
    }
    if (!same_folder(fs::path(n.crash_txt).parent_path(), folder))
    {
        error = "the report is not in the crash folder";
        return false;
    }
    if (!n.crash_ini.empty() && !same_folder(fs::path(n.crash_ini).parent_path(), folder))
    {
        error = "the settings file is not in the crash folder";
        return false;
    }
    if (!n.crash_dmp.empty() &&
        (!boost::iends_with(n.crash_dmp, ".dmp") || !same_folder(fs::path(n.crash_dmp).parent_path(), folder)))
    {
        error = "the dump is not a .dmp in the crash folder";
        return false;
    }
    if (!n.crash_ips.empty() &&
        (!boost::iends_with(n.crash_ips, ".ips") || !same_folder(fs::path(n.crash_ips).parent_path(), folder)))
    {
        error = "the system's report is not a .ips in the crash folder";
        return false;
    }
    if (!n.recovery_copy.empty())
    {
        const fs::path copy_dir = fs::path(n.recovery_copy).parent_path();
        const bool in_recovery = is_recovery_folder(copy_dir);
        const bool beside_project = !n.original_project.empty() &&
                                    same_folder(copy_dir, fs::path(n.original_project).parent_path());
        if (!in_recovery && !beside_project)
        {
            error = "the recovery copy is in neither recovery place";
            return false;
        }
#if defined(_WIN32)
        const std::wstring stem = n.original_project.empty() ? std::wstring(L"Untitled")
                                                             : fs::path(n.original_project).stem().wstring();
        if (!is_recovery_copy_name(fs::path(n.recovery_copy).filename().wstring(), &stem))
#else
        const std::string stem = n.original_project.empty() ? std::string("Untitled")
                                                            : fs::path(n.original_project).stem().string();
        if (!is_recovery_copy_name(fs::path(n.recovery_copy).filename().string(), &stem))
#endif
        {
            error = "the recovery copy is not named as one";
            return false;
        }
    }
    return true;
}

// --- recovery in the process that faulted ----------------------------------------------------------------

// The recovery runs only from the top-level event loop: never while yielding (the canvas render yields while
// autoslicing), inside a modal or native loop, or while the mouse is captured
bool at_top_level(std::string &why)
{
    wxEventLoopBase *active = wxEventLoopBase::GetActive();
    if (active == nullptr || active != wxTheApp->GetMainLoop())
    {
        why = "a nested event loop runs";
        return false;
    }
    if (active->IsYielding())
    {
        why = "the event loop is yielding";
        return false;
    }
    for (wxWindow *window : wxTopLevelWindows)
        if (auto *dialog = dynamic_cast<wxDialog *>(window); dialog != nullptr && dialog->IsModal())
        {
            why = "a modal dialog is open";
            return false;
        }
    // A menu, a window move, a captured mouse or a system dialog runs a loop of its own
    return os::at_top_level_native(why);
}

// Local time as YYYY-MM-DD HH-MM-SS, valid in a file name
std::string file_time_stamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    os::local_time(now, local);
    char buf[64]; // well past a real stamp's 19 characters, so an out-of-range year or month is not cut
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d-%02d-%02d", local.tm_year + 1900, local.tm_mon + 1,
                  local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    return buf;
}

// The .partial a recovery is writing, and its writer, recorded so a launch after the watchdog ended that writer
// removes what it left beside the user's project or in the recovery folder
fs::path partial_record()
{
    return fs::path(Luminary::data_dir()) / "recovery-partial.txt";
}

#if defined(_WIN32)
void record_partial(uint32_t pid, int64_t start_time, const std::wstring &partial)
#else
void record_partial(uint32_t pid, int64_t start_time, const std::string &partial)
#endif
{
    boost::nowide::ofstream out(partial_record().string(), std::ios::trunc | std::ios::binary);
#if defined(_WIN32)
    out << pid << ' ' << (long long) start_time << '\n' << boost::nowide::narrow(partial) << '\n';
#else
    out << pid << ' ' << (long long) start_time << '\n' << partial << '\n';
#endif
}

void clear_partial_record()
{
    boost::system::error_code ec;
    fs::remove(partial_record(), ec);
}

// At a launch: the .partial of a writer that has ended is removed, never one a running recovery still writes
void remove_stale_partial()
{
    unsigned long pid = 0;
    long long start_time = 0;
    std::string partial;
    {
        boost::nowide::ifstream in(partial_record().string(), std::ios::binary);
        if (!(in >> pid >> start_time))
            return;
        in.ignore(1);
        std::getline(in, partial);
    }
    if (crash::is_same_process(uint32_t(pid), int64_t(start_time)))
        return;
    const fs::path path(partial);
#if defined(_WIN32)
    const std::wstring name = path.filename().wstring();
#else
    const std::string name = path.filename().string();
#endif
    // The record names a copy's .partial and nothing else
    if (boost::iends_with(partial, ".partial") && is_recovery_copy_name(name.substr(0, name.size() - 8), nullptr))
    {
        boost::system::error_code ec;
        if (fs::remove(path, ec))
            DBG_COUNT_LOAD("CRASH_RECOVERY_PARTIAL_REMOVED");
    }
    clear_partial_record();
}

// Keeps the newest KEPT_COPIES recovery copies of one project in `folder`. A copy the user has saved into is no longer
// counted as a copy and is never deleted.
#if defined(_WIN32)
void prune_copies(const fs::path &folder, const std::wstring &stem)
#else
void prune_copies(const fs::path &folder, const std::string &stem)
#endif
{
    std::vector<crash::os::DirEntry> found;
#if defined(_WIN32)
    if (!crash::os::list_dir(boost::nowide::narrow(folder.wstring()),
                             boost::nowide::narrow(stem + L" (recovered *).3mf").c_str(), found))
        return;
    std::vector<std::pair<uint64_t, std::wstring>> copies;
#else
    if (!crash::os::list_dir(folder.string(), (stem + " (recovered *).3mf").c_str(), found))
        return;
    std::vector<std::pair<uint64_t, std::string>> copies;
#endif
    for (const crash::os::DirEntry &entry : found)
    {
        // Only names of the copies' own form: a file the user named alike is never pruned
#if defined(_WIN32)
        const std::wstring name = boost::nowide::widen(entry.name);
#else
        const std::string &name = entry.name;
#endif
        if (entry.is_dir || !is_recovery_copy_name(name, &stem))
            continue;
        if (!crash::detail::recovery_copy_prunable(entry.name, entry.write_time))
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_COPY_KEPT_SAVED");
            BOOST_LOG_TRIVIAL(info) << "Crash recovery: a recovery copy is kept: it was written after the time in its "
                                       "name, or that time cannot be read";
            continue;
        }
        copies.emplace_back(uint64_t(entry.write_time), name);
    }
    if (copies.size() <= KEPT_COPIES)
        return;
    std::sort(copies.begin(), copies.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (size_t i = KEPT_COPIES; i < copies.size(); ++i)
#if defined(_WIN32)
        crash::os::remove(boost::nowide::narrow((folder / copies[i].second).wstring()));
#else
        crash::os::remove((folder / copies[i].second).string());
#endif
}

// The recovery copy: beside the saved project when its folder takes it, else in the recovery folder. Written as
// .partial and renamed once complete. `outcome` says what happened without naming a path or an object.
void write_copy(Plater &plater, crash::RestartNotice &notice, std::string &outcome)
{
    const fs::path original(notice.original_project);
#if defined(_WIN32)
    const std::wstring stem = original.empty() ? std::wstring(L"Untitled") : original.stem().wstring();
    const std::wstring leaf = stem + L" (recovered " + boost::nowide::widen(file_time_stamp()) + L").3mf";
#else
    // The bytes on disk, so a project path that is not UTF-8 still gets its copy
    const std::string stem = original.empty() ? std::string("Untitled") : original.stem().string();
    const std::string leaf = stem + " (recovered " + file_time_stamp() + ").3mf";
#endif

    // Beside the project first; the recovery folder is created only when a copy goes there
    const bool beside_project = !original.empty();
    std::string reason = "no place to write it";
    for (int place = beside_project ? 0 : 1; place < 2; ++place)
    {
        const fs::path folder = place == 0 ? original.parent_path() : fs::path(crash::recovery_folder(true));
        const char *where = place == 0 ? "beside the project" : "in the recovery folder";
        const fs::path final_path = folder / leaf;
#if defined(_WIN32)
        const std::wstring partial = final_path.wstring() + L".partial";
        // The executable is not long-path aware
        if (os::path_too_long(partial))
#else
        const std::string partial = final_path.string() + ".partial";
        // Too long for the file calls; the conversion replaces a byte that is not UTF-8 and never throws
        if (os::path_too_long(boost::nowide::widen(partial)))
#endif
        {
            reason = "the path is too long";
            continue;
        }
        Plater::RecoveryCounts counts;
        record_partial(notice.old_pid, notice.old_start_time, partial);
#if defined(_WIN32)
        const bool written = plater.write_recovery_copy(boost::nowide::narrow(partial), reason, counts);
        unsigned long rename_error = 0;
        const bool renamed = written && crash::os::rename(boost::nowide::narrow(partial),
                                                          boost::nowide::narrow(final_path.wstring()), rename_error);
#else
        const bool written = plater.write_recovery_copy(partial, reason, counts);
        unsigned long rename_error = 0;
        const bool renamed = written && crash::os::rename(partial, final_path.string(), rename_error);
#endif
        if (written && !renamed)
            reason = "the rename failed with error " + std::to_string(rename_error);
        if (!renamed)
#if defined(_WIN32)
            crash::os::remove(boost::nowide::narrow(partial));
#else
            crash::os::remove(partial);
#endif
        clear_partial_record();
        if (!renamed)
        {
            if (counts.objects == 0)
                break; // nothing to save anywhere
            continue;
        }
        // The notice's file escapes a tab or a line break in a path, so the copy is named as it is on disk
#if defined(_WIN32)
        notice.recovery_copy = boost::nowide::narrow(final_path.wstring());
#else
        notice.recovery_copy = final_path.string();
#endif
        notice.object_count = counts.objects;
        notice.instance_count = counts.instances;
        notice.volume_count = counts.volumes;
        notice.triangle_count = counts.triangles;
        prune_copies(folder, stem);
        outcome = std::string("written ") + where + ": " + std::to_string(counts.objects) + " objects, " +
                  std::to_string(counts.instances) + " instances, " + std::to_string(counts.volumes) + " volumes, " +
                  std::to_string(counts.triangles) + " triangles";
        return;
    }
    DBG_COUNT_LOAD("CRASH_RECOVERY_COPY_FAILED");
    outcome = "not written: " + reason;
}

// The report gains one line (the recovery copy's outcome, or the reason a dump was not written); false when the line
// could not be written
bool append_to_report(const std::string &txt_path, const std::string &line)
{
    boost::nowide::ofstream out(txt_path, std::ios::app | std::ios::binary);
    out << line << '\n';
    out.close();
    return !out.fail();
}

// The recovery, on the UI thread from the top-level event loop. It never returns: the restarted instance ends
// this process, and every step that fails ends it here; the report is on disk either way.
[[noreturn]] void recover()
{
    crash::RecoveryInfo info;
    if (!crash::take_recovery(info))
        crash::terminate_now(EXIT_RECOVERY);
    // The parked thread's watchdog becomes one flat deadline from here, so a slow recovery copy is not cut short
    crash::recovery_started();
    try
    {
        GUI_App &app = wxGetApp();
        Plater *plater = app.plater();
        MainFrame *frame = app.mainframe;

        // 1. The running slice is told to stop, never waited for; the frame stays disabled
        if (plater != nullptr)
            plater->cancel_slicing_without_waiting();
        if (frame != nullptr)
            frame->Enable(false);

        // 2. The crash files, then the pending file reads "copied"
        std::string txt, ini;
        if (!crash::write_crash_files(info, txt, ini))
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_FILES_FAILED");
            BOOST_LOG_TRIVIAL(error) << "Crash recovery: the crash files could not be written";
            crash::terminate_now(EXIT_RECOVERY);
        }
        crash::mark_copied();

        crash::RestartNotice notice;
        notice.kind = app.is_gcode_viewer() ? crash::ProcessKind::Viewer : crash::ProcessKind::Gui;
        notice.crash_txt = txt;
        notice.crash_ini = ini;
        notice.crash_folder = fs::path(txt).parent_path().string();
        // Written by the restarted instance, from outside this process
        notice.crash_dmp = fs::path(txt).replace_extension(".dmp").string();
        notice.crash_id = info.crash_id;
        notice.old_pid = info.pid;
        notice.old_start_time = info.start_time;
        notice.old_start_ticks = crash::os::own_start_ticks();
        notice.fault_tid = info.fault_tid;
        notice.exception_pointers = info.exception_pointers;
        notice.signature = info.signature;

        // 3. The recovery copy, for the editor only. A calibration gets none: the notice names its test instead
        std::string outcome = "not written: the G-code viewer has no project";
        if (app.is_editor() && plater != nullptr && plater->is_calibration_open())
        {
            notice.calibration = plater->calibration_title();
            outcome = "not written: a calibration is open";
        }
        else if (app.is_editor() && plater != nullptr)
        {
            notice.original_project = into_u8(plater->get_project_filename(".3mf"));
            write_copy(*plater, notice, outcome);
        }
        append_to_report(txt, "recovery copy: " + outcome);
        BOOST_LOG_TRIVIAL(error) << "Crash recovery: recovery copy " << outcome;

        // An upload the end of this process cuts off is named in the notice
        if (frame != nullptr && frame->printhost_queue_dlg() != nullptr)
        {
            std::vector<std::pair<std::string, std::string>> jobs;
            frame->printhost_queue_dlg()->get_active_jobs(jobs);
            if (!jobs.empty())
            {
                notice.upload_printer = jobs.front().first;
                notice.upload_file = jobs.front().second;
            }
        }

        // 4. The restart notice
        const std::string notice_path = crash::restart_notice_path(info.pid);
        if (!crash::write_restart_notice(notice_path, notice))
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_NOTICE_FAILED");
            BOOST_LOG_TRIVIAL(error) << "Crash recovery: the restart notice could not be written";
            crash::terminate_now(EXIT_RECOVERY);
        }

        // 5. The render guard must not read this process's end as a crash while drawing; then the restart, as the
        // viewer with its file or as the editor without a project (the notice names the copy)
        RenderCrashGuard::get().disarm();
        std::vector<std::string> arguments = app.restart_arguments(false);
        if (app.is_gcode_viewer() && plater != nullptr && !plater->get_last_loaded_gcode().empty())
            arguments.push_back(into_u8(plater->get_last_loaded_gcode()));
        arguments.push_back("--show-crash-report");
        arguments.push_back(notice_path);
        const crash::os::ProcessHandle restart = os::start_restart(arguments);
        if (restart == nullptr)
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_RESTART_FAILED");
            crash::terminate_now(EXIT_RECOVERY);
        }
        if (frame != nullptr)
            frame->Hide();

        // 6. The restarted instance writes the dump and ends this process. A restart that ends first failed, and
        // one that has not ended this process within 70 s is given up on.
        for (int i = 0; i < 700; ++i)
            if (crash::os::wait_process(restart, 100))
            {
                DBG_COUNT_LOAD("CRASH_RECOVERY_RESTART_FAILED");
                break;
            }
    }
    catch (...)
    {
        DBG_COUNT_LOAD("CRASH_RECOVERY_EXCEPTION");
    }
    crash::terminate_now(EXIT_RECOVERY);
}

// --- the system's own report of a crash (macOS) ----------------------------------------------------------

uint64_t steady_ms()
{
    return uint64_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// The system's report of the crash whose report is `txt` (crash-<ID>.txt), copied in beside it as crash-<ID>.ips, and
// the debt that says it is still owed, crash-<ID>.ips-pending
std::string system_report_copy(const std::string &txt)
{
    return fs::path(txt).replace_extension(".ips").string();
}

std::string system_report_debt(const std::string &txt)
{
    return fs::path(txt).replace_extension(".ips-pending").string();
}

// The report owed for the crash whose report is `txt`: the timer looks for it from now on, for 120 s
void watch_owed_report(const std::string &txt)
{
    const std::string copy = system_report_copy(txt);
    if (std::find(s_owed_reports.begin(), s_owed_reports.end(), copy) == s_owed_reports.end())
        s_owed_reports.push_back(copy);
    s_owed_until_ms = steady_ms() + 120000;
}

// One look for the owed reports: each one copied in leaves the list, the restart's own is named in its notice from
// then on, and the list is dropped once the 120 s are over
void look_for_owed_reports()
{
    std::vector<std::string> folders;
    for (const std::string &copy : s_owed_reports)
        if (const std::string folder = fs::path(copy).parent_path().string();
            std::find(folders.begin(), folders.end(), folder) == folders.end())
            folders.push_back(folder);
    for (const std::string &folder : folders)
        crash::collect_system_reports(folder);
    if (s_have_notice && s_notice.crash_ips.empty())
        if (const std::string copy = system_report_copy(s_notice.crash_txt); file_present(copy))
            s_notice.crash_ips = copy;
    s_owed_reports.erase(std::remove_if(s_owed_reports.begin(), s_owed_reports.end(), file_present),
                         s_owed_reports.end());
    if (s_owed_reports.empty() || steady_ms() >= s_owed_until_ms)
    {
        s_owed_reports.clear();
        s_owed_until_ms = 0;
    }
}

// When the crashed process wrote its notice: after its fault and before its death, the time the lookup of the
// system's report of that death compares with; now when the time cannot be read
int64_t notice_written_at()
{
    boost::system::error_code ec;
    const std::time_t written = fs::last_write_time(s_notice_path, ec);
    return ec ? int64_t(std::time(nullptr)) : int64_t(written);
}

// The restart's own crash, where the system writes its own report of it: the crash folder owes that report, one the
// system has written already is copied in at once, and the timer looks for a later one
void owe_restart_report()
{
    if (!crash::os::system_report_available() ||
        !crash::write_system_report_debt(s_notice.crash_txt, s_notice.old_pid, s_notice.old_start_time,
                                         notice_written_at()))
        return;
    crash::collect_system_reports(s_notice.crash_folder);
    if (const std::string copy = system_report_copy(s_notice.crash_txt); file_present(copy))
        s_notice.crash_ips = copy;
    else
        watch_owed_report(s_notice.crash_txt);
}

// Registers each thread the viewer library starts with the crash report, before the thread's work
void register_viewer_thread()
{
    Luminary::set_current_thread_name("pf_vgcode");
}

#if defined(PREFLIGHT_TEST_HOOKS)
// Returns the point of PREFLIGHT_CRASH_TEST when it is thread or pool, and an empty string otherwise. The variable is
// read once.
const std::string &thread_test_point()
{
    static const std::string point = []()
    {
        const char *value = std::getenv("PREFLIGHT_CRASH_TEST");
        const std::string spec = value != nullptr ? value : "";
        const size_t at = spec.rfind('@');
        const std::string p = at == std::string::npos ? std::string() : spec.substr(at + 1);
        return p == "thread" || p == "pool" ? p : std::string();
    }();
    return point;
}

bool s_thread_test_done = false;

// Fires the crash report's test fault of PREFLIGHT_CRASH_TEST=<kind>@thread or <kind>@pool on a thread preFlight
// starts outside a slice, once recovery is available and a project's objects are on the plate. At thread the fault is
// on a thread start_thread started. At pool it is on a TBB worker of a loop the main thread hands to its own arena
// without waiting for it, so the UI thread stays free to recover.
void fire_thread_test_point()
{
    if (s_thread_test_done)
        return;
    const std::string &point = thread_test_point();
    if (point.empty())
    {
        s_thread_test_done = true;
        return;
    }
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr || plater->model().objects.empty())
        return;
    s_thread_test_done = true;
    if (point == "thread")
    {
        Luminary::start_thread("pf_crash_test", []() { crash::crash_test_point("thread"); }).detach();
        return;
    }
    tbb::task_arena arena{tbb::task_arena::attach()};
    arena.enqueue(
        []()
        {
            tbb::parallel_for(0, 256,
                              [](int)
                              {
                                  // The UI thread takes a task of its own arena when it next waits on a loop
                                  if (!Luminary::is_main_thread_active())
                                      crash::crash_test_point("pool");
                              });
        });
}
#endif // PREFLIGHT_TEST_HOOKS

void on_tick()
{
    // The main event loop runs and this timer polls it: a fault off the UI thread from here on waits for the
    // recovery instead of ending the process at once
    if (!s_recovery_made_available && !s_shutdown && wxTheApp->GetMainLoop() != nullptr &&
        wxEventLoopBase::GetActive() == wxTheApp->GetMainLoop())
    {
        s_recovery_made_available = true;
        crash::set_recovery_available(true);
        crash::set_phase_running();
    }
#if defined(PREFLIGHT_TEST_HOOKS)
    if (s_recovery_made_available && !s_shutdown && !crash::tainted())
        fire_thread_test_point();
#endif
    // A system report this instance waits for is looked for every 8th tick, 2 s, while the process is healthy
    if (!s_owed_reports.empty() && !crash::tainted() && ++s_owed_ticks % 8 == 0)
        look_for_owed_reports();
    if (!crash::tainted())
        return;
    // The frame stays disabled while a fault is handled; a modal dialog that closes enables it again
    if (MainFrame *frame = wxGetApp().mainframe; frame != nullptr && frame->IsEnabled())
        frame->Enable(false);
    if (s_recovering)
        return;
    // The owner still writes its report, or it ends the process itself. A capture that has not asked for the
    // recovery within 10 s is blocked (on a lock its own fault left held): the process ends here, and the next
    // launch shows whatever reached the pending file.
    if (!crash::recovery_requested())
    {
        // A dump-only helper is writing this process's dump; the faulting thread ends the process once it is done
        if (crash::dump_helper_running())
            return;
        const uint64_t now = uint64_t(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
        if (s_tainted_since_ms == 0)
            s_tainted_since_ms = now;
        else if (now - s_tainted_since_ms > 10000)
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_NEVER_REQUESTED");
            crash::terminate_now(EXIT_RECOVERY);
        }
        return;
    }
    std::string why;
    if (!at_top_level(why))
    {
        DBG_COUNT_LOAD("CRASH_RECOVERY_DEFERRED");
        crash::recovery_heartbeat(); // the UI is healthy, just not at the top level: extend the parked watchdog
        if (why != s_last_deferral)
            BOOST_LOG_TRIVIAL(warning) << "Crash recovery waits for the next tick: " << why;
        s_last_deferral = why;
        return;
    }
    s_recovering = true;
    recover();
}

// --- the launch notice -----------------------------------------------------------------------------------

struct Crash
{
    enum class Kind
    {
        Restarted,  // the crashed process restarted this instance
        Closed,     // a report a dead process left
        Event,      // no report, but Windows recorded the end
        Unrecorded, // neither
    };
    Kind kind{Kind::Closed};
    std::string id;                 // the crash ID the user puts in the email's subject, or empty
    std::string folder;             // the crash folder
    std::vector<std::string> files; // the crash files found on disk
    std::string system_report;      // the system's own report still owed: the file name it is copied in as (macOS)
    std::string event_file;         // Event: the .txt of what Windows recorded
    std::string recovery_copy;      // on disk, or empty
    bool reopened{false};           // the recovery copy is the project open now
    bool incomplete{false};         // it loaded other object, instance or volume counts than were written
    bool copy_not_opened{false};
    std::string calibration; // the title of the calibration test that was open, or empty
    std::string upload_file;
    std::string upload_printer;
};

std::vector<std::string> present_files(const std::vector<std::string> &candidates)
{
    std::vector<std::string> out;
    for (const std::string &path : candidates)
        if (file_present(path))
            out.push_back(path);
    return out;
}

// Where the system writes its own report of a crash: its copy is one of the crash's files once it is in the crash
// folder; while it is still owed, the notice names the file it will be copied in as, and the timer looks for it
void add_system_report(Crash &c, const std::string &txt)
{
    if (!crash::os::system_report_available())
        return;
    if (const std::string copy = system_report_copy(txt); file_present(copy))
        c.files.push_back(copy);
    else if (file_present(system_report_debt(txt)))
    {
        c.system_report = fs::path(copy).filename().string();
        watch_owed_report(txt);
    }
}

// A dead process's marker with no report, where the system writes its own crash report: the crash folder owes the
// system's report of that end. Returns its copy once it is in `folder`; until then empty, and the timer looks for it.
std::string marker_system_report(const crash::PendingCrash &pending, const std::string &folder)
{
    if (!crash::os::system_report_available())
        return {};
    const std::string base = crash::write_marker_system_report_debt(pending);
    if (base.empty())
        return {};
    const std::string txt = (fs::path(folder) / (base + ".txt")).string();
    if (const std::string copy = system_report_copy(txt); file_present(copy))
        return copy;
    watch_owed_report(txt);
    return {};
}

// The reason a dump-only helper wrote no dump, crash-<ID>-dump.txt beside the report, becomes the report's last line,
// "dump: not written: <reason>", and the file is deleted, so a crash's files stay the .txt, .ini and .dmp. A line
// that cannot be added leaves the file where it is.
void fold_dump_reason(const fs::path &folder, const std::string &base)
{
    const fs::path reason_file = folder / (base + "-dump.txt");
    boost::system::error_code ec;
    if (!fs::is_regular_file(reason_file, ec))
        return;
    std::string line;
    {
        boost::nowide::ifstream in(reason_file.string(), std::ios::binary);
        std::getline(in, line);
    }
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    // The helper writes the whole line; a file that holds only the reason, or nothing, still says no dump was written
    static const std::string prefix = "dump: not written: ";
    std::string reason = boost::starts_with(line, prefix) ? line.substr(prefix.size()) : line;
    if (reason.empty())
        reason = "no reason recorded";
    constexpr size_t max_reason = 200;
    if (reason.size() > max_reason)
        reason.resize(max_reason);
    if (!append_to_report((folder / (base + ".txt")).string(), prefix + reason))
    {
        DBG_COUNT_LOAD("CRASH_DUMP_REASON_NOT_FOLDED");
        BOOST_LOG_TRIVIAL(error) << "Crash notice: the reason no dump was written could not be added to the report";
        return;
    }
    fs::remove(reason_file, ec);
}

// One crash's part of the notice, in sections: what happened, the recovery copy, the files to send. Every path is
// on a line of its own, and the file names are listed under their folder.
wxString crash_text(const Crash &c)
{
    const auto files_under_folder = [&c](const std::vector<std::string> &files)
    {
        wxString list = from_u8(c.folder);
        for (const std::string &path : files)
            list += "\n    " + from_u8(fs::path(path).filename().string());
        return list;
    };
    const wxString if_recorded = _L("If preFlight was able to record the problem, the details are in files in:") +
                                 "\n" + from_u8(c.folder) + "\n" + _L("Please email them to support@ooze.bot.");
    // Right after the first line: the ID that names this crash's files and the email about it
    const wxString id_section = c.id.empty() ? wxString()
                                             : "\n\n" + format_wxstr(_L("Crash ID: %1%"), c.id) + "\n" +
                                                   _L("Please put this ID in the subject of your email.");
    wxString text;
    switch (c.kind)
    {
    case Crash::Kind::Event:
        text = _L("preFlight closed unexpectedly and could not record the details itself.") + id_section + "\n\n" +
               _L("To help us fix this, please email what Windows recorded to support@ooze.bot:") + "\n" +
               files_under_folder({c.event_file});
        break;
    case Crash::Kind::Unrecorded:
        // Nothing was recorded, so the notice asks for no files
        text = _L("preFlight closed unexpectedly.") + id_section + "\n\n" +
               _L("preFlight did not record what happened. If it happens again, please email support@ooze.bot with "
                  "what you were doing.");
        break;
    case Crash::Kind::Restarted:
    case Crash::Kind::Closed:
        text = c.kind == Crash::Kind::Restarted ? _L("preFlight hit an internal error and restarted.")
                                                : _L("preFlight hit an internal error and closed.");
        text += id_section;
        // A calibration gets no recovery copy: the notice names the test that was open
        if (!c.calibration.empty())
            text += "\n\n" + get_wraped_wxString(format_wxstr(_L("The calibration test \"%1%\" was open. Calibration "
                                                                 "tests are not recovered, so please open it again "
                                                                 "from the Calibration menu."),
                                                              c.calibration),
                                                 NOTICE_LINE_CHARS);
        if (!c.recovery_copy.empty())
        {
            text += "\n\n" +
                    (c.reopened ? _L("Your project was recovered and reopened from:")
                                : _L("A recovery copy of your project was saved to:")) +
                    "\n" + from_u8(c.recovery_copy);
            if (c.incomplete)
                text += "\n" + _L("The recovery copy may be incomplete.");
            if (c.copy_not_opened)
                text += "\n" + _L("The recovery copy could not be opened.");
        }
        text += "\n\n";
        if (c.files.empty())
            text += if_recorded;
        else
        {
            text += _L("To help us fix this, please email these files to support@ooze.bot:") + "\n" +
                    files_under_folder(c.files);
            // The report and the settings are scrubbed of folder paths; a dump and the system's report cannot be
            const auto listed = [&c](const char *ext)
            {
                return std::find_if(c.files.begin(), c.files.end(),
                                    [ext](const std::string &path) { return boost::iends_with(path, ext); });
            };
            if (listed(".dmp") != c.files.end())
                text += "\n\n" + get_wraped_wxString(_L("The .dmp file can contain file paths and other data from your "
                                                        "session. Please send it only to preFlight support."),
                                                     NOTICE_LINE_CHARS);
            if (const auto ips = listed(".ips"); ips != c.files.end())
                text += "\n\n" + get_wraped_wxString(format_wxstr(_L("The macOS crash report, %1%, includes your "
                                                                     "user folder name and the application's path. "
                                                                     "Please send it only to preFlight support."),
                                                                  fs::path(*ips).filename().string()),
                                                     NOTICE_LINE_CHARS);
        }
        if (!c.system_report.empty())
            // No promise: macOS keeps a count of the reports it wrote for an application and writes at most about
            // 25 before it starts refusing (measured to persist for more than an hour), so after a run of crashes
            // it may write none for this one
            text += "\n\n" + get_wraped_wxString(format_wxstr(_L("macOS may also write its own crash report, which "
                                                                 "includes your user folder name and the "
                                                                 "application's path. If it does, it is added to "
                                                                 "this folder as %1%, usually within a minute. "
                                                                 "macOS may also show its own dialog for this "
                                                                 "crash."),
                                                              c.system_report) +
                                                     " " +
                                                     _L("Please send the macOS crash report only to preFlight "
                                                        "support."),
                                                 NOTICE_LINE_CHARS);
        break;
    }
    text += "\n\n" + _L("Please also consider providing your project file, if you are able to share it.");
    if (!c.upload_file.empty())
        text += "\n\n" + format_wxstr(_L("The upload of %1% to %2% was interrupted; delete it on the printer."),
                                      c.upload_file, c.upload_printer);
    return text;
}

// The text of a file as it is on disk
std::string read_file(const std::string &path)
{
    boost::nowide::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

#ifdef __APPLE__
// The colour a native text view shows as `colour`: wx paints windows in sRGB, and a text view reads its colours as
// Generic RGB, so the colour is converted into that space
wxColour text_view_colour(const wxColour &colour)
{
    CGColorSpaceRef generic = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
    CGColorRef converted = generic != nullptr
                               ? CGColorCreateCopyByMatchingToColorSpace(generic, kCGRenderingIntentDefault,
                                                                         colour.GetCGColor(), nullptr)
                               : nullptr;
    if (generic != nullptr)
        CGColorSpaceRelease(generic);
    // wxColour takes ownership of the converted colour and keeps its components as they are
    return converted != nullptr ? wxColour(converted) : colour;
}
#endif

// The notice's text: read only, selectable with the mouse and copied with Ctrl+C
class NoticeText : public wxTextCtrl
{
public:
    NoticeText(wxWindow *parent, const wxString &value, long style)
        : wxTextCtrl(parent, wxID_ANY, value, wxDefaultPosition, wxDefaultSize, style)
    {
    }

#ifdef _WIN32
    // The native control shows a caret whenever it takes the focus, read only or not; it is hidden until the
    // control loses the focus, which destroys the caret
    WXLRESULT MSWWindowProc(WXUINT msg, WXWPARAM wparam, WXLPARAM lparam) override
    {
        const WXLRESULT result = wxTextCtrl::MSWWindowProc(msg, wparam, lparam);
        if (msg == WM_SETFOCUS)
            ::HideCaret((HWND) GetHWND());
        return result;
    }
#endif
};

// The notice, one window. With `save_project` (the recovery copy is the project open now) it offers Save project
// as..., which leaves the window open; Close is the default, so the test hooks' dismissal answers Close and never
// opens the system file dialog, which nothing dismisses.
class CrashNoticeDialog : public MsgDialog
{
public:
    CrashNoticeDialog(const wxString &notice, bool save_project, const std::string &copy, const std::string &reveal,
                      const std::string &report)
        : MsgDialog(wxGetApp().mainframe, wxString(PREFLIGHT_APP_NAME), wxEmptyString, 0)
    {
        apply_style(wxICON_WARNING);
        SetEscapeId(wxID_CLOSE);

        // A text control, so the crash ID or a path can be selected and copied; it shows '&' as it is. Not wrapped:
        // the text has its own line breaks (its long paragraphs are wrapped where they are made), and a path keeps
        // its line whole. The control is as large as the text, in the dialog's colours and without a border, so it
        // reads as the dialog's own text; past 60% of the display's height it scrolls, so stacked crashes keep the
        // buttons on screen.
        const int em = wxGetApp().em_unit();
        wxClientDC dc(this);
        dc.SetFont(wxGetApp().normal_font());
        const wxSize extent = dc.GetMultiLineTextExtent(notice);
        // Half an em under the last line, so a native line a little taller than the measured one keeps it in view
        const int text_height = std::max(extent.y, (notice.Freq('\n') + 1) * dc.GetCharHeight()) + em / 2;
        const int max_height = wxDisplay(wxGetApp().mainframe).GetClientArea().GetHeight() * 6 / 10;
        const bool scrolls = text_height > max_height;

        long style = wxTE_MULTILINE | wxTE_READONLY | wxBORDER_NONE;
#ifdef _WIN32
        // The native control shows a scrollbar whenever its style has one, so it has the vertical one only when the
        // text scrolls and never the horizontal one (wxTE_DONTWRAP): its width keeps every line whole
        if (!scrolls)
            style |= wxTE_NO_VSCROLL;
#else
        // The scrollbars show only when needed; a line wider than the control scrolls instead of wrapping
        style |= wxTE_DONTWRAP;
#endif
        NoticeText *text = new NoticeText(this, notice, style);
        text->SetFont(wxGetApp().normal_font());
#ifdef __APPLE__
        // The text view shows the dialog's own background and label colours
        text->SetBackgroundColour(text_view_colour(wxGetApp().get_window_default_clr()));
        text->SetForegroundColour(text_view_colour(wxGetApp().get_label_clr_default()));
#else
        text->SetBackgroundColour(wxGetApp().get_window_default_clr());
        text->SetForegroundColour(wxGetApp().get_label_clr_default());
#endif
        // Two em beyond the widest line for the native control's inner margins, which GetSizeFromTextSize() leaves
        // out of a borderless multi-line control
        text->SetMinSize(text->GetSizeFromTextSize(extent.x + 2 * em, scrolls ? max_height : text_height));
        content_sizer->Add(text, 1, wxEXPAND);

        if (save_project)
            add_notice_button(wxID_ANY, _L("Save project as..."), [this]() { save_project_as(); });
        add_notice_button(wxID_ANY, _L("Show recovery copy"), [copy]() { os::reveal_in_file_manager(copy); })
            ->Enable(file_present(copy));
        add_notice_button(wxID_ANY, _L("Open crash folder"), [reveal]() { os::reveal_in_file_manager(reveal); })
            ->Enable(!reveal.empty());
        add_notice_button(wxID_ANY, _L("Copy report"), [this, report]() { os::copy_to_clipboard(this, report); })
            ->Enable(!report.empty());
        wxButton *close = add_notice_button(wxID_CLOSE, _L("Close"), [this]() { EndModal(wxID_CLOSE); });
        close->SetDefault();
        // The text comes last in the tab order, so a focus given to the first control never lands in it
        text->MoveAfterInTabOrder(close);
        close->SetFocus();
        finalize();
#ifdef _WIN32
        // The dialog's theming gives every text control a border; this one has none. The control's outer size is
        // its minimum size, so the layout does not move.
        text->SetWindowStyle((text->GetWindowStyle() & ~wxBORDER_MASK) | wxBORDER_NONE);
#endif
        // Close has the focus once the window is up, whichever control the platform focused on showing it
        CallAfter([close]() { close->SetFocus(); });
    }

private:
    wxButton *add_notice_button(int id, const wxString &label, std::function<void()> action)
    {
        wxButton *btn = new wxButton(this, id, label);
        wxGetApp().SetWindowVariantForButton(btn);
        btn_sizer->Add(btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, GetScaledHorizSpacing());
        btn->Bind(wxEVT_BUTTON, [action](wxCommandEvent &) { action(); });
        return btn;
    }

    // The ordinary Save As in a healthy process: it suggests the original project's folder and name, and
    // replacing the original is the user's choice there
    void save_project_as()
    {
        MainFrame *frame = wxGetApp().mainframe;
        if (frame == nullptr)
            return;
        frame->save_project_as();
#ifdef _WIN32
        // The system file dialog enables its owner again when it closes, and this window is still modal over it.
        // The modal loop disabled the frame and enables it again when this window ends. On GTK and Cocoa the modal
        // loop disables nothing (the modal window alone blocks the frame's input), so a disable here would never be
        // undone and the frame would stay insensitive for the life of the process.
        if (IsModal())
            frame->Enable(false);
#endif
    }
};

// What the launch shows, gathered at post_init and shown shortly after
struct LaunchNotice
{
    std::vector<Crash> crashes;
    std::string render_notice;
    std::vector<crash::PendingCrash> seen; // pending files marked seen once the notice was shown
    std::vector<std::string> notice_files; // restart notices deleted then
    bool reopen_copy{false};               // the restart's recovery copy is loaded first
    bool collect_old_after{false};         // the crashed process was still alive when the files were collected
};

void show_now(const std::shared_ptr<LaunchNotice> &launch)
{
    GUI_App &app = wxGetApp();
    if (app.mainframe == nullptr)
        return;

    // The restarted editor reopens its recovery copy under the copy's own name, marked modified, and compares
    // what it loaded
    bool reopened = false;
    if (launch->reopen_copy && app.plater() != nullptr && !launch->crashes.empty())
    {
        Crash &restart = launch->crashes.front();
        Plater::RecoveryCounts loaded;
        if (app.plater()->load_recovery_copy(from_u8(restart.recovery_copy), from_u8(s_notice.original_project),
                                             loaded))
        {
            reopened = true;
            restart.reopened = true;
            // Objects, instances and volumes decide; a 3MF load may repair a mesh, so the triangles are only logged
            restart.incomplete = loaded.objects != s_notice.object_count ||
                                 loaded.instances != s_notice.instance_count || loaded.volumes != s_notice.volume_count;
            if (restart.incomplete)
                DBG_COUNT_LOAD("CRASH_RECOVERY_COUNT_MISMATCH");
            if (restart.incomplete || loaded.triangles != s_notice.triangle_count)
                BOOST_LOG_TRIVIAL(warning)
                    << "Crash restart: the recovery copy loaded " << loaded.objects << " objects, " << loaded.instances
                    << " instances, " << loaded.volumes << " volumes, " << loaded.triangles
                    << " triangles; the crashed process wrote " << s_notice.object_count << ", "
                    << s_notice.instance_count << ", " << s_notice.volume_count << ", " << s_notice.triangle_count;
        }
        else
        {
            DBG_COUNT_LOAD("CRASH_RECOVERY_COPY_NOT_OPENED");
            restart.copy_not_opened = true;
        }
    }

    wxString notice;
    std::string report;
    std::string reveal;
    std::string copy;
    for (const Crash &c : launch->crashes)
    {
        // Two blank lines between crashes, one between a crash's sections
        if (!notice.empty())
            notice += "\n\n\n";
        notice += crash_text(c);
        for (const std::string &path : c.kind == Crash::Kind::Event ? std::vector<std::string>{c.event_file} : c.files)
            if (boost::iends_with(path, ".txt"))
            {
                // Copy report: exactly the report's text, the reports one after another when there are several
                if (!report.empty())
                    report += "\n";
                report += read_file(path);
            }
        // Open crash folder selects the first crash file; with none on disk, the folder itself if it exists
        if (reveal.empty())
            reveal = c.kind == Crash::Kind::Event ? c.event_file : (c.files.empty() ? std::string() : c.files.front());
        if (boost::system::error_code ec; reveal.empty() && fs::is_directory(c.folder, ec))
            reveal = c.folder;
        if (copy.empty())
            copy = c.recovery_copy;
    }
    if (!launch->render_notice.empty())
        notice += "\n\n" + from_u8(launch->render_notice);

    CrashNoticeDialog dialog(notice, reopened, copy, reveal, report);
    dialog.ShowModal();

    // Shown: no later launch shows these crashes again
    for (const crash::PendingCrash &pending : launch->seen)
        crash::mark_seen(pending);
    // The crashed process that was still alive at the collection has ended by now: its own pending file, as the
    // collection names it, is marked seen too. Still alive, it is left for the next launch.
    if (launch->collect_old_after)
        for (const crash::PendingCrash &pending : crash::collect_pending(crash::ProcessKind::Gui))
            if (pending.pid == s_notice.old_pid && pending.start_time == s_notice.old_start_time)
                crash::mark_seen(pending);
    for (const std::string &path : launch->notice_files)
    {
        boost::system::error_code ec;
        fs::remove(path, ec);
    }

#ifdef PREFLIGHT_TEST_HOOKS
    // Under the test hooks' dismissal an instance a crash restarted closes itself once its notice was shown, so it
    // never outlives the harness that launched the crashed process. The crash gate keeps it running with
    // PREFLIGHT_CRASH_RESTART_STAY=1. The reopened copy is left unsaved on purpose, so the close asks nothing.
    if (s_have_notice && auto_dismiss_dialogs())
    {
        const char *stay = std::getenv("PREFLIGHT_CRASH_RESTART_STAY");
        if (stay == nullptr || std::string(stay) != "1")
            app.CallAfter(
                []()
                {
                    GUI_App &instance = wxGetApp();
                    if (instance.plater() != nullptr)
                        instance.plater()->reset_project_dirty_after_save();
                    if (instance.mainframe != nullptr)
                        instance.mainframe->Close(true);
                });
    }
#endif
}

// The restart's instance check ran while the crashed process still held the single-instance lock file. Once that
// process has ended, the restarted editor takes the lock as a first instance does at its start, so a later start
// hands its files over instead of opening a second window. On Windows the named mutex stays held by this process's
// own handle, so there is nothing to take.
void take_single_instance_lock()
{
#ifndef _WIN32
    if (!wxGetApp().is_editor())
        return;
    if (!Luminary::take_instance_lock())
    {
        DBG_COUNT_LOAD("CRASH_RESTART_LOCK_NOT_TAKEN");
        BOOST_LOG_TRIVIAL(error) << "Crash restart: the single-instance lock is still held after the crashed process "
                                    "ended, so a later start opens its own window";
    }
#endif
}

} // namespace

bool on_startup(int argc, char **argv)
{
    // Set once, before the viewer library loads anything and starts a thread
    libvgcode::set_thread_start_hook(&register_viewer_thread);

    // A dump-only helper takes one value, so the command-line parser reads no input file from it
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i] != nullptr ? argv[i] : "";
        if (arg == "--write-crash-dump")
        {
            os::write_dump_only(i + 1 < argc && argv[i + 1] != nullptr ? argv[i + 1] : "");
            return true;
        }
        if (boost::starts_with(arg, "--write-crash-dump="))
        {
            os::write_dump_only(arg.substr(std::string("--write-crash-dump=").size()));
            return true;
        }
    }

    std::string path;
    for (int i = 1; i < argc && path.empty(); ++i)
    {
        const std::string arg = argv[i] != nullptr ? argv[i] : "";
        if (arg == "--show-crash-report" && i + 1 < argc && argv[i + 1] != nullptr)
            path = argv[i + 1];
        else if (boost::starts_with(arg, "--show-crash-report="))
            path = arg.substr(std::string("--show-crash-report=").size());
    }
    if (path.empty())
        return false;

    s_notice_path = path;
    std::string error;
    crash::RestartNotice notice;
    // A path the file system calls cannot take throws: the notice is then not acted on, and the start goes on
    bool valid = false;
    try
    {
        valid = crash::read_restart_notice(path, notice, error) && notice_places_valid(notice, error);
    }
    catch (const std::exception &e)
    {
        error = std::string("a path of the notice cannot be read: ") + e.what();
    }
    if (!valid)
    {
        DBG_COUNT_LOAD("CRASH_NOTICE_INVALID");
        BOOST_LOG_TRIVIAL(error) << "Crash restart: the notice is not acted on: " << error;
        return false;
    }
    s_notice = notice;
    s_have_notice = true;

    // The crashed process still waits with its faulting thread intact: its dump is written from here, then it
    // is ended. A process already gone (or a PID now naming another process) gets neither. Either way the crash
    // folder owes the system's own report of its end, where the system writes one.
    if (!crash::is_same_process(notice.old_pid, notice.old_start_time, notice.old_start_ticks))
    {
        DBG_COUNT_LOAD("CRASH_DUMP_NO_PROCESS");
        BOOST_LOG_TRIVIAL(error) << "Crash restart: the crashed process has already ended, no dump";
        take_single_instance_lock();
        owe_restart_report();
        return false;
    }
    os::dump_crashed_process(notice);
    // A process that could not be ended keeps its lock, so nothing is taken then
    if (!crash::end_crashed_process(notice.old_pid, notice.old_start_time, notice.old_start_ticks))
    {
        DBG_COUNT_LOAD("CRASH_OLD_PROCESS_NOT_ENDED");
        BOOST_LOG_TRIVIAL(error) << "Crash restart: the crashed process could not be ended";
    }
    else
        take_single_instance_lock();
    owe_restart_report();
    return false;
}

void start_polling()
{
    if (s_timer != nullptr || s_shutdown)
        return;
#ifdef __linux__
    os::watch_display_loss();
#endif
    s_timer = new wxTimer();
    s_timer->Bind(wxEVT_TIMER, [](wxTimerEvent &) { on_tick(); });
    s_timer->Start(250);
}

void on_shutdown()
{
    if (s_shutdown)
        return;
    s_shutdown = true;
    crash::set_recovery_available(false);
    crash::set_phase_shutdown();
    if (s_timer != nullptr)
    {
        s_timer->Stop();
        delete s_timer;
        s_timer = nullptr;
    }
}

bool show_launch_notice(const std::string &render_notice)
{
    // A recovery the watchdog ended mid-copy left its .partial behind
    remove_stale_partial();

    auto launch = std::make_shared<LaunchNotice>();
    launch->render_notice = render_notice;

    // The restart's own crash, from its notice
    bool old_collected = false;
    if (s_have_notice)
    {
        Crash c;
        c.kind = Crash::Kind::Restarted;
        c.id = s_notice.crash_id;
        c.folder = s_notice.crash_folder;
        c.files = present_files({s_notice.crash_txt, s_notice.crash_ini, s_notice.crash_dmp});
        add_system_report(c, s_notice.crash_txt);
        if (file_present(s_notice.recovery_copy))
            c.recovery_copy = s_notice.recovery_copy;
        c.calibration = s_notice.calibration;
        c.upload_file = s_notice.upload_file;
        c.upload_printer = s_notice.upload_printer;
        launch->reopen_copy = !c.recovery_copy.empty() && wxGetApp().is_editor();
        launch->crashes.push_back(std::move(c));
        launch->notice_files.push_back(s_notice_path);
    }

    // The GUI and viewer processes that died since: their reports move into the crash folder, a marker with no
    // report gets what Windows recorded
    const crash::ProcessKind own_kind = wxGetApp().is_editor() ? crash::ProcessKind::Gui : crash::ProcessKind::Viewer;
    for (const crash::PendingCrash &pending : crash::collect_pending(crash::ProcessKind::Gui))
    {
        // A crash of the other application whose graphics question is still owed is left to that application
        if (crash::leave_for_graphics_question(own_kind, pending.kind,
                                               RenderCrashGuard::marker_exists(pending.kind == crash::ProcessKind::Gui,
                                                                               pending.pid)))
        {
            DBG_COUNT_LOAD("CRASH_PENDING_LEFT_FOR_GRAPHICS_QUESTION");
            continue;
        }
        launch->seen.push_back(pending);
        // The crashed process's own file, named by its PID and start, so an older dead process with that PID is shown
        if (s_have_notice && pending.pid == s_notice.old_pid && pending.start_time == s_notice.old_start_time)
        {
            old_collected = true;
            continue;
        }
        if (pending.is_reboot && !pending.has_report)
            continue; // a session the machine's restart ended, not a crash

        // A restart notice this process left when its restart did not come up names its recovery copy
        crash::RestartNotice left;
        std::string error;
        const std::string left_path = crash::restart_notice_path(pending.pid);
        const bool have_left = file_present(left_path) && crash::read_restart_notice(left_path, left, error) &&
                               left.old_pid == pending.pid && left.old_start_time == pending.start_time &&
                               notice_places_valid(left, error);
        if (file_present(left_path))
            launch->notice_files.push_back(left_path);

        Crash c;
        c.id = pending.crash_id;
        c.folder = crash::crash_folder(false);
        if (pending.has_report)
        {
            c.kind = Crash::Kind::Closed;
            if (const std::string base = crash::move_pending_to_crash_folder(pending); !base.empty())
            {
                // The dump a dump-only helper wrote; the reason it wrote none goes into the report
                const fs::path folder(c.folder);
                fold_dump_reason(folder, base);
                c.files = present_files({(folder / (base + ".txt")).string(), (folder / (base + ".ini")).string(),
                                         (folder / (base + ".dmp")).string()});
                add_system_report(c, (folder / (base + ".txt")).string());
            }
            if (have_left)
            {
                if (file_present(left.recovery_copy))
                    c.recovery_copy = left.recovery_copy;
                c.calibration = left.calibration;
                c.upload_file = left.upload_file;
                c.upload_printer = left.upload_printer;
            }
        }
        else if (const std::string copy = marker_system_report(pending, c.folder); !copy.empty())
        {
            // A fault the handler did not report: the system's own report is what was recorded, named by its ID
            c.kind = Crash::Kind::Closed;
            c.id = fs::path(copy).stem().string().substr(6);
            c.files.push_back(copy);
        }
        else
        {
            std::string values;
            const std::string base = crash::read_application_error_values(pending.pid, pending.start_time, values)
                                         ? crash::write_event_report(pending, values)
                                         : std::string();
            const std::string event_file = base.empty() ? std::string()
                                                        : (fs::path(c.folder) / (base + ".txt")).string();
            if (file_present(event_file))
            {
                c.kind = Crash::Kind::Event;
                c.event_file = event_file;
            }
            else if (pending.before_logon)
            {
                // Nothing was recorded and the session started before this logon: a shutdown or a sign-out ended
                // it, not a crash
                DBG_COUNT_LOAD("CRASH_MARKER_BEFORE_LOGON");
                continue;
            }
            else
            {
                DBG_COUNT_LOAD("CRASH_EVENT_NOT_FOUND");
                c.kind = Crash::Kind::Unrecorded;
            }
        }
        launch->crashes.push_back(std::move(c));
    }

    // The crashed process was ended at start-up but had not gone yet when the files were collected: its pending
    // file is collected again once the notice was shown
    launch->collect_old_after = s_have_notice && !old_collected;

    if (launch->crashes.empty())
    {
        // Only markers of sessions a restart of the machine ended: nothing to show, and they are done with
        for (const crash::PendingCrash &pending : launch->seen)
            crash::mark_seen(pending);
        return false;
    }

    // Shown once the splash screen has gone, from the event loop
    auto *timer = new wxTimer();
    timer->Bind(wxEVT_TIMER,
                [timer, launch](wxTimerEvent &)
                {
                    timer->Stop();
                    // The app is already shutting down (closed within the delay, by the user or by a test hook): no
                    // dialog over a frame that is going; the pending files stay unseen for the next launch
                    if (s_shutdown)
                    {
                        wxGetApp().CallAfter([timer]() { delete timer; });
                        return;
                    }
                    // The notice's dialogs run event loops: the timer, and with it this handler and its copy of
                    // `launch`, is deleted only once the notice is done
                    const std::shared_ptr<LaunchNotice> keep = launch;
                    show_now(keep);
                    wxGetApp().CallAfter([timer]() { delete timer; });
                });
    timer->StartOnce(1500);
    return true;
}

} // namespace CrashRecovery
} // namespace DSKY

#else // !PREFLIGHT_CRASH_REPORT

namespace DSKY
{
namespace CrashRecovery
{

bool on_startup(int, char **)
{
    return false;
}
void start_polling() {}
void on_shutdown() {}
bool show_launch_notice(const std::string &)
{
    return false;
}

} // namespace CrashRecovery
} // namespace DSKY

#endif // PREFLIGHT_CRASH_REPORT

#ifdef _WIN32

namespace DSKY
{
namespace CrashRecovery
{

std::wstring quote_argument(const std::wstring &arg)
{
    // A backslash run before a quote doubles, the quote itself is escaped
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg)
    {
        if (c == L'\\')
        {
            ++backslashes;
            continue;
        }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

} // namespace CrashRecovery
} // namespace DSKY

#endif // _WIN32
