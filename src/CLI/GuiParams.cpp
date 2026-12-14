///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <string>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/iostream.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "CLI.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
// is_gcode_file, which this file reached transitively until Slicing.hpp stopped carrying the
// Utils.hpp umbrella.
#include "luminary/platform/files/FileIO.hpp"

#ifdef PREFLIGHT_GUI

namespace Luminary::CLI
{

#ifndef _WIN32
std::string gcodeviewer_start_name(const char *argv0)
{
    if (argv0 == nullptr)
        return std::string();
    const std::string name = boost::filesystem::path(argv0).filename().string();
    return boost::algorithm::iends_with(name, "gcodeviewer") ? name : std::string();
}
#endif // _WIN32

bool init_gui_params(DSKY::GUI_InitParams &gui_params, int argc, char **argv, Data &cli)
{
    bool start_gui = false;

    gui_params.argc = argc;
    gui_params.argv = argv;
    gui_params.input_files = cli.input_files;

    if (cli.misc_config.has("opengl-aa"))
    {
        start_gui = true;
        gui_params.opengl_aa = true;
    }

    // are we starting as gcodeviewer ?
    if (cli.actions_config.has("gcodeviewer"))
    {
        start_gui = true;
        gui_params.start_as_gcodeviewer = true;
    }
#ifndef _WIN32
    else
    {
        // On Unix systems, the preFlight binary may be symlinked to give the application a different meaning.
        gui_params.start_as_gcodeviewer = !gcodeviewer_start_name(argv[0]).empty();
    }
#endif // _WIN32

    if (cli.misc_config.has("opengl-version"))
    {
        const Semver opengl_minimum = Semver(3, 2, 0);
        const std::string opengl_version_str = cli.misc_config.opt_string("opengl-version");
        boost::optional<Semver> semver = Semver::parse(opengl_version_str);
        if (semver.has_value() && (*semver) >= opengl_minimum)
        {
            std::pair<int, int> &version = gui_params.opengl_version;
            version.first = semver->maj();
            version.second = semver->min();
            if (std::find(DSKY::OpenGLVersions::core.begin(), DSKY::OpenGLVersions::core.end(),
                          std::make_pair(version.first, version.second)) == DSKY::OpenGLVersions::core.end())
            {
                version = {0, 0};
                boost::nowide::cerr << "Required OpenGL version " << opengl_version_str
                                    << " not recognized.\n Option 'opengl-version' ignored." << std::endl;
            }
        }
        else
            boost::nowide::cerr << "Required OpenGL version " << opengl_version_str
                                << " is invalid. Must be greater than or equal to " << opengl_minimum.to_string()
                                << "\n Option 'opengl-version' ignored." << std::endl;
        start_gui = true;
    }

    if (cli.misc_config.has("opengl-compatibility"))
    {
        start_gui = true;
        gui_params.opengl_compatibility_profile = true;
        // reset version as compatibility profile always take the highest version
        // supported by the graphic card
        gui_params.opengl_version = std::make_pair(0, 0);
    }

    if (cli.misc_config.has("opengl-debug"))
    {
        start_gui = true;
        gui_params.opengl_debug = true;
    }

    if (cli.misc_config.has("delete-after-load"))
    {
        // An explicit 0 or false keeps the files; any other value deletes them
        const std::string value = cli.misc_config.opt_string("delete-after-load");
        gui_params.delete_after_load = value != "0" && !boost::iequals(value, "false");
    }

    if (!gui_params.start_as_gcodeviewer && !cli.input_config.has("load"))
    {
        // Read input file(s) if any and check if can start GcodeViewer. A name the file system refuses to examine
        // does not exist.
        boost::system::error_code ec;
        if (cli.input_files.size() == 1 && is_gcode_file(cli.input_files[0]) &&
            boost::filesystem::exists(cli.input_files[0], ec))
            gui_params.start_as_gcodeviewer = true;
    }

    if (has_full_config_from_profiles(cli))
    {
        gui_params.selected_presets = DSKY::CLISelectedProfiles{
            cli.input_config.opt_string("print-profile"), cli.input_config.opt_string("printer-profile"),
            cli.input_config.option<ConfigOptionStrings>("material-profile")->values};
    }

    if (!cli.overrides_config.empty())
        gui_params.extra_config = cli.overrides_config;

    if (cli.input_config.has("load"))
    {
        // With --ignore-nonexistent-config a --load name that names nothing is not handed to the window
        const bool ignore_nonexistent = cli.misc_config.has("ignore_nonexistent_config") &&
                                        cli.misc_config.opt_bool("ignore_nonexistent_config");
        for (const std::string &name : cli.input_config.option<ConfigOptionStrings>("load")->values)
        {
            boost::system::error_code ec;
            if (ignore_nonexistent && !boost::filesystem::exists(name, ec))
                continue;
            gui_params.load_configs.push_back(name);
        }
    }

    for (const std::string &file : cli.input_files)
    {
        if (boost::starts_with(file, "preflight://"))
        {
            gui_params.start_downloader = true;
            gui_params.download_url = file;
            break;
        }
    }

    return start_gui;
}

int start_gui_with_params(DSKY::GUI_InitParams &params)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    // likely some linux / unix system
    const char *display = boost::nowide::getenv("DISPLAY");
    // const char *wayland_display = boost::nowide::getenv("WAYLAND_DISPLAY");
    //if (! ((display && *display) || (wayland_display && *wayland_display))) {
    if (!(display && *display))
    {
        // DISPLAY not set.
        boost::nowide::cerr << "DISPLAY not set, GUI mode not available." << std::endl << std::endl;
        print_help(false);
        // Indicate an error.
        return 1;
    }
#endif // some linux / unix system
    // The window writes its command line settings into the printer's settings with no load, so a z_offset there
    // would stand beside the printer's build plates. It is dropped: the installed build plate's offset applies.
    if (!params.start_as_gcodeviewer && params.extra_config.erase("z_offset"))
    {
        DBG_COUNT_LOAD("Z_OFFSET_OPTION_IGNORED");
        BOOST_LOG_TRIVIAL(warning) << "The z_offset command line option is not used when the application window "
                                      "starts: the installed build plate's Z offset applies";
    }
    return DSKY::GUI_Run(params);
}

} // namespace Luminary::CLI
#else  // PREFLIGHT_GUI
// If there is no GUI, we shall ignore the parameters. Remove them from the list.
#endif // PREFLIGHT_GUI