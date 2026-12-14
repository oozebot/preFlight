///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "RenderCrashGuard.hpp"

#include "GUI.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/platform/process/Process.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cstdlib>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace DSKY
{
using Luminary::AppConfig;

namespace
{

constexpr size_t MARKER_MAX_BYTES = 4096;

const char *const KEY_LIGHTING = "canvas_lighting_quality";
const char *const KEY_SSAA = "canvas_ssaa_scale";
const char *const KEY_MSAA = "canvas_msaa";

// The supersampling scale and the MSAA sample count, to tell a heavier value from a lighter one
double ssaa_weight(const std::string &value)
{
    char *end = nullptr;
    const double scale = std::strtod(value.c_str(), &end);
    return end != value.c_str() && *end == '\0' && scale > 1.0 ? scale : 1.0;
}

// Auto takes up to 8x
int msaa_weight(const std::string &value)
{
    if (value == "0")
        return 0;
    const int samples = std::atoi(value.c_str());
    return samples > 0 ? samples : 8;
}

// Each setting's AppConfig key and the Settings member that holds it
const std::pair<const char *, std::string RenderCrashGuard::Settings::*> SETTING_KEYS[] = {
    {KEY_LIGHTING, &RenderCrashGuard::Settings::lighting},
    {KEY_SSAA, &RenderCrashGuard::Settings::ssaa},
    {KEY_MSAA, &RenderCrashGuard::Settings::msaa}};

RenderCrashGuard::Settings settings_of(const AppConfig &config, const std::string &msaa)
{
    return {config.get(KEY_LIGHTING), config.get(KEY_SSAA), msaa};
}

std::string describe(const RenderCrashGuard::Settings &settings)
{
    return "lighting=" + settings.lighting + ", ssaa=" + settings.ssaa + ", msaa=" + settings.msaa;
}

std::string marker_text(int rung, const RenderCrashGuard::Settings &settings)
{
    std::ostringstream out;
    out << "rung=" << rung << "\n"
        << "lighting=" << settings.lighting << "\n"
        << "ssaa=" << settings.ssaa << "\n"
        << "msaa=" << settings.msaa << "\n";
    return out.str();
}

// A marker that cannot be read is still a session that ended unproven; its rung is 0 and its settings unknown
void parse_marker(const std::string &text, int &rung, RenderCrashGuard::Settings &settings)
{
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "rung")
            rung = std::clamp(std::atoi(value.c_str()), 0, RenderCrashGuard::MAX_RUNG);
        else if (key == "lighting")
            settings.lighting = value;
        else if (key == "ssaa")
            settings.ssaa = value;
        else if (key == "msaa")
            settings.msaa = value;
    }
}

// The settings the rung lowers `settings` to. Rungs are cumulative, so a lowering whose values never reached the disk
// is repeated by the next rung.
RenderCrashGuard::Settings lowered_to(RenderCrashGuard::Settings settings, int rung)
{
    if (settings.lighting == "full")
        settings.lighting = "enhanced";
    if (ssaa_weight(settings.ssaa) > 1.0)
        settings.ssaa = "off";
    if (msaa_weight(settings.msaa) > msaa_weight("auto"))
        settings.msaa = "auto";
    if (rung >= 2)
    {
        settings.lighting = "basic";
        settings.msaa = "0";
    }
    return settings;
}

std::string setting_label(const std::string &key)
{
    if (key == KEY_LIGHTING)
        return _u8L("Lighting quality");
    if (key == KEY_SSAA)
        return _u8L("Supersampling (SSAA)");
    return _u8L("Anti-aliasing (MSAA)");
}

// The value as the Performance tab's dropdown names it
std::string value_label(const std::string &key, const std::string &value)
{
    if (key == KEY_LIGHTING)
    {
        if (value == "basic")
            return _u8L("Basic");
        if (value == "enhanced")
            return _u8L("Enhanced");
        if (value == "full")
            return _u8L("Full (shadows + AO)");
        if (value == "auto")
            return _u8L("Auto (detect GPU)");
        return value;
    }
    if (key == KEY_SSAA)
    {
        if (value == "off")
            return _u8L("Off");
        if (value == "1.5")
            return _u8L("1.5x");
        if (value == "2")
            return _u8L("2x");
        return value;
    }
    if (value == "auto")
        return _u8L("Auto (detect GPU)");
    if (value == "0")
        return _u8L("Off");
    if (value == "2")
        return _u8L("2x");
    if (value == "4")
        return _u8L("4x");
    if (value == "8")
        return _u8L("8x");
    if (value == "16")
        return _u8L("16x");
    return value;
}

