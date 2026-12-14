///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <optional>

namespace Luminary
{

// Which part of the rule a flow is in: the smallest bead slower than the base speed, the bead growing at the base
// speed, or the largest bead faster than it
enum class CalibrationFlowPart
{
    Base,
    Grow,
    Fast
};

struct CalibrationFlowBounds
{
    double smallest_width = 0.;  // mm
    double smallest_height = 0.; // mm
    double largest_width = 0.;   // mm
    double largest_height = 0.;  // mm
    double base_speed = 0.;      // mm/s: the speed at which the smallest bead lays CAL_FLOW_BASE_FLOW
};

struct CalibrationFlowBead
{
    double width = 0.;  // mm
    double height = 0.; // mm, a whole number of hundredths
    double speed = 0.;  // mm/s
    CalibrationFlowPart part = CalibrationFlowPart::Base;
};

// The engine's cross-section of a wall bead, h * (w - (1 - pi/4) * h), in mm2
double calibration_flow_area(double width, double height);

// True where Min layer height rounded up to a hundredth is above 0.75 of the nozzle rounded down to one
bool calibration_flow_min_height_above_nozzle(double nozzle, double min_layer_height);

// The two beads and the base speed for a nozzle and its extruder's layer height limits. Nothing where Min layer height
// is above the nozzle's bound, the nozzle is not above 0, or the nozzle or a limit is not a finite number. A Max layer
// height of 0 or less is no limit.
std::optional<CalibrationFlowBounds> calibration_flow_bounds(double nozzle, double min_layer_height,
                                                             double max_layer_height);

// The bead a flow in mm3/s prints with: width and height grow in step from the smallest bead to the largest while the
// walls print at the base speed, a smaller flow prints the smallest bead slower and a larger one the largest bead
// faster. Nothing where calibration_flow_bounds gives none or the flow is not finite.
std::optional<CalibrationFlowBead> calibration_flow_bead(double flow, double nozzle, double min_layer_height,
                                                         double max_layer_height);

} // namespace Luminary
