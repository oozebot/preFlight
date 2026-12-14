///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary
{

// What the trunk economy must prove about a pruned state, measured on the interface as it prints
// (the ceiling) and on the rims the builder delivers under it: no point of the ceiling outside the
// rims and inside the wall band is farther than the depth from a rim, and no circle wider than the
// cover fits between them.
namespace Baobab
{
inline constexpr double span_tolerance_mm = 0.05;     // a gap of exactly the span passes; safe range 0.02 to 0.1
inline constexpr double span_arc_tolerance_mm = 0.01; // chord error of every round offset here; keep below the tolerance
inline constexpr double span_defect_min_mm2 = 0.01;   // below this an area is clipping noise
// The same noise floor in scaled units squared.
inline constexpr double span_defect_min_area = span_defect_min_mm2 / (SCALING_FACTOR * SCALING_FACTOR);
} // namespace Baobab

// The interface as it prints: every hole below max_hole_area (scaled units squared) closed, zero closes none.
ExPolygons baobab_close_interface_holes(const Polygons &band, double max_hole_area);

struct BaobabSpanCheck
{
    Polygons uncovered;   // ceiling not under any rim at least one bead wide
    Polygons far;         // uncovered, inside the wall band, farther than the depth from every such rim
    Polygons core;        // centres of the circles wider than the cover that fit in the uncovered part
    double edge_run = 0.; // longest run of the ceiling's outline with no rim under its wall loops, scaled units
    double edge_sum = 0.; // total length of those runs, scaled units
};

// The distances a state is measured with. cover: the widest hole between rims. depth: how far
// from a rim a point may lie inside the band of the outline's wall loops. band: the width of that
// band from any contour of the ceiling; 0 measures depth over the whole ceiling.
struct BaobabSpanLimits
{
    coord_t cover = 0;
    coord_t depth = 0;
    coord_t band = 0;
    const char *bound = "knob"; // which term set cover: "knob" or "fill"
};
// The limits at a consolidation distance and a bead width (scaled) and a canopy density in percent.
BaobabSpanLimits baobab_span_limits(coord_t consolidation, coord_t bead, double canopy_density_percent);

// The check of one state: the ceiling, the rims under it (any overlap allowed), the limits and the
// bead width. A rim narrower than one bead is dropped before anything is measured.
BaobabSpanCheck baobab_span_check(const Polygons &ceiling, const Polygons &rims, const BaobabSpanLimits &limits,
                                  coord_t bead);

struct BaobabSpanDefect
{
    Polygons far;
    Polygons core;
};

// far and core of a state outside the forest's own far and core, each grown by the tolerance only.
// The forest's own defect is forgiven where it is; a wider or a moved one is not.
BaobabSpanDefect baobab_span_new_defect(const BaobabSpanCheck &state, const BaobabSpanCheck &forest);

// The uncovered area a defect stands for: every circle wider than the cover around a core centre,
// everything within the depth of a far point.
Polygons baobab_span_defect_reach(const BaobabSpanDefect &fresh, const BaobabSpanLimits &limits);

// Whether a tree's canopy stood on a defect: its rims in the unpruned forest overlap the defect's
// reach by more than the noise floor.
bool baobab_span_stood(const Polygons &defect_reach, const Polygons &forest_rims);

// The area, scaled units squared, a check or a defect stands for: its far part and its core together.
double baobab_span_area(const BaobabSpanCheck &check);
double baobab_span_area(const BaobabSpanDefect &defect);

// Whether the rim audit of the built base runs: whenever any debug category is on, which is when
// the counter block is printed. A slice without debug output pays nothing for it.
bool baobab_rim_audit_enabled();

} // namespace Luminary