// How a session whose marker was left ended, from its process's crash report
enum class SessionEnd
{
    Drawing,    // a fault while a frame of the 3D view was open
    NotDrawing, // a fault elsewhere, on the UI thread or a thread preFlight registered
    Unknown,    // no report (the report switched off, a debugger, a kill, a hang or a power loss), or a fault outside
                // a frame on a thread preFlight did not register, such as a driver's worker
};

// Returns the markers' folder. It is outside the cache folder, which a configuration import copies from another
// installation.
boost::filesystem::path marker_dir()
{
    return boost::filesystem::path(Luminary::data_dir()) / "renderer";
}

// "editor_" or "gcodeviewer_": each app mode rescues the AppConfig it reads
std::string marker_prefix(bool editor)
{
    return editor ? "editor_" : "gcodeviewer_";
}

SessionEnd session_end(uint32_t pid, const std::vector<Luminary::crash::PendingCrash> &pending)
{
    SessionEnd end = SessionEnd::Unknown;
    if (pid == 0)
        return end;
    bool foreign = false;
    for (const Luminary::crash::PendingCrash &report : pending)
    {
        if (report.pid != pid || !report.has_report)
            continue;
        if (report.drawing)
            return SessionEnd::Drawing;
        // A driver's thread can fault just after a frame closed, so its report does not rule out drawing
        if (report.foreign_thread)
            foreign = true;
        else
            end = SessionEnd::NotDrawing;
    }
    return foreign ? SessionEnd::Unknown : end;
}

// The question, asked before any window of the application exists. Lower settings is the Yes button; Keep settings
// is the No button and the default, which Escape, closing the window and the test hooks' dismissal also answer.
bool ask_to_lower(bool drawing, const RenderCrashGuard::Settings &before, const RenderCrashGuard::Settings &after)
{
    std::string text = drawing
                           ? _u8L("preFlight crashed while drawing the 3D view. Lower the graphics settings one step?")
                           : _u8L("preFlight crashed before the 3D view loaded. If this keeps happening, lowering "
                                  "the graphics settings may help. Lower them one step?");
    text += "\n";
    for (const auto &[key, member] : SETTING_KEYS)
    {
        if (before.*member == after.*member)
            continue;
        // TRN A graphics setting the startup question offers to lower. %1% is the setting, %2% its value now, %3%
        // the value it would be lowered to.
        text += "\n" + format(_u8L("%1%: %2% to %3%."), setting_label(key), value_label(key, before.*member),
                              value_label(key, after.*member));
    }
    RichMessageDialog dialog(nullptr, from_u8(text), _L("Graphics settings"),
                             wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
    dialog.SetYesNoLabels(_L("Lower settings"), _L("Keep settings"));
    dialog.SetEscapeId(wxID_NO);
    return dialog.ShowModal() == wxID_YES;
}

#ifdef _WIN32

// Held with no share for writing or deleting: a process that can open it with delete access knows its owner is gone
HANDLE create_held(const boost::filesystem::path &path)
{
    return ::CreateFileW(path.wstring().c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
}

// Replaces the content and flushes it to the disk
bool rewrite(HANDLE handle, const std::string &text)
{
    LARGE_INTEGER zero{};
    DWORD written = 0;
    return ::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN) && ::SetEndOfFile(handle) &&
           ::WriteFile(handle, text.data(), DWORD(text.size()), &written, nullptr) && written == DWORD(text.size()) &&
           ::FlushFileBuffers(handle);
}

// Marked for deletion while still held, so no other process can open it in between, then closed
bool delete_held(HANDLE handle, const boost::filesystem::path &path)
{
    FILE_DISPOSITION_INFO disposition{TRUE};
    const BOOL marked = ::SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition));
    ::CloseHandle(handle);
    // Wine lacks the disposition call
    return marked || ::DeleteFileW(path.wstring().c_str()) != 0;
}

