///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "../preFlight.hpp"
#include "CLI.hpp"
// The codes and the cause of a refused calibration option
#include "luminary/calibration/CalibrationCodes.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/platform/concurrency/CpuAffinity.hpp"
#include "luminary/platform/concurrency/WorkerPolicy.hpp"
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/platform/instance/StartFiles.hpp"
#include "luminary/platform/process/Process.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

#include <boost/nowide/iostream.hpp>

namespace Luminary::CLI
{

// Parse --debug <comma-list|all> into the global debug mask. Unknown category
// names are a hard error so a forgotten category (which would otherwise swallow
// the next argument, e.g. --debug model.3mf) fails loudly instead of silently.
static bool apply_debug_flags(const Data &cli)
{
    if (!cli.misc_config.has("debug"))
    {
        if (cli.misc_config.has("debug-z") || cli.misc_config.has("debug-geom"))
        {
            std::fprintf(stderr, "--debug-z and --debug-geom need --debug <categories>.\n");
            return false;
        }
        return true;
    }

    const std::string spec = cli.misc_config.opt_string("debug");
    uint32_t mask = 0;
    size_t pos = 0;
    while (pos <= spec.size())
    {
        size_t comma = spec.find(',', pos);
        if (comma == std::string::npos)
            comma = spec.size();
        size_t b = pos, e = comma;
        while (b < e && std::isspace((unsigned char) spec[b]))
            ++b;
        while (e > b && std::isspace((unsigned char) spec[e - 1]))
            --e;
        if (e > b)
        {
            std::string token = spec.substr(b, e - b);
            uint32_t bit = debug_category_from_name(token);
            if (bit == 0)
            {
                std::fprintf(stderr,
                             "Unknown --debug category '%s'. Valid: fill, perimeters, interlock, serpentine, baobab, "
                             "support, stability, all.\n",
                             token.c_str());
                return false;
            }
            mask |= bit;
        }
        pos = comma + 1;
    }

    if (mask == 0)
    {
        std::fprintf(stderr, "--debug requires at least one category: fill, perimeters, interlock, serpentine, baobab, "
                             "support, stability, all.\n");
        return false;
    }

    g_debug_mask = mask;
    g_dbg_flusher.start(); // flush stdout on a cadence so redirected output lands live

    // --debug-z a[-b]: keep only the lines stamped inside that z window (z == 0 lines are
    // run-scoped and always pass). A single value is one exact z; callers widen as needed.
    if (cli.misc_config.has("debug-z"))
    {
        const std::string zspec = cli.misc_config.opt_string("debug-z");
        char *end = nullptr;
        double a = std::strtod(zspec.c_str(), &end);
        double b = a;
        if (end == zspec.c_str())
        {
            std::fprintf(stderr, "--debug-z expects <z> or <z_min>-<z_max>, got '%s'.\n", zspec.c_str());
            return false;
        }
        if (*end == '-')
        {
            char *end2 = nullptr;
            b = std::strtod(end + 1, &end2);
            if (end2 == end + 1)
            {
                std::fprintf(stderr, "--debug-z expects <z> or <z_min>-<z_max>, got '%s'.\n", zspec.c_str());
                return false;
            }
            end = end2;
        }
        if (*end != '\0')
        {
            // Trailing text would otherwise pass silently as the single value parsed so far.
            std::fprintf(stderr, "--debug-z expects <z> or <z_min>-<z_max>, got '%s'.\n", zspec.c_str());
            return false;
        }
        if (b < a)
            std::swap(a, b);
        g_debug_z_min = a;
        g_debug_z_max = b;
    }

    // Schema line first, so a parser can refuse an unknown major version before reading
    // counters or geometry.
    // counters_end=1 announces that every [COUNTER] block ends with an _END row-count line.
    dbg_log(DBG_ALL, 0., "META", "schema=2 build=%s categories=%s counters_end=1", PREFLIGHT_VERSION,
            debug_category_list(mask).c_str());
    // The slicing parallelism and the logical processors the process may use, so a run shows the CPU it had
    dbg_log(DBG_ALL, 0., "META", "tbb_parallelism=%zu affinity_popcount=%zu", tbb_parallelism(),
            process_affinity_popcount());
    // The allocator the process runs on, so a run that fell back to the C runtime heap is visible
    dbg_log(DBG_ALL, 0., "META", "allocator=%s", process_allocator().c_str());
    if (cli.misc_config.has("debug-z"))
        dbg_log(DBG_ALL, 0., "META", "z_window=%.3f-%.3f", g_debug_z_min, g_debug_z_max);
    return true;
}

// An option of a definition as the command line spells it: "--cal-set" for cal_set
static std::string calibration_option_name(const ConfigDef &def, const std::string &key)
{
    const ConfigOptionDef *option = def.get(key);
    const std::vector<std::string> args = option != nullptr ? option->cli_args(key) : std::vector<std::string>();
    return "--" + (args.empty() ? key : args.front());
}

// The calibration options, tested before anything is loaded. --fixtures needs --check-calibration, with or without
// --calibration, and a --cal-* option needs --calibration; --calibration takes no other input file, no option that
// changes the plate, no --reslice and no start of the viewer, and it needs an action. Each refusal is one line on
// stderr, its code and its sentence.
static bool check_calibration_options(const Data &cli, bool start_gui, [[maybe_unused]] const char *argv0)
{
    bool refused = false;
    if (cli.input_config.has("fixtures") && !cli.actions_config.has("check_calibration"))
    {
        print_calibration_refusal(
            CalibrationCause{CalibrationCode::option_needs_calibration,
                             {calibration_option_name(cli_input_config_def, "fixtures"),
                              calibration_option_name(cli_actions_config_def, "check_calibration")}});
        refused = true;
    }
    if (!cli.input_config.has("calibration"))
    {
        static const std::string calibration_setup_keys[] = {"cal_set", "cal_variant", "cal_extruder", "cal_build"};
        for (const std::string &key : calibration_setup_keys)
            if (cli.input_config.has(key))
            {
                print_calibration_refusal(
                    CalibrationCause{CalibrationCode::option_needs_calibration,
                                     {calibration_option_name(cli_input_config_def, key),
                                      calibration_option_name(cli_input_config_def, "calibration")}});
                refused = true;
            }
        return !refused;
    }
    for (const std::string &file : cli.input_files)
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::option_refused_with_calibration, {file}});
        refused = true;
    }
    for (const std::string &key : cli.transform_config.keys())
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::option_refused_with_calibration,
                                                   {calibration_option_name(cli_transform_config_def, key)}});
        refused = true;
    }
    // A re-slice applies a changed configuration to the sliced print with no resolve of the test in between
    if (cli.misc_config.has("reslice"))
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::option_refused_with_calibration,
                                                   {calibration_option_name(cli_misc_config_def, "reslice")}});
        refused = true;
    }
    // The G-code viewer counts as an action but opens a window that never reads a calibration
    if (cli.actions_config.has("gcodeviewer"))
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::option_refused_with_calibration,
                                                   {calibration_option_name(cli_actions_config_def, "gcodeviewer")}});
        refused = true;
    }
