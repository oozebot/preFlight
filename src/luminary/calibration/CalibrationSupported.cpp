///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"

#include "luminary/core/I18N.hpp"

namespace Luminary
{

// The calibration files this release opens, one row per file: the id of its test, the versions of the file that this
// release opens, then the file's name in the release's calibration folder, then the number of its object in its test's
// submenu, 1 where the row gives none, then, for a file listed in a submenu of several tests, that submenu's label in
// English, which the menu translates. The first version of a row is the one this release ships. A row with no file
// name is a test whose file does not ship. The rows of one test are the rows with its id, numbered 1, 2, 3 in this
// order, and a later file's name is Object 1's with _<number> before .3mf; a test's rows only grow at their end. The
// rows with one such label are one submenu, which lists their tests in the order of these rows; they need not stand
// together here, and a test of it with several rows is a submenu of its objects inside it.
const CalibrationSupported &calibration_supported_tests()
{
    static const CalibrationSupported tests{
        {"preflight.speed_tower", {"1.0.0"}, "speed_tower.3mf"},
        // three fingers on a spine, 180 x 100 mm, from CNC Kitchen's Extrusion Test Structure
        {"preflight.speed_tower", {"1.0.0"}, "speed_tower_2.3mf", 2},
        {"preflight.temperature_tower", {"1.0.0"}, "temperature_tower.3mf"},
        // TRN: Shown as the heading of the group of Filament Settings > Filament that holds the pressure advance
        // settings, as the label of the setting in that group that holds the value, and as the submenu of the
        // Calibration menu that holds the pressure advance tests.
        {"preflight.pressure_advance_lines", {"1.0.0"}, "pressure_advance_lines.3mf", 1, L("Pressure advance")},
        {"preflight.pressure_advance_pattern", {"1.0.0"}, "pressure_advance_pattern.3mf", 1, L("Pressure advance")},
        // TRN: Shown in two places: as the heading of the group of Print Settings > Nozzle that holds Flow ratio and
        // Bridge flow ratio, and as the submenu of the Calibration menu that holds the flow tests.
        {"preflight.extrusion_multiplier", {"1.0.0"}, "extrusion_multiplier.3mf", 1, L("Flow")},
        {"preflight.bridge_flow", {"1.0.0"}, "bridge_flow.3mf", 1, L("Flow")},
        {"preflight.top_surface_flow", {"1.0.0"}, "top_surface_flow.3mf", 1, L("Flow")},
        {"preflight.pressure_advance_tower", {"1.0.0"}, "pressure_advance_tower.3mf", 1, L("Pressure advance")},
        // a trapezoid with corners of 60, 90, 90 and 120 degrees
        {"preflight.pressure_advance_tower", {"1.0.0"}, "pressure_advance_tower_2.3mf", 2, L("Pressure advance")},
        {"preflight.vfa_tower", {"1.0.0"}, "vfa_tower.3mf"},
        // the fingers object again, with each band a flow of its walls
        {"preflight.max_volumetric_flow", {"1.0.0"}, "max_volumetric_flow.3mf", 1, L("Flow")},
        // TRN: Shown as the heading of the group of the retraction settings, and as the submenu of the Calibration menu
        // that holds the retraction tests.
        {"preflight.retraction_length", {"1.0.0"}, "retraction_length.3mf", 1, L("Retraction")},
        {"preflight.retraction_speed", {"1.0.0"}, "retraction_speed.3mf", 1, L("Retraction")},
        // a ringing band inspired by Klipper's ringing tower, one copy for each band
        {"preflight.cornering", {"1.0.0"}, "cornering.3mf"},
    };
    return tests;
}

} // namespace Luminary
