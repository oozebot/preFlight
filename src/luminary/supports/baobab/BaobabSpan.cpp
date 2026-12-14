///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "BaobabSpan.hpp"

#include <algorithm>
#include <cmath>

#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/supports/baobab/BaobabSupport.hpp"

namespace Luminary
{

namespace
{
// The tolerance and the arc tolerance in scaled units.
double span_tol()
{
    return scaled<double>(Baobab::span_tolerance_mm);
}
double span_arc()
{
    return scaled<double>(Baobab::span_arc_tolerance_mm);
}

// Every offset of the check is round, with its own chord error. Chords lie inside the arc, so a
// grown region comes out smaller and an eroded one larger, by at most the arc tolerance: far and
// core both grow, which errs toward putting a tree back.
Polygons round_offset(const Polygons &polys, const double delta)
{
    if (polys.empty() || delta == 0.)
        return polys;
    return offset(polys, float(delta), JoinType::Round, span_arc());
}

// The rims as they print: opened by half a bead, so a rim narrower than one bead is dropped.
Polygons printable_rims(const Polygons &rims, const coord_t bead)
{
    if (rims.empty() || bead <= 0)
        return rims;
    return round_offset(round_offset(rims, -0.5 * double(bead)), 0.5 * double(bead));
}

// The forest's own far part or core as the exemption forgives it: where it is, grown by the
// tolerance only.
Polygons forest_allowance(const Polygons &forest_part)
{
    return round_offset(forest_part, span_tol());
}

// The runs of the ceiling's outline with no rim under the wall loops the rim outline prints along
// it: each contour and hole of the ceiling minus the rims grown by the loops' width. Sets the longest
// run and the total length of all runs. A loop is clipped as a polyline that starts and ends on its
// first point, so the pieces that start or end there are one run.
void outline_edge_runs(const Polygons &ceiling, const Polygons &open, const coord_t bead, BaobabSpanCheck &out)
{
    const Polygons under_walls = round_offset(open, double(Baobab::wall_count) * double(bead));
    out.edge_run = 0.;
    out.edge_sum = 0.;
    for (const ExPolygon &piece : union_ex(ceiling))
        for (size_t k = 0; k < piece.num_contours(); ++k)
        {
            const Polygon &loop = piece.contour_or_hole(k);
            if (loop.points.size() < 3)
                continue;
            const Polyline whole = loop.split_at_first_point();
            if (under_walls.empty())
            {
                const double length = whole.length();
                out.edge_run = std::max(out.edge_run, length);
                out.edge_sum += length;
                continue;
            }
            const Point &first = loop.points.front();
            double through_first = 0.;
            for (const Polyline &run : diff_pl(Polylines{whole}, under_walls))
            {
                if (run.points.size() < 2)
                    continue;
                const double length = run.length();
                out.edge_sum += length;
                // The clipper does not keep a piece's direction, so either end may be the loop's first point.
                if (run.points.front() == first || run.points.back() == first)
                    through_first += length;
                else
                    out.edge_run = std::max(out.edge_run, length);
            }
            out.edge_run = std::max(out.edge_run, through_first);
        }
}
} // namespace

ExPolygons baobab_close_interface_holes(const Polygons &band, const double max_hole_area)
{
    ExPolygons closed = union_ex(band);
    if (max_hole_area > 0.)
        for (ExPolygon &piece : closed)
            piece.holes.erase(std::remove_if(piece.holes.begin(), piece.holes.end(),
                                             [max_hole_area](const Polygon &hole)
                                             { return std::abs(hole.area()) < max_hole_area; }),
                              piece.holes.end());
    return closed;
}

BaobabSpanLimits baobab_span_limits(const coord_t consolidation, const coord_t bead,
                                    const double canopy_density_percent)
{
    BaobabSpanLimits out;
    const coord_t budget = baobab_max_growth_per_layer(bead);
    out.cover = consolidation;
    out.bound = "knob";
    if (bead > 0 && canopy_density_percent > 0.)
    {
        // The line gap the canopy's lightning fill is generated with, less the tolerance the check
        // adds back on both sides. A tie keeps the consolidation distance.
        const coord_t fill = coord_t(double(bead) * 100. / canopy_density_percent);
        const coord_t limit = fill - coord_t(2. * span_tol());
        if (limit < out.cover)
        {
            out.cover = limit;
            out.bound = "fill";
        }
    }
    out.cover = std::max(out.cover, coord_t(0));
    out.depth = bead > 0 ? std::min(out.cover, budget) : out.cover;
    out.band = bead > 0 ? coord_t(Baobab::wall_count) * bead : 0;
    return out;
}

BaobabSpanCheck baobab_span_check(const Polygons &ceiling, const Polygons &rims, const BaobabSpanLimits &limits,
                                  const coord_t bead)
{
    BaobabSpanCheck out;
    const Polygons open = printable_rims(rims, bead);
    out.uncovered = diff(ceiling, open);
    // The depth is measured only within the band of the wall loops along every contour of the
    // ceiling, a hole's included.
    Polygons zone = out.uncovered;
    if (limits.band > 0)
        zone = intersection(zone, diff(ceiling, round_offset(ceiling, -double(limits.band))));
    out.far = open.empty() ? zone : diff(zone, round_offset(open, double(limits.depth) + span_tol()));
    // Round joins matter here: a void's boundary is made of rim arcs.
    out.core = round_offset(out.uncovered, -(0.5 * double(limits.cover) + span_tol()));
    outline_edge_runs(ceiling, open, bead, out);
    return out;
}

BaobabSpanDefect baobab_span_new_defect(const BaobabSpanCheck &state, const BaobabSpanCheck &forest)
{
    BaobabSpanDefect out;
    out.far = diff(state.far, forest_allowance(forest.far));
    out.core = diff(state.core, forest_allowance(forest.core));
    return out;
}

Polygons baobab_span_defect_reach(const BaobabSpanDefect &fresh, const BaobabSpanLimits &limits)
{
    // The core of a void that grew out of a forest void lies inside the forest void, where no pruned
    // rim ever was; grown back by half the cover it covers the whole part of the void wider than the cover.
    return union_(round_offset(fresh.core, 0.5 * double(limits.cover) + span_tol()),
                  round_offset(fresh.far, double(limits.depth) + span_tol()));
}

bool baobab_span_stood(const Polygons &defect_reach, const Polygons &forest_rims)
{
    if (defect_reach.empty() || forest_rims.empty())
        return false;
    return area(intersection(defect_reach, forest_rims)) > Baobab::span_defect_min_area;
}

double baobab_span_area(const BaobabSpanCheck &check)
{
    return area(check.far) + area(check.core);
}

double baobab_span_area(const BaobabSpanDefect &defect)
{
    return area(defect.far) + area(defect.core);
}

bool baobab_rim_audit_enabled()
{
    return debug_enabled(DBG_ALL);
}

} // namespace Luminary
