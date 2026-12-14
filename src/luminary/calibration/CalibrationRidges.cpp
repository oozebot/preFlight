///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationRidges.hpp"

#include "CalibrationCodes.hpp"
#include "CalibrationOutline.hpp"

#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/gizmo/emboss/Emboss.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/mesh/slicer/TriangleMeshSlicer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <vector>

namespace Luminary
{

namespace
{

// mm: the nearest a ridge comes to itself across a gap where the outline turns back on itself, such as the mouth of a
// pocket. Where the body's own gap is narrower, the ridge keeps the body's gap.
constexpr double CAL_RIDGE_GAP_MM = 0.2;
// mm: a piece of the outside thinner than twice this is left by the rounding of an offset and is not a gap
constexpr double RIDGE_SLIVER_MM = 0.0001;

// One layer of a mark, from its bottom to its top in the body's own coordinates
struct RidgeLayer
{
    double bottom = 0.;
    double top = 0.;
};

// The layers of every mark, in the order of the marks. A mark is divided into as many layers as its height has of
// layer_height, rounded and at least one, each of the same height. A mark's first layer starts and its last layer ends
// at the mark's own bounds above bottom, so that the slabs' level faces round to those heights as floats. A mark that
// is not above 0 tall has no layer.
std::vector<RidgeLayer> ridge_layers(double bottom, const std::vector<CalibrationMark> &marks, double layer_height)
{
    std::vector<RidgeLayer> layers;
    for (const CalibrationMark &mark : marks)
    {
        const double height = mark.upper_mm - mark.lower_mm;
        if (!(height > 0.))
            continue;
        const long count = std::max(1L, std::lround(height / layer_height));
        for (long k = 0; k < count; ++k)
        {
            const double lower = bottom + mark.lower_mm + height * double(k) / double(count);
            const double upper = k + 1 == count ? bottom + mark.upper_mm
                                                : bottom + mark.lower_mm + height * double(k + 1) / double(count);
            layers.push_back({lower, upper});
        }
    }
    return layers;
}

// The points of an outline: its contours' and its holes'
size_t points_of(const ExPolygons &outline)
{
    size_t points = 0;
    for (const ExPolygon &island : outline)
    {
        points += island.contour.points.size();
        for (const Polygon &hole : island.holes)
            points += hole.points.size();
    }
    return points;
}

// How near to each other two sides of a gap may be before a ridge of out on both comes within CAL_RIDGE_GAP_MM of
// itself across it, halved, in scaled units
double ridge_reach(float out)
{
    return double(out) + scaled<double>(0.5 * CAL_RIDGE_GAP_MM);
}

// The cut closed by twice the ridge's reach: every gap a ridge of out could come within CAL_RIDGE_GAP_MM of itself
// across is filled, with room to spare, so that the piece filled across a mouth is never pinched in two where the
// pocket behind it widens; and a pocket behind such a gap is a hole
ExPolygons ridge_closed(const ExPolygons &cut, float out, double arc)
{
    return closing_ex(cut, float(2. * ridge_reach(out)), JoinType::Round, arc);
}

// The gaps of a cut that its ridge must leave open: each piece of the outside that the closed cut fills and that meets
// the cut in two separate places, as the mouth of a pocket meets its two lips. A piece that meets the cut in one place
// lies in an inside corner and closes nothing.
ExPolygons ridge_gaps(const ExPolygons &cut, const ExPolygons &closed)
{
    const float sliver = float(scaled<double>(RIDGE_SLIVER_MM));
    const ExPolygons filled = opening_ex(diff_ex(closed, cut), sliver);
    ExPolygons gaps;
    for (const ExPolygon &piece : filled)
        if (intersection_ex(offset_ex(piece, 2.f * sliver), cut).size() >= 2)
            gaps.push_back(piece);
    return gaps;
}

// True where a point lies in a hole of the outline
bool in_hole(const ExPolygons &outline, const Point &point)
{
    for (const ExPolygon &island : outline)
        if (island.contour.contains(point) && !island.contains(point))
            return true;
    return false;
}

Point point_of(const Vec2d &at)
{
    return Point(coord_t(std::llround(at.x())), coord_t(std::llround(at.y())));
}

// The slots that keep each gap open through the ridge. A mouth is a run of the gap's edge that does not lie on the cut
// and faces the outside. Its slot is as wide as the chord between the run's ends and runs square to it, from twice out
// outside the chord, past the ridge's outside, to the far end of the gap and twice the gap's reach farther in, where
// the pocket behind it is wide enough that the ridge grown from its sides keeps CAL_RIDGE_GAP_MM apart. The ridge on
// either side of a slot ends square at the mouth's own width. A run that faces a pocket, where the gap meets the rest
// of the pocket, gets no slot: the closed cut has that pocket as a hole. Nor does a mouth at least twice the ridge's
// reach wide, across which the ridge already keeps CAL_RIDGE_GAP_MM. Writes a [CALRIDGE] line for each run, with z the
// height of the layer's middle.
Polygons ridge_slots(const ExPolygons &cut, const ExPolygons &closed, const ExPolygons &gaps, float out, double z)
{
    const double sliver = scaled<double>(RIDGE_SLIVER_MM);
    const ExPolygons near_cut = offset_ex(cut, float(2. * sliver));
    const auto on_cut = [&near_cut](const Point &a, const Point &b)
    {
        const Point middle((a.x() + b.x()) / 2, (a.y() + b.y()) / 2);
        return std::any_of(near_cut.begin(), near_cut.end(),
                           [&middle](const ExPolygon &island) { return island.contains(middle); });
    };

    Polygons slots;
    const auto add_slot = [&](const ExPolygon &gap, const Points &run)
    {
        const Vec2d a = run.front().cast<double>();
        const Vec2d b = run.back().cast<double>();
        const double length = (b - a).norm();
        if (!(length > 0.))
            return;
        const Vec2d along = (b - a) / length;
        const Vec2d centre = 0.5 * (a + b);
        // The normal points away from the gap, which lies on the side of the chord its centroid is on
        Vec2d normal(along.y(), -along.x());
        if ((gap.contour.centroid().cast<double>() - centre).dot(normal) > 0.)
            normal = -normal;
        // A run whose chord has a pocket beyond it is where the gap meets the rest of the pocket
        if (in_hole(closed, point_of(centre + 0.5 * double(out) * normal)))
        {
            dbg_log(DBG_PERIMETERS, 0., "CALRIDGE", "slot=none z=%s at=%s;%s width=%s why=pocket",
                    calibration_number_token(z).c_str(), calibration_number_token(unscaled(centre.x())).c_str(),
                    calibration_number_token(unscaled(centre.y())).c_str(),
                    calibration_number_token(unscaled(length)).c_str());
            return;
        }
        // A mouth this wide keeps CAL_RIDGE_GAP_MM between the ridges on its two sides
        const double reach = ridge_reach(out);
        if (length >= 2. * reach)
        {
            dbg_log(DBG_PERIMETERS, 0., "CALRIDGE", "slot=none z=%s at=%s;%s width=%s why=wide",
                    calibration_number_token(z).c_str(), calibration_number_token(unscaled(centre.x())).c_str(),
                    calibration_number_token(unscaled(centre.y())).c_str(),
                    calibration_number_token(unscaled(length)).c_str());
            return;
        }
        // How far the gap reaches in from the chord
        double deepest = 0.;
        for (const Point &point : gap.contour.points)
            deepest = std::max(deepest, -(point.cast<double>() - a).dot(normal));
        const double inward = deepest + 2. * reach;
        const double outward_depth = 2. * double(out);
        // The chord's ends a sliver past the lips, so that no thread of ridge is left along either side of the slot
        const Vec2d widen = 2. * sliver * along;
        Polygon slot;
        slot.points.push_back(point_of(a - widen - inward * normal));
        slot.points.push_back(point_of(b + widen - inward * normal));
        slot.points.push_back(point_of(b + widen + outward_depth * normal));
        slot.points.push_back(point_of(a - widen + outward_depth * normal));
        slot.make_counter_clockwise();
        slots.push_back(std::move(slot));
        dbg_log(DBG_PERIMETERS, 0., "CALRIDGE", "slot=%zu z=%s at=%s;%s width=%s inward=%s", slots.size(),
                calibration_number_token(z).c_str(), calibration_number_token(unscaled(centre.x())).c_str(),
                calibration_number_token(unscaled(centre.y())).c_str(),
                calibration_number_token(unscaled(length)).c_str(), calibration_number_token(unscaled(inward)).c_str());
    };

    for (const ExPolygon &gap : gaps)
    {
        const Points &ring = gap.contour.points;
        const size_t count = ring.size();
        // The walk starts after an edge on the cut, so that it ends on that edge and no run is split across the ring's
        // first point
        size_t start = count;
        for (size_t k = 0; k < count; ++k)
            if (on_cut(ring[k], ring[(k + 1) % count]))
            {
                start = k;
                break;
            }
        if (start == count)
            continue;
        Points run;
        for (size_t step = 1; step <= count; ++step)
        {
            const size_t k = (start + step) % count;
            const Point &a = ring[k];
            const Point &b = ring[(k + 1) % count];
            if (!on_cut(a, b))
            {
                if (run.empty())
                    run.push_back(a);
                run.push_back(b);
                continue;
            }
            if (run.size() >= 2)
                add_slot(gap, run);
            run.clear();
        }
    }
    return slots;
}

// A grown outline as one slab from the layer's bottom to its top, in mm, its triangles facing out of it. The outline is
// extruded by one unit in scaled coordinates, then each point is put in mm and each level face at its height, each
// rounded to a float once.
indexed_triangle_set slab_of(const ExPolygons &grown, const RidgeLayer &layer)
{
    indexed_triangle_set slab = Emboss::polygons2model(grown, Emboss::ProjectZ(1.));
    const float bottom = float(layer.bottom);
    const float top = float(layer.top);
    for (stl_vertex &vertex : slab.vertices)
    {
        vertex.x() = float(unscaled(double(vertex.x())));
        vertex.y() = float(unscaled(double(vertex.y())));
        vertex.z() = vertex.z() < 0.5f ? bottom : top;
    }
    if (its_volume(slab) < 0.f)
        its_flip_triangles(slab);
    return slab;
}

} // namespace

// Writes the [CALRIDGE] line itself, because only here are the first ridge's islands, holes and points known and the
// time the ridges take measured
indexed_triangle_set calibration_ridges(const indexed_triangle_set &body, double bottom,
                                        const std::vector<CalibrationMark> &marks, double layer_height, double out)
{
    const auto started = std::chrono::steady_clock::now();
    indexed_triangle_set ridges;
    // A call that makes no ridge still writes its line, with the reason, so that a test left with no Ridges part is
    // seen in the debug output as well as refused by the check after slicing
    const auto none = [&ridges](const char *why)
    {
        dbg_log(DBG_PERIMETERS, 0., "CALRIDGE",
                "ridges=0 islands=0 holes=0 gaps=0 points=0 triangles=0 arc=%s ms=0 why=%s",
                calibration_number_token(CAL_RIDGE_ARC_MM).c_str(), why);
        return ridges;
    };
    if (body.indices.empty())
        return none("no_body");
    if (!(layer_height > 0.) || !(out > 0.))
        return none("no_size");
    const std::vector<RidgeLayer> layers = ridge_layers(bottom, marks, layer_height);
    if (layers.empty())
        return none("no_layer");

    // Every layer cut at its middle in one call, the planes from the lowest up as the slicer takes them
    const auto middle = [&layers](size_t k)
    {
        return float(0.5 * (layers[k].bottom + layers[k].top));
    };
    std::vector<size_t> order(layers.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&middle](size_t a, size_t b) { return middle(a) < middle(b); });
    std::vector<float> planes;
    planes.reserve(order.size());
    for (const size_t k : order)
        planes.push_back(middle(k));
    std::vector<ExPolygons> sorted = slice_mesh_ex(body, planes, MeshSlicingParamsEx{});
    std::vector<ExPolygons> cuts(layers.size());
    for (size_t i = 0; i < order.size() && i < sorted.size(); ++i)
        cuts[order[i]] = std::move(sorted[i]);

