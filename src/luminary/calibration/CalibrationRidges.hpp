///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"

#include "admesh/stl.h"

#include <vector>

namespace Luminary
{

// The ridges of a body as one mesh of closed shells, one shell or more for each layer of each mark. A mark is divided
// into its layers: as many as its height has of layer_height, rounded, each of the same height. A layer's ridge is the
// body's outline where the level plane through that layer's middle cuts the body, tidied at CAL_RIDGE_ARC_MM, with
// every edge out mm farther out and round corners, from the layer's bottom to its top. Where growing would close a gap
// of the outline, such as the mouth of a pocket, a slot as wide as the gap's mouth is cut through the ridge, so that
// the ridge never comes within 0.2 mm of itself across a gap and keeps the body's own gap where that is narrower.
// bottom is the height of the body's lowest point in its own mesh; the marks' bounds are counted from it. A layer whose
// plane cuts no outline has no shell. Writes one [CALRIDGE] line: the layers that got a shell, the first ridge's
// islands, holes, gaps, points and triangles, the arc and the time the call took; and one for each slot.
indexed_triangle_set calibration_ridges(const indexed_triangle_set &body, double bottom,
                                        const std::vector<CalibrationMark> &marks, double layer_height, double out);

} // namespace Luminary
