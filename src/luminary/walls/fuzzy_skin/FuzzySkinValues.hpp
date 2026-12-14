///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

namespace Luminary::Feature::FuzzySkin
{

// The minimum fuzzy skin point distance and thickness [mm]. A region with a value below either
// prints its walls without fuzzy skin.
inline constexpr double fuzzy_skin_min_point_dist = 0.01;
inline constexpr double fuzzy_skin_min_thickness = 0.001;

// True when both values are at or above their minimum; false for a value that is not a number.
// Arguments in mm: the point distance first, the thickness second.
inline bool fuzzy_skin_values_reach_minimum(const double point_dist, const double thickness)
{
    return point_dist >= fuzzy_skin_min_point_dist && thickness >= fuzzy_skin_min_thickness;
}

} // namespace Luminary::Feature::FuzzySkin
