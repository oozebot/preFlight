///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/geometry/contours/ExPolygon.hpp"

#include <vector>

namespace Luminary
{

// One edge of an outline as a wall runs along it
struct CalibrationWallRun
{
    double length = 0.; // mm, at the size the outline was read at
    double lost = 0.;   // mm: how much shorter than the edge a wall laid inside the outline is, at any size; below 0
                        // where the edge ends at corners that point into the body
};

// The runs of an outline: the edges of calibration_tidy(outline, CAL_RUN_TIDY_MM). inset is how far inside the
// outline the innermost wall lies: the outer wall's width and the inner wall's. A wall is shorter than its edge by
// inset * tan(turn / 2) at an end where the outline turns out of the body, and longer by that much where it turns
// into it.
std::vector<CalibrationWallRun> calibration_runs(const ExPolygons &outline, double inset);

// The share of the walls' length the printer runs at the speed v, on an outline at that scale: the sum of the runs'
// lengths at the speed over the sum of their paths. A run's path is scale * length - lost, and 0 where that is under
// 0. Every run is taken to start and to end at a stop: a path runs path - v * v / a of itself at the speed where it is
// bare * v * v / a or longer, and none of itself otherwise. 0 where the paths' sum is 0. A seam inside a run is not
// counted as a stop: a run is one edge of the outline, whatever lies on it.
double calibration_speed_share(const std::vector<CalibrationWallRun> &runs, double scale, double v, double a,
                               double bare);

// mm/s: the fastest speed the printer touches on the longest path at that scale, sqrt(a * path / bare), the path taken
// from a stop to a stop as calibration_speed_share takes it. 0 where no path is above 0.
double calibration_reach_speed(const std::vector<CalibrationWallRun> &runs, double scale, double a, double bare);

// mm/s: the fastest speed at which calibration_speed_share is 1 - 1 / CAL_REACH_FACE_FACTOR or more at that scale,
// found by halving between 0 and calibration_reach_speed until the bracket no longer narrows; its lower end is
// returned, so it is never above the reach. Where the share at the reach is enough, the value stops within two doubles
// under the reach, since at the reach the longest path stands on the share's own comparison. 0 where no path is above
// 0.
double calibration_held_speed(const std::vector<CalibrationWallRun> &runs, double scale, double a, double bare);

// A scale at which each of the outlines runs at the speed over 1 - 1 / CAL_REACH_FACE_FACTOR of its walls' length or
// more, found by halving: from 1 the scale is doubled until the share is enough, or halved until it is not; the
// bracket between the two is then halved until it no longer narrows, and its larger end is returned.
double calibration_needed_scale(const std::vector<std::vector<CalibrationWallRun>> &outlines, double v, double a,
                                double bare);

} // namespace Luminary
