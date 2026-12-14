///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <algorithm>
#include <cmath>

#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

// Effective max print speed: filament overrides print profile when set
inline double effective_max_print_speed(const FullPrintConfig &config, int extruder_id)
{
    double filament_max = config.filament_max_print_speed.get_at(extruder_id);
    return (filament_max > 0) ? filament_max : config.max_print_speed.value;
}

// Effective volumetric flow cap (mm3/s): the print-profile Max volumetric flow clamps the
// filament's Max volumetric flow when set lower. A value of 0 means "disabled" and the filament
// limit stands alone. (max_volumetric_speed is the legacy alias kept in sync for scripting.)
inline double effective_max_volumetric_flow(const FullPrintConfig &config, int extruder_id)
{
    const double filament_flow = config.filament_max_volumetric_flow.get_at(extruder_id);
    const double print_cap = config.max_volumetric_flow.value;
    if (print_cap > 0)
        return (filament_flow > 0) ? std::min(filament_flow, print_cap) : print_cap;
    return filament_flow;
}

// The bounds of Flow ratio, in percent. The setting's definition carries the same numbers.
constexpr double FLOW_RATIO_MIN_PERCENT = 50.;
constexpr double FLOW_RATIO_MAX_PERCENT = 150.;

// Whether a Flow ratio percentage lies within its bounds; false for a value that is not a number.
inline bool flow_ratio_in_bounds(double percent)
{
    return percent >= FLOW_RATIO_MIN_PERCENT && percent <= FLOW_RATIO_MAX_PERCENT;
}

// The factor a Flow ratio percentage multiplies E by. A percentage out of bounds is taken at the
// nearer bound, and one that is not a number as 100. 100 percent gives exactly 1.
inline double flow_ratio_factor(double percent)
{
    if (std::isnan(percent))
        percent = 100.;
    return std::clamp(percent, FLOW_RATIO_MIN_PERCENT, FLOW_RATIO_MAX_PERCENT) / 100.;
}

// The volumetric flow limit of a region (mm3/s): the effective limit divided by the region's Flow
// ratio, so a bead that carries more material reaches the limit at a lower speed. A limit of 0 stays
// 0, which sets no limit.
inline double region_max_volumetric_flow(const FullPrintConfig &config, int extruder_id)
{
    return effective_max_volumetric_flow(config, extruder_id) / flow_ratio_factor(config.print_flow_ratio.value);
}

// The volumetric cap the emitter and the settings surfaces share: a speed limited to what the
// maximum volumetric flow allows for a bead of this cross-section (when a flow is set), and an
// automatic speed also to the maximum print speed.
inline double volumetric_speed_cap(double speed, double max_volumetric_flow, double mm3_per_mm, double max_print_speed,
                                   bool auto_calculated)
{
    if (max_volumetric_flow > 0)
        speed = std::min(speed, max_volumetric_flow / mm3_per_mm);
    if (auto_calculated)
        speed = std::min(speed, max_print_speed);
    return speed;
}

// The feed, in whole mm/min, of one piece of an interlocking perimeter: the wall speed over the
// piece's flow multiplier, held to the maximum volumetric flow over the piece's width times
// height (the single-precision product). A flow of 0 or less sets no limit.
inline double interlocking_piece_feedrate(double base_speed, double flow_multiplier, float width, float height,
                                          double max_volumetric_flow)
{
    const double mm3_per_mm = width * height;
    const double speed = volumetric_speed_cap(base_speed * (1.0 / flow_multiplier), max_volumetric_flow, mm3_per_mm, 0.,
                                              false);
    return std::round(speed * 60.0);
}

} // namespace Luminary