#if defined(PREFLIGHT_GUI) && !defined(_WIN32)
    // So does a start under the viewer's name, whatever its options are; the name it was started under is refused
    if (const std::string viewer_name = gcodeviewer_start_name(argv0); !viewer_name.empty())
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::option_refused_with_calibration, {viewer_name}});
        refused = true;
    }
#endif
    if (refused)
        return false;
    // Without an action the run opens the window, which never reads a calibration given as an option
    if (start_gui)
    {
        print_calibration_refusal(CalibrationCause{CalibrationCode::calibration_needs_action, {}});
        return false;
    }
    return true;
}

int run(int argc, char **argv)
{
    Data cli;
    if (!setup(cli, argc, argv))
        return 1;

    // Every return from here is a clean exit: the crash report's pending file is removed. That includes a
    // window that returns before its own exit removed it (a hand-off to a running instance, a failed
    // start); a second removal does nothing.
    struct CrashCleanExit
    {
        ~CrashCleanExit() { crash::clean_exit(); }
    } crash_clean_exit;

    if (!apply_debug_flags(cli))
        return 1;

    if (process_profiles_sharing(cli))
        return 1;

    bool start_gui = cli.empty() || (cli.actions_config.empty() && !cli.transform_config.has("cut"));

    // The calibration options are refused here, before a window can open or anything is loaded
    if (!check_calibration_options(cli, start_gui, argc > 0 ? argv[0] : nullptr))
        return 1;

    // The geometry sidecar is written next to a CLI gcode export; the GUI has no export path
    // to attach it to, so the flag is reported and ignored there.
    if (cli.misc_config.has("debug-geom") && cli.misc_config.opt_bool("debug-geom"))
    {
        if (start_gui)
            std::fprintf(stderr, "--debug-geom: the geometry sidecar requires a CLI export (-g); ignored.\n");
        else
            g_debug_geom = true;
    }
    PrinterTechnology printer_technology = get_printer_technology(cli.overrides_config);
    DynamicPrintConfig print_config = {};
    std::vector<Model> models;

#ifdef PREFLIGHT_GUI
    DSKY::GUI_InitParams gui_params;
    start_gui |= init_gui_params(gui_params, argc, argv, cli);

    if (gui_params.start_as_gcodeviewer)
        return start_gui_with_params(gui_params);
#endif

    // A window start that carries only files and --load names loads them in the window. The crash report's process
    // kind, start_gui and init_gui_params each answer a part of "is this a window start".
    StartKind kind;
    kind.starts_window = start_gui;
    kind.has_action = !cli.actions_config.empty();
    kind.has_cut = cli.transform_config.has("cut");
    kind.has_setting_option = !cli.overrides_config.empty();
    kind.has_profile_option = has_full_config_from_profiles(cli);
    const bool window_reads_files = window_reads_start_files(kind);

    // A console run's start-up is over: the crash report records the rest as running.
    if (!start_gui)
        crash::set_phase_running();

    bool no_model_input = false;
    if (!window_reads_files)
    {
        if (!load_print_data(models, print_config, printer_technology, cli))
            return 1;

        // A console run whose every input file was empty has no model to act on. The actions still run
        // (one that needs no model, such as saving the config, is unaffected); only the exit code says
        // so. The GUI opens on such a project as before, so this never applies when a window starts.
        no_model_input = !start_gui && models.empty() && cli.empty_input_files > 0;

        if (!start_gui && is_needed_post_processing(print_config))
            return 0;

        if (!process_transform(cli, print_config, models))
            return 1;

        if (!process_actions(cli, print_config, models))
            return 1;
    }

    if (start_gui)
    {
#ifdef PREFLIGHT_GUI
        return start_gui_with_params(gui_params);
#else
        // No GUI support. Just print out a help.
        print_help(false);
        // If started without a parameter, consider it to be OK, otherwise report an error code (no action etc).
        return (argc == 0) ? 0 : 1;
#endif
    }

    if (no_model_input)
    {
        boost::nowide::cerr << "Error: no input file holds a model." << std::endl;
        return 1;
    }

    return 0;
}

} // namespace Luminary::CLI