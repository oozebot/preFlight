///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <optional>

namespace Luminary
{

class Print;
class PrintObject;

// The pattern an object prints instead of its fills: the one drawn from the print's calibration, turned by the test's
// rotation as the test's objects are, when the test's body is drawn, the test has no causes and the object belongs to
// the test. Nothing for any other object.
std::optional<DrawnPattern> calibration_drawn_pattern(const Print &print, const PrintObject &object);

// Where the centre of a pattern's box goes in the object's layer coordinates: the centre of the bounding box of the
// first layer's slices. Nothing when the object has no layers or its first layer has no slices.
std::optional<Point> calibration_drawn_centre(const PrintObject &object);

} // namespace Luminary
