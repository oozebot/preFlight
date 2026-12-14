///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace Luminary
{

// The file arguments of a start, sorted by what the window does with each, in the command line's order.
struct StartFiles
{
    std::vector<std::string> load;    // names something that exists: handed to the loader
    std::vector<std::string> missing; // not empty, names nothing that exists: reported, not loaded
    size_t empty_count = 0;           // empty arguments: dropped
};

// exists answers whether a path names something in the file system and does not throw. It is asked once per
// argument that is not empty, in order, and never for an empty one. An argument of blanks is not empty; nothing is
// trimmed, unquoted or de-duplicated.
StartFiles classify_start_files(const std::vector<std::string> &arguments,
                                const std::function<bool(const std::string &)> &exists);

// What a command line holds that decides where the files of a window start are read.
struct StartKind
{
    bool starts_window = false;      // the run opens a window
    bool has_action = false;         // an action option is given
    bool has_cut = false;            // --cut is given
    bool has_setting_option = false; // a print, filament or printer setting is given as an option
    bool has_profile_option = false; // a profile is named by an option
};

// True when the window reads the start's files itself and the console's loader is not run.
bool window_reads_start_files(const StartKind &kind);

// What a start is, for the crash report.
enum class StartProcess
{
    Window,
    Console,
    Viewer
};

struct StartProcessFacts
{
    bool viewer_name = false;    // started under a name that ends in gcodeviewer; never on Windows
    bool viewer_action = false;  // --gcodeviewer
    bool one_gcode_file = false; // one input file, an existing G-code file, and no --load
    bool starts_window = false;  // no action and no --cut, or an OpenGL option
};

// The viewer where the start opens it: under the viewer's name, by its action, or on one
// G-code file. Otherwise the window where the start opens one, and the console where not.
StartProcess start_process(const StartProcessFacts &facts);

} // namespace Luminary
