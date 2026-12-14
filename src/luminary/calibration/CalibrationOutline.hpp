///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/index/AABBTreeLines.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/geometry/primitives/Point.hpp"

#include "admesh/stl.h"

#include <array>
#include <optional>
#include <vector>

namespace Luminary
{

struct CalibrationRecipe;
struct CalibrationResolved;

// The corners of a column tower: a regular polygon with that many sides and that diameter across its corners. One face
// is at the rear, parallel to X. The corners are counterclockwise seen from above, the first at 90 + 540 / sides
// degrees around the polygon's center, and the polygon is moved in Y so that its box is centered on the origin.
std::vector<Vec2d> calibration_column_outline(int sides, double diameter);

// The outline of a test's body at each of those heights above its bottom, at the recipe's size: a column's from
// calibration_column_outline, a mesh's from slice_mesh_ex in the Regular mode with no closing and no simplification,
// every point of the cut kept. heights are shares of the body's height, from 0 at its bottom to 1 at its top. A mesh's
// outline is in the frame a column's is in, its box centred on the origin in X and Y, where make_body puts the mesh. A
// body that is neither a column nor a fixed mesh has an empty outline at every height.
std::vector<ExPolygons> calibration_body_outlines(const CalibrationRecipe &recipe, const std::vector<double> &heights);

// An outline with every point dropped that lies within tolerance of the straight line between the points kept around
// it: Douglas-Peucker on each ring. So that the result does not depend on where a ring starts, the ring is opened at
// its point farthest from the center of its own box (of several equally far, the lowest in X and then in Y), which is
// never inside a straight stretch, and that point is tested against its two neighbours after the pass like any other.
ExPolygons calibration_tidy(const ExPolygons &outline, double tolerance);

// A place on a plain layer's outline where the check after slicing reads the layers next to it
struct CalibrationMarkSample
{
    Vec2d at = Vec2d::Zero();  // mm, in the object's coordinates
    Vec2d out = Vec2d::Zero(); // the unit normal of the sample's wall, pointing out of the body
    double wall = 0.;          // mm: the length of the sample's wall
    double to_start = 0.;      // mm along the wall back to its first end
    double to_end = 0.;        // mm along the wall on to its second end
    // radians: how far the outline turns at each end of the wall, above 0 where it turns out of the body and below 0
    // where it turns into it
    double turn_start = 0.;
    double turn_end = 0.;
};

// A sliced layer's outline as the check after slicing reads it
struct CalibrationMarkOutline
{
    Linesf walls;                               // mm: every edge of the straightened outline, the body on its left
    std::vector<CalibrationMarkSample> samples; // where the layers next to this one are read
    double unread = 0.;                         // mm: the longest stretch of the outline that has no sample
};

// The walls and the samples of an outline, its holes included. The outline is straightened first with
// calibration_tidy(outline, CAL_MARK_EDGE_NOISE_MM). Each edge of the result is a wall, with the body on its left: a
// contour runs counterclockwise and a hole clockwise. A wall of CAL_MARK_EDGE_READ_MM or longer is cut into equal
// pieces no longer than CAL_MARK_SAMPLE_MM, and the middle of each piece is a sample. Where the outline turns by more
// than CAL_MARK_FACING_DEG at an end of such a wall and the wall's first sample is farther than CAL_MARK_CORNER_MM
// from that end, one more sample is CAL_MARK_CORNER_MM from that end. A shorter wall has no sample.
CalibrationMarkOutline calibration_mark_outline(const ExPolygons &outline);

// How far a layer is past a sample, in mm, above 0 where the layer is farther out than the sample. It is read on the
// layer's walls that face as the sample's wall does: those whose normal out of the body is no more than
// CAL_MARK_FACING_DEG from the sample's and whose nearest point is no farther than CAL_MARK_REACH_MM from the sample.
// The reach is the step from the sample to the nearest point of those walls, measured along the sample's normal. A
// flat face of the object is cut into parallel lines at every height, so that step is how far the face has moved,
// next to a corner as well, where the nearest point of the whole outline is a corner to one side of the sample.
// Returns nothing where the layer has no such wall.
std::optional<double> calibration_mark_reach(const AABBTreeLines::LinesDistancer<Linef> &walls,
                                             const CalibrationMarkSample &sample);

// The point of an outline's outside walls nearest a spot. Holes are not looked at. Nothing for an outline with no
// point.
std::optional<Vec2d> calibration_nearest_on_outline(const ExPolygons &outline, const Vec2d &spot);

// A triangle of a body's mesh that leans, in mm in the object's coordinates
using CalibrationLeanFace = std::array<Vec3d, 3>;

// Adds to faces the triangles of a mesh that lean, each put through trafo: those whose normal after trafo is neither
// upright nor level, so that its part along Z and its part across Z are each more than CAL_MARK_LEAN_SHARE of its
// length.
void calibration_lean_faces(const indexed_triangle_set &mesh, const Transform3d &trafo,
                            std::vector<CalibrationLeanFace> &faces);

// What those faces cover, seen from above, between two heights: of each face the part that is at or above lower and at
// or below upper, laid flat and turned counterclockwise, and all those parts joined into one area. Empty where upper is
// not above lower and where no face has a part between the two.
ExPolygons calibration_lean_between(const std::vector<CalibrationLeanFace> &faces, double lower, double upper);

// Points turned by degrees about the origin, counterclockwise seen from above, in the order given. A multiple of 90
// degrees, a negative one included, is turned exactly: at 0 each point is returned as it is, and at 90, 180 and 270
// its coordinates are swapped or negated and nothing is multiplied.
std::vector<Vec2d> calibration_turned(const std::vector<Vec2d> &points, double degrees);

// The box, in X and Y, of points turned by degrees about the origin, counterclockwise seen from above. A multiple of
// 90 degrees is turned exactly. An empty box for no point.
BoundingBoxf calibration_turned_box(const std::vector<Vec2d> &points, double degrees);

// The convex outline of a body seen from above, at the size built and around the body's origin: the four corners of a
// box and of a drawn body's box, a column's corners, and for a fixed mesh, a stack or a base the convex hull of every
// vertex. A box tower with ridges is its box grown by the ridges, which have square corners. The corners run
// counterclockwise seen from above. Empty where the body has no such outline: a mesh that is not in the recipe or has
// no vertex, a column of fewer than three sides, or a point that is not a finite number.
std::vector<Vec2d> calibration_body_hull(const CalibrationRecipe &recipe, const CalibrationResolved &resolved);

// True when a convex outline lies on the bed with room to spare: every point of it is inside the bed's outline and at
// least reach from the bed's edge, and no corner of the bed is inside it or nearer to it than reach. That is the
// outline grown by reach with round corners, the way a brim and a skirt go around a corner. False for a bed of fewer
// than three corners and for an outline with no point.
bool calibration_outline_on_bed(const std::vector<Vec2d> &bed, const std::vector<Vec2d> &outline, double reach);

// mm: the length of the shortest line around copies of a convex outline turned by degrees about the origin, each copy
// moved so that the middle of its turned box is at one of the places: the length of the convex hull of all of them. One
// copy gives the outline's own length at any angle. 0 for no place and for an outline with no point.
double calibration_length_around(const std::vector<Vec2d> &outline, double degrees, const std::vector<Vec2d> &places);

} // namespace Luminary
