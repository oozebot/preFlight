///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>

#include "luminary/model/scene/Model.hpp"
#include "CLI_DynamicPrintConfig.hpp"

#ifdef PREFLIGHT_GUI
#include "DSKY/GUI/GUI_Init.hpp"
#endif

// A reason a calibration test or a calibration run is refused, defined in calibration/Calibration.hpp
namespace Luminary
{
struct CalibrationCause;
}

namespace Luminary::CLI
{
// struct which is filled from comand line input
struct Data
{
    Data();

    CLI_DynamicPrintConfig input_config;
    CLI_DynamicPrintConfig overrides_config;
    CLI_DynamicPrintConfig transform_config;
    CLI_DynamicPrintConfig misc_config;
    CLI_DynamicPrintConfig actions_config;

    std::vector<std::string> input_files;
    // Input files that loaded without a single object in them, counted while the models are read.
    size_t empty_input_files = 0;

    bool empty()
    {
        return input_files.empty() && input_config.empty() && overrides_config.empty() && transform_config.empty() &&
               actions_config.empty();
    }
};

// Implemented in PrintHelp.cpp

void print_help(bool include_print_options = false, PrinterTechnology printer_technology = ptAny);

// Implemented in Setup.cpp

bool setup(Data &cli, int argc, char **argv);

// Implemented in LoadPrintData.cpp

PrinterTechnology get_printer_technology(const DynamicConfig &config);
bool load_print_data(std::vector<Model> &models, DynamicPrintConfig &print_config,
                     PrinterTechnology &printer_technology, Data &cli);
bool is_needed_post_processing(const DynamicPrintConfig &print_config);
// A calibration fixture: one configuration file loaded alone, as --load loads a file with nothing under it, then
// completed and validated as the console's configuration is, with no option of the command line laid over it.
bool load_calibration_fixture(const std::string &path, const Data &cli, DynamicPrintConfig &config);

// Implemented in ProcessTransform.cpp

bool process_transform(Data &cli, const DynamicPrintConfig &print_config, std::vector<Model> &models);

// Implemented in ProcessActions.cpp

bool has_full_config_from_profiles(const Data &cli);
bool process_profiles_sharing(const Data &cli);
bool process_actions(Data &cli, const DynamicPrintConfig &print_config, std::vector<Model> &models);
// One line of a calibration run on standard output, "calibration: <kind> <code> <arguments>", in tokens only, so
// that it splits at its spaces. kind is "warning" or "refused".
void print_calibration_cause(const char *kind, const CalibrationCause &cause);
// A refusal of a calibration run itself, one line on standard error: the code, a colon, a space and its sentence.
void print_calibration_refusal(const CalibrationCause &cause);
// One line on standard output, "calibration: counter <name> <value>", for each counter whose name begins with CAL_ and
// whose value is above 0, in the order of their names: what a calibration run that slices nothing has in the place of
// a counter block.
void print_calibration_counters();

// Implemented in GuiParams.cpp
#ifdef PREFLIGHT_GUI
// set data for init GUI parameters
// and return state of start_gui
bool init_gui_params(DSKY::GUI_InitParams &gui_params, int argc, char **argv, Data &cli);
int start_gui_with_params(DSKY::GUI_InitParams &params);
#ifndef _WIN32
// The file name the executable was started under when it is the viewer's, ending in "gcodeviewer" as the viewer's
// symbolic links do; empty for any other start. Such a start opens the viewer whatever its options are.
std::string gcodeviewer_start_name(const char *argv0);
#endif
#endif

} // namespace Luminary::CLI