// Opens a marker only when no live process holds it
HANDLE open_dead(const boost::filesystem::path &path)
{
    return ::CreateFileW(path.wstring().c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
}

std::string read_all(HANDLE handle)
{
    std::string text(MARKER_MAX_BYTES, '\0');
    DWORD read = 0;
    if (!::ReadFile(handle, text.data(), DWORD(text.size()), &read, nullptr))
        read = 0;
    text.resize(read);
    return text;
}

#else

// Replaces the content and flushes it to the disk
bool rewrite(int fd, const std::string &text)
{
    if (::ftruncate(fd, 0) != 0)
        return false;
    size_t done = 0;
    while (done < text.size())
    {
        const ssize_t n = ::pwrite(fd, text.data() + done, text.size() - done, off_t(done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        done += size_t(n);
    }
    return ::fsync(fd) == 0;
}

// The directory entry of a renamed file reaches the disk with the directory
void sync_directory(const boost::filesystem::path &dir)
{
    const int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0)
    {
        ::fsync(fd);
        ::close(fd);
    }
}

// Locked for the life of the process: a process that can lock it knows its owner is gone. It is written and locked
// under a temporary name first, so no other process ever finds it unlocked while its owner lives.
int create_held(const boost::filesystem::path &path, const std::string &text)
{
    const boost::filesystem::path temp = path.string() + ".tmp";
    const int fd = ::open(temp.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0 || !rewrite(fd, text) || ::rename(temp.c_str(), path.c_str()) != 0)
    {
        ::unlink(temp.c_str());
        ::close(fd);
        return -1;
    }
    sync_directory(path.parent_path());
    return fd;
}

// Unlinked while still locked, so no other process can open it in between, then closed
bool delete_held(int fd, const boost::filesystem::path &path)
{
    const bool removed = ::unlink(path.c_str()) == 0;
    ::close(fd);
    return removed;
}

// Opens a marker only when no live process holds its lock
int open_dead(const boost::filesystem::path &path)
{
    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
    {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::string read_all(int fd)
{
    std::string text(MARKER_MAX_BYTES, '\0');
    const ssize_t n = ::pread(fd, text.data(), text.size(), 0);
    text.resize(n > 0 ? size_t(n) : 0);
    return text;
}

#endif // _WIN32

} // namespace

RenderCrashGuard &RenderCrashGuard::get()
{
    static RenderCrashGuard s_guard;
    return s_guard;
}

RenderCrashGuard::Settings RenderCrashGuard::current_settings(const AppConfig &config) const
{
    return settings_of(config, m_session_msaa);
}

bool RenderCrashGuard::marker_exists(bool editor, uint32_t pid)
{
    if (pid == 0)
        return false;
    boost::system::error_code ec;
    return boost::filesystem::exists(marker_dir() / (marker_prefix(editor) + std::to_string(pid) + ".ini"), ec);
}

void RenderCrashGuard::set_paths(bool editor)
{
    m_dir = marker_dir();
    m_prefix = marker_prefix(editor);
#ifdef __linux__
    // The process id a crash report names; get_current_pid() is a random instance id there
    const unsigned pid = unsigned(::getpid());
#else
    const unsigned pid = Luminary::get_current_pid();
#endif
    m_path = m_dir / (m_prefix + std::to_string(pid) + ".ini");
}

void RenderCrashGuard::ask_after_crash(AppConfig &config, bool editor)
{
    if (m_asked)
        return;
    m_asked = true;
    set_paths(editor);

    const std::vector<Marker> dead = take_dead_markers();
    if (dead.empty())
        return;

    // Each dead session is matched by its PID with the crash report its process left, which the crash notice shows
    // later in this launch
    const std::vector<Luminary::crash::PendingCrash> pending = Luminary::crash::collect_pending(
        Luminary::crash::ProcessKind::Gui);
    const Marker *drawing = nullptr;
    const Marker *unknown = nullptr;
    for (const Marker &marker : dead)
    {
        // Instances that ended together leave one marker each; the highest rung carries on, whatever the answer
        m_rung = std::max(m_rung, marker.rung);
        const SessionEnd end = session_end(marker.pid, pending);
        if (end == SessionEnd::NotDrawing)
        {
            // The crash report places the fault outside drawing: nothing about graphics is asked or changed
            DBG_COUNT_LOAD("RENDER_CRASH_GUARD_NOT_DRAWING");
            BOOST_LOG_TRIVIAL(warning) << "Render crash guard: the session of process " << marker.pid
                                       << " ended with unproven render settings " << describe(marker.settings)
                                       << ", but its crash report places the fault outside drawing";
            continue;
        }
        const Marker *&kept = end == SessionEnd::Drawing ? drawing : unknown;
        if (kept == nullptr || marker.rung > kept->rung)
            kept = &marker;
    }
    if (drawing != nullptr)
        offer_lower(config, *drawing, true);
    else if (unknown != nullptr)
        offer_lower(config, *unknown, false);
}

void RenderCrashGuard::start_session(AppConfig &config, bool editor)
{
    ask_after_crash(config, editor);

    m_session_msaa = config.get(KEY_MSAA);
    m_started = true;
    // The canvases' MSAA probe, the GL context and the shader compilation all come before the first frame
    arm(current_settings(config));
}

void RenderCrashGuard::end_session()
{
    delete_marker();
    m_started = false;
}

void RenderCrashGuard::disarm()
{
    delete_marker();
}

std::vector<RenderCrashGuard::Marker> RenderCrashGuard::take_dead_markers() const
{
    std::vector<boost::filesystem::path> candidates;
    boost::system::error_code ec;
    for (boost::filesystem::directory_iterator it(m_dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        if (name.size() > m_prefix.size() && name.compare(0, m_prefix.size(), m_prefix) == 0 &&
            it->path().extension().string() == ".ini")
            candidates.push_back(it->path());
    }

    std::vector<Marker> dead;
    for (const boost::filesystem::path &path : candidates)
    {
        // A marker its process still holds belongs to a running session
#ifdef _WIN32
        const HANDLE handle = open_dead(path);
        if (handle == INVALID_HANDLE_VALUE)
            continue;
        const std::string text = read_all(handle);
        const bool deleted = delete_held(handle, path);
#else
        const int fd = open_dead(path);
        if (fd < 0)
            continue;
        const std::string text = read_all(fd);
        const bool deleted = delete_held(fd, path);
#endif
        if (!deleted)
            BOOST_LOG_TRIVIAL(error) << "Render crash guard: the marker " << path.string()
                                     << " could not be deleted and will be read again at the next launch";
        Marker marker;
        // <prefix><pid>.ini
        marker.pid = uint32_t(std::strtoul(path.filename().string().c_str() + m_prefix.size(), nullptr, 10));
        parse_marker(text, marker.rung, marker.settings);
        dead.push_back(marker);
    }
    return dead;
}

void RenderCrashGuard::offer_lower(AppConfig &config, const Marker &crashed, bool drawing)
{
    const char *const how = drawing ? "while drawing" : "without a crash report that rules out drawing";
    const Settings before = settings_of(config, config.get(KEY_MSAA));
    // Past the last rung nothing is offered
    Settings after = before;
    int rung = crashed.rung + 1;
    if (crashed.rung < MAX_RUNG)
    {
        after = lowered_to(before, rung);
        // A rung that changes nothing would start this session with the settings that just ended one
        if (after == before && rung < MAX_RUNG && crashed.settings == before)
            after = lowered_to(before, ++rung);
    }
    if (after == before)
    {
        // Past the last rung, or already as low as the ladder goes: this session starts as the one that ended
        DBG_COUNT_LOAD("RENDER_CRASH_GUARD_EXHAUSTED");
        BOOST_LOG_TRIVIAL(error) << "Render crash guard: the previous session ended " << how << " with "
                                 << describe(crashed.settings) << " at rescue rung " << crashed.rung
                                 << "; nothing lower is left, render settings stay " << describe(before);
        return;
    }

    if (drawing)
    {
        DBG_COUNT_LOAD("RENDER_CRASH_GUARD_ASK_DRAWING");
    }
    else
    {
        DBG_COUNT_LOAD("RENDER_CRASH_GUARD_ASK_UNCERTAIN");
    }
    if (!ask_to_lower(drawing, before, after))
    {
        // The next crash with these settings offers the same rung again
        DBG_COUNT_LOAD("RENDER_CRASH_GUARD_KEEP");
        BOOST_LOG_TRIVIAL(warning) << "Render crash guard: the previous session ended " << how << " with "
                                   << describe(crashed.settings) << "; the user kept " << describe(before);
        return;
    }

    DBG_COUNT_LOAD("RENDER_CRASH_GUARD_LOWER");
    for (const auto &[key, member] : SETTING_KEYS)
        if (after.*member != before.*member)
        {
            config.set(key, after.*member);
            m_lowered.emplace_back(key, after.*member);
        }
    // On the disk before the canvases are created, in case this session ends the same way
    config.save();
    m_rung = rung;
    m_lowered_uncertain = !drawing;
    BOOST_LOG_TRIVIAL(warning) << "Render crash guard: the previous session ended " << how << " with "
                               << describe(crashed.settings) << "; the user lowered rescue rung " << rung << ", "
                               << describe(before) << " to " << describe(after);
}

void RenderCrashGuard::arm(const Settings &settings)
{
    m_armed = true;
    m_armed_settings = settings;
    m_frames_run = 0;
    if (write_marker(settings))
    {
        BOOST_LOG_TRIVIAL(debug) << "Render crash guard: armed for " << describe(settings) << ", rung " << m_rung;
        return;
    }
    // These settings run unguarded: a crash under them is not asked about at the next launch
    DBG_COUNT_LOAD("RENDER_CRASH_GUARD_WRITE_FAILED");
    BOOST_LOG_TRIVIAL(error) << "Render crash guard: the marker " << m_path.string() << " could not be written";
}

bool RenderCrashGuard::write_marker(const Settings &settings)
{
    const std::string text = marker_text(m_rung, settings);
#ifdef _WIN32
    if (m_handle == nullptr)
    {
        boost::system::error_code ec;
        boost::filesystem::create_directories(m_dir, ec);
        const HANDLE handle = create_held(m_path);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        m_handle = handle;
    }
    return rewrite(static_cast<HANDLE>(m_handle), text);
#else
    if (m_fd < 0)
    {
        boost::system::error_code ec;
        boost::filesystem::create_directories(m_dir, ec);
        m_fd = create_held(m_path, text);
        return m_fd >= 0;
    }
    return rewrite(m_fd, text);
#endif
}

void RenderCrashGuard::delete_marker()
{
    m_armed = false;
    m_frames_run = 0;
    m_frame_armed = false;
#ifdef _WIN32
    if (m_handle == nullptr)
        return;
    const bool deleted = delete_held(static_cast<HANDLE>(m_handle), m_path);
    m_handle = nullptr;
#else
    if (m_fd < 0)
        return;
    const bool deleted = delete_held(m_fd, m_path);
    m_fd = -1;
#endif
    if (!deleted)
    {
        // The next launch reads the marker as a session that ended unproven without a crash report, and asks
        DBG_COUNT_LOAD("RENDER_CRASH_GUARD_DELETE_FAILED");
        BOOST_LOG_TRIVIAL(error) << "Render crash guard: the marker " << m_path.string() << " could not be deleted";
    }
}

void RenderCrashGuard::before_frame(const AppConfig *config)
{
    m_frame_armed = false;
    if (!m_started || config == nullptr)
        return;
    const Settings settings = current_settings(*config);
    if (m_proven_valid && settings == m_proven)
    {
        // Back on proven settings: the armed ones are no longer drawn
        if (m_armed)
            delete_marker();
        return;
    }
    if (!m_armed || settings != m_armed_settings)
        arm(settings);
    m_frame_armed = true;

#ifdef PREFLIGHT_TEST_HOOKS
    // PREFLIGHT_RENDER_CRASH_AFTER_ARM=1: the process dies before the first frame drawn under armed settings, with
    // the marker on the disk, as a driver crash on that frame would
    static const bool crash_after_arm = []()
    {
        const char *env = std::getenv("PREFLIGHT_RENDER_CRASH_AFTER_ARM");
        return env != nullptr && std::string(env) == "1";
    }();
#ifdef _WIN32
    const bool marker_held = m_handle != nullptr;
#else
    const bool marker_held = m_fd >= 0;
#endif
    if (crash_after_arm && marker_held)
    {
        BOOST_LOG_TRIVIAL(warning) << "Render crash guard: aborting after arming (PREFLIGHT_RENDER_CRASH_AFTER_ARM)";
#ifdef _MSC_VER
        // No abort message box or error report dialog to hold the test up
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
        std::abort();
    }
#endif // PREFLIGHT_TEST_HOOKS
}

bool RenderCrashGuard::after_frame(bool ran)
{
    if (!m_frame_armed)
        return false;
    m_frame_armed = false;
    if (!ran)
        return false;
    if (++m_frames_run < PROVING_FRAMES)
        return true;

    m_proven = m_armed_settings;
    m_proven_valid = true;
    m_rung = 0;
    BOOST_LOG_TRIVIAL(debug) << "Render crash guard: proven " << describe(m_proven);
    delete_marker();
    return false;
}

std::string RenderCrashGuard::rescue_notice() const
{
    if (m_lowered.empty())
        return {};
    // The user chose Lower at startup; without a crash report the end is not named as drawing
    std::string text = m_lowered_uncertain
                           ? _u8L("preFlight crashed before the 3D view loaded. These graphics settings were "
                                  "lowered:")
                           : _u8L("preFlight crashed while drawing the 3D view. These graphics settings were "
                                  "lowered:");
    for (const auto &[key, value] : m_lowered)
        text += "\n" + setting_label(key) + ": " + value_label(key, value);
    text += "\n" + format(_u8L("They can be changed back in %1%."), _u8L("Preferences") + " > " + _u8L("Performance"));
    return text;
}

} // namespace DSKY
