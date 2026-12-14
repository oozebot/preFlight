///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/geometry/primitives/Point.hpp"

#include "admesh/stl.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace Luminary
{

class Model;
class ModelVolume;
struct CalibrationPaintedTriangle;

namespace Seams
{
struct Params;
} // namespace Seams

// A seam line in the object's coordinates, in mm, with the object at 0 degrees: from the body's bottom to its top
struct CalibrationSeamLine
{
    Vec3d foot = Vec3d::Zero();
    Vec3d head = Vec3d::Zero();
};

// The seam line of a body: the straight line through the point of the body's outline nearest spot at two heights,
// low and high, continued down to the body's bottom and up to its top. Each cut is read as it is cut, with no point
// left out. body is the mesh as the builder made it around the object's origin, before it is added to the object, and
// low and high are heights in the body's own coordinates, as foot and head are. Nothing where a cut has no outline or
// where high is not above low.
std::optional<CalibrationSeamLine> calibration_seam_line(const indexed_triangle_set &body, const Vec2d &spot,
                                                         double low, double high);

// Paints the line on one part as a seam enforcer: every triangle of the part's mesh within half of width of the
// line, split where the line's edge crosses it, as a brush stroke of the seam painting tool with a round brush of
// that width does. The line is in the object's coordinates. A part's mesh is moved to the middle of its own box when
// it is added to its object, so the line is taken through the inverse of the part's matrix first. Returns how many
// triangles are painted. The mesh is not changed.
size_t calibration_paint_seam_line(ModelVolume &part, const CalibrationSeamLine &line, double width);

// Lays a mesh's seam paint on a part: the paint of the mesh's triangle i goes to the part's triangle
// first + k * step + i, for each copy k from 0 to copies - 1. A number at or past the count of the part's own
// triangles is passed over and counted. So is a number that is not above the last one laid on the part: a part's
// paint is kept by rising number, which its readers rely on. Returns how many triangles it painted.
size_t calibration_set_seam_paint(ModelVolume &part, const std::vector<CalibrationPaintedTriangle> &paint, size_t first,
                                  size_t step, size_t copies);

// The seam placer's parameters for a print. Where the print's model has a calibration test, the paint's reach is
// CAL_SEAM_REACH_MM, whatever reach the parameters carry. Every other print gets params back as given.
Seams::Params calibration_seam_params(Seams::Params params, const Model &model);

} // namespace Luminary