    // What the debug line reports: the layers that have a ridge, and the first ridge's outline and triangles
    size_t made = 0;
    size_t islands = 0;
    size_t holes = 0;
    size_t gaps_kept = 0;
    size_t points = 0;
    size_t triangles = 0;
    const float delta = float(scaled<double>(out));
    const double arc = scaled<double>(CAL_RIDGE_ARC_MM);
    for (size_t k = 0; k < layers.size(); ++k)
    {
        // The cut with the points dropped that lie on a straight stretch, then every edge out mm farther out, its
        // outside corners round
        const ExPolygons cut = calibration_tidy(cuts[k], CAL_RIDGE_ARC_MM);
        ExPolygons grown = offset_ex(cut, delta, JoinType::Round, arc);
        // Where growing closes a gap of the cut, a slot through the ridge keeps the gap open, so that the ridge never
        // comes within CAL_RIDGE_GAP_MM of itself across the gap
        const ExPolygons closed = ridge_closed(cut, delta, arc);
        const ExPolygons gaps = ridge_gaps(cut, closed);
        const Polygons slots = gaps.empty() ? Polygons() : ridge_slots(cut, closed, gaps, delta, double(middle(k)));
        if (!slots.empty())
            grown = diff_ex(grown, slots);
        if (grown.empty())
            continue;
        indexed_triangle_set slab = slab_of(grown, layers[k]);
        if (made == 0)
        {
            islands = grown.size();
            for (const ExPolygon &island : grown)
                holes += island.holes.size();
            gaps_kept = slots.size();
            points = points_of(grown);
            triangles = slab.indices.size();
        }
        ++made;
        its_merge(ridges, std::move(slab));
    }

    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    dbg_log(DBG_PERIMETERS, 0., "CALRIDGE",
            "ridges=%zu islands=%zu holes=%zu gaps=%zu points=%zu triangles=%zu arc=%s ms=%lld", made, islands, holes,
            gaps_kept, points, triangles, calibration_number_token(CAL_RIDGE_ARC_MM).c_str(), ms);
    return ridges;
}

} // namespace Luminary
