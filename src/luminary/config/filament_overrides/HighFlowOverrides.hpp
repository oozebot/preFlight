///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <vector>

namespace Luminary
{

class DynamicPrintConfig;

// The filament's high-flow values: a second set of the Print speed override group and a second
// pressure advance pair, used on an extruder whose installed nozzle is high flow. Each speed key
// below replaces its standard twin on such an extruder when it is greater than zero; zero means
// the standard value. The pressure advance pair is a second instance of the regular pair, not an
// override: on a high-flow extruder whose high-flow flag is on, the regular pair takes the
// high-flow flag and value (so the writer emits the high-flow value for that extruder); with the
// high-flow flag off the regular pair stands as it is.
//
//   filament_max_volumetric_flow_high_flow        -> filament_max_volumetric_flow (and the legacy
//                                                    alias filament_max_volumetric_speed)
//   filament_max_print_speed_high_flow            -> filament_max_print_speed
//   filament_infill_max_speed_high_flow           -> filament_infill_max_speed
//   filament_infill_max_crossing_speed_high_flow  -> filament_infill_max_crossing_speed
//   filament_enable_pressure_advance_high_flow    -> filament_enable_pressure_advance   (as a pair,
//   filament_pressure_advance_high_flow           -> filament_pressure_advance           flag on)
//
// Resolution runs at the Print boundary (Print::apply) on a copy of the full config that only the
// engine and the placeholder parser see; a preset, a project or an exported config is never
// resolved, so the standard values stay the profile's. The extruder count is nozzle_diameter's
// length; nozzle_high_flow and every filament vector are read as the engine reads them (a vector
// shorter than the count repeats its first value) and are never resized. A config lacking
// nozzle_diameter, nozzle_high_flow or any of the five keys is left untouched. Returns the number
// of extruders on which at least one value was replaced. Running it again on the result changes
// nothing.
size_t resolve_high_flow_overrides_into(DynamicPrintConfig &config);

// The extruders of `used` whose filament is abrasive (filament_abrasive read at the extruder) and
// whose installed nozzle is not hardened (nozzle_hardened read at the extruder), in the order of
// `used`, each at most once. Both vectors are read as the engine reads them (a short vector repeats
// its first value); a config lacking either key gives an empty result. Print::validate turns a
// non-empty result into its warning token; the console prints and counts it.
std::vector<unsigned int> abrasive_plain_nozzle_extruders(const DynamicPrintConfig &config,
                                                          const std::vector<unsigned int> &used);

} // namespace Luminary
