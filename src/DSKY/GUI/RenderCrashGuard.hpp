///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <boost/filesystem/path.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{
class AppConfig;
}

namespace DSKY
{

// Keeps a render setting that crashes the graphics driver on its first frames from crashing every later launch.
// Before the first frames under render settings this process has not proven, a marker file naming them is written
// and flushed to disk; after PROVING_FRAMES completed frames that ran them it is deleted. The process holds its
// marker locked while it lives, so a marker found unlocked at the next launch means that session ended before it
// proved those settings. The launch reads that process's crash report: a fault while drawing the 3D view, a fault on a
// thread preFlight did not register (a driver's), or no report at all, has the launch ask whether to lower the
// settings one rung, before any canvas or GL context exists; a fault elsewhere on the UI thread or a thread preFlight
// registered changes nothing. Nothing is lowered without the user's answer, and a crash under lowered settings
// offers the next rung. Used from the UI thread only.
class RenderCrashGuard
{
public:
    // The render preferences a frame is drawn with, as AppConfig holds them
    struct Settings
    {
        std::string lighting; // canvas_lighting_quality
        std::string ssaa;     // canvas_ssaa_scale
        std::string msaa;     // canvas_msaa the canvases were created with

        bool operator==(const Settings &rhs) const
        {
            return lighting == rhs.lighting && ssaa == rhs.ssaa && msaa == rhs.msaa;
        }
        bool operator!=(const Settings &rhs) const { return !(*this == rhs); }
    };

    // Completed frames that ran the armed settings before they count as proven
    static constexpr int PROVING_FRAMES = 3;
    // The last rung of the rescue ladder: rung 1 turns Full lighting, supersampling and MSAA above Auto's cap down,
    // rung 2 also sets Basic lighting and MSAA off
    static constexpr int MAX_RUNG = 2;

    static RenderCrashGuard &get();

    // Startup, after AppConfig is loaded and before the splash screen and any canvas or GL context exist: when a
    // session of this app mode ended with unproven render settings while drawing the 3D view (its crash report says
    // so), on a thread preFlight did not register, or without a crash report, asks whether to lower them one rung,
    // and lowers and saves them only on Lower.
    // Each dead session's marker is deleted as it is read, so one crash is asked about once. Runs once per process.
    void ask_after_crash(Luminary::AppConfig &config, bool editor);
    // Startup, before any canvas or GL context exists: runs ask_after_crash() if it has not run, then arms for this
    // session's first frames
    void start_session(Luminary::AppConfig &config, bool editor);
    // A clean exit or a failed start: deletes the marker and stops guarding
    void end_session();
    // The process image is about to be replaced: deletes the marker, and guarding goes on if it is not
    void disarm();

    // Before a frame's first GL work: arms when the frame's settings are neither proven nor already armed
    void before_frame(const Luminary::AppConfig *config);
    // After the swap returned. `ran` is false when a temporary block kept a requested feature from running, and then
    // the frame does not count. Returns true while the armed settings still need frames that run them.
    bool after_frame(bool ran);

    // What the user chose to lower at startup, as notification text; empty when nothing was lowered
    std::string rescue_notice() const;

    // Returns true when the render marker of process `pid` exists in the data directory, the editor's when `editor` is
    // set and the G-code viewer's otherwise. Such a session ended, or still runs, with render settings it had not
    // proven. Only the file's existence is tested.
    static bool marker_exists(bool editor, uint32_t pid);

private:
    struct Marker
    {
        uint32_t pid{0}; // the process that wrote it, from its file name; 0 when the name holds none
        int rung{0};
        Settings settings;
    };

    RenderCrashGuard() = default;
    RenderCrashGuard(const RenderCrashGuard &) = delete;
    RenderCrashGuard &operator=(const RenderCrashGuard &) = delete;

    Settings current_settings(const Luminary::AppConfig &config) const;
    void set_paths(bool editor);
    // Markers of this app mode whose process is gone; each is read and deleted
    std::vector<Marker> take_dead_markers() const;
    // Offers the next rung below the settings `crashed` ended with; `drawing` says its crash report places the end in
    // a frame of the 3D view, else it had no report or one that cannot rule out drawing
    void offer_lower(Luminary::AppConfig &config, const Marker &crashed, bool drawing);
    void arm(const Settings &settings);
    bool write_marker(const Settings &settings);
    void delete_marker();

    bool m_started{false};
    // ask_after_crash() has run in this process
    bool m_asked{false};
    boost::filesystem::path m_dir;
    // "editor_" or "gcodeviewer_": each app mode rescues the AppConfig it reads
    std::string m_prefix;
    boost::filesystem::path m_path;
    // The canvases' pixel format is chosen once per process, from this value
    std::string m_session_msaa;
    // The rescue rung this session started at, carried into every marker until settings are proven
    int m_rung{0};

    bool m_proven_valid{false};
    Settings m_proven;
    bool m_armed{false};
    Settings m_armed_settings;
    int m_frames_run{0};
    // The frame in flight is drawn with the armed settings
    bool m_frame_armed{false};

    // Settings the user chose to lower, which the notice names: the AppConfig key and its value now
    std::vector<std::pair<std::string, std::string>> m_lowered;
    // The lowering followed a session whose crash report did not place it in drawing, so the notice does not name it
    bool m_lowered_uncertain{false};

    // The held marker: a HANDLE on Windows, a file descriptor elsewhere
#ifdef _WIN32
    void *m_handle{nullptr};
#else
    int m_fd{-1};
#endif
};

} // namespace DSKY
