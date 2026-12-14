///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "luminary/platform/instance/StartFiles.hpp"

namespace Luminary
{

StartFiles classify_start_files(const std::vector<std::string> &arguments,
                                const std::function<bool(const std::string &)> &exists)
{
    StartFiles files;
    for (const std::string &argument : arguments)
    {
        // An empty argument names nothing and the file system is not asked about it
        if (argument.empty())
            ++files.empty_count;
        else if (exists(argument))
            files.load.push_back(argument);
        else
            files.missing.push_back(argument);
    }
    return files;
}

bool window_reads_start_files(const StartKind &kind)
{
    return kind.starts_window && !kind.has_action && !kind.has_cut && !kind.has_setting_option &&
           !kind.has_profile_option;
}

StartProcess start_process(const StartProcessFacts &facts)
{
    // The viewer opens under its name, by its action or on one G-code file, whatever else the start holds
    if (facts.viewer_name || facts.viewer_action || facts.one_gcode_file)
        return StartProcess::Viewer;
    return facts.starts_window ? StartProcess::Window : StartProcess::Console;
}

} // namespace Luminary
