///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "SeamAligned.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "SeamGeometry.hpp"
#include "luminary/gcode/seams/model_queries/ModelVisibility.hpp"
#include "luminary/geometry/index/KDTreeIndirect.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "tcbspan/span.hpp"

namespace Luminary::Seams::Aligned
{
using Perimeters::PointType;
using Perimeters::PointClassification;

namespace Impl
{
const Perimeters::Perimeter::PointTrees &pick_trees(const Perimeters::Perimeter &perimeter, const PointType point_type)
{
    switch (point_type)
    {
    case PointType::enforcer:
        return perimeter.enforced_points;
    case PointType::blocker:
        return perimeter.blocked_points;
    case PointType::common:
        return perimeter.common_points;
    }
    throw std::runtime_error("Point trees for point type do not exist.");
}

const Perimeters::Perimeter::OptionalPointTree &pick_tree(const Perimeters::Perimeter::PointTrees &point_trees,
                                                          const PointClassification &point_classification)
{
    switch (point_classification)
    {
    case PointClassification::overhang:
        return point_trees.overhanging_points;
    case PointClassification::embedded:
        return point_trees.embedded_points;
    case PointClassification::common:
        return point_trees.common_points;
    }
    throw std::runtime_error("Point tree for classification does not exist.");
}

SeamChoice pick_seam_option(const Perimeters::Perimeter &perimeter, const SeamOptions &options)
{
    const std::vector<PointType> &types{perimeter.point_types};
    const std::vector<PointClassification> &classifications{perimeter.point_classifications};
    const std::vector<Vec2d> &positions{perimeter.positions};

    unsigned closeset_point_value = get_point_value(types.at(options.closest), classifications[options.closest]);

    if (options.snapped)
    {
        unsigned snapped_point_value = get_point_value(types.at(*options.snapped), classifications[*options.snapped]);
        if (snapped_point_value >= closeset_point_value)
        {
            const Vec2d position{positions.at(*options.snapped)};
            return {*options.snapped, *options.snapped, position};
        }
    }

    unsigned adjacent_point_value = get_point_value(types.at(options.adjacent), classifications[options.adjacent]);
    if (adjacent_point_value < closeset_point_value)
    {
        const Vec2d position = positions[options.closest];
        return {options.closest, options.closest, position};
    }

    const std::size_t next_index{options.adjacent_forward ? options.adjacent : options.closest};
    const std::size_t previous_index{options.adjacent_forward ? options.closest : options.adjacent};
    return {previous_index, next_index, options.on_edge};
}

std::optional<std::size_t> snap_to_angle(const Vec2d &point, const std::size_t search_start,
                                         const Perimeters::Perimeter &perimeter, const double max_detour)
{
    using Perimeters::AngleType;
    const std::vector<Vec2d> &positions{perimeter.positions};
    const std::vector<AngleType> &angle_types{perimeter.angle_types};

    std::optional<std::size_t> match;
    double min_distance{std::numeric_limits<double>::infinity()};
    AngleType angle_type{AngleType::convex};

    const auto visitor{[&](const std::size_t index)
                       {
                           const double distance = (positions[index] - point).norm();
                           if (distance > max_detour)
                           {
                               return true;
                           }
                           if (angle_types[index] == angle_type && distance < min_distance)
                           {
                               match = index;
                               min_distance = distance;
                               return true;
                           }
                           return false;
                       }};
    Geometry::visit_backward(search_start, positions.size(), visitor);
    Geometry::visit_forward(search_start, positions.size(), visitor);
    if (match)
    {
        return match;
    }

    min_distance = std::numeric_limits<double>::infinity();
    angle_type = AngleType::concave;

    Geometry::visit_backward(search_start, positions.size(), visitor);
    Geometry::visit_forward(search_start, positions.size(), visitor);

    return match;
}

// Contiguous runs of enforcer vertices of one kind (straightened or freehand) by perimeter index,
// wrap-aware.
std::vector<std::vector<std::size_t>> get_enforcer_runs(const Perimeters::Perimeter &perimeter)
{
    const std::size_t n{perimeter.positions.size()};
    std::vector<std::vector<std::size_t>> runs;
    if (n == 0)
        return runs;

    std::size_t start{n};
    for (std::size_t i = 0; i < n; ++i)
        if (perimeter.point_types[i] != PointType::enforcer)
        {
            start = i;
            break;
        }
    if (start == n)
    {
        // The whole perimeter is painted: start where the kind of paint changes.
        for (std::size_t i = 0; i < n && start == n; ++i)
            if (Perimeters::is_freehand(perimeter, i) != Perimeters::is_freehand(perimeter, i == 0 ? n - 1 : i - 1))
                start = i;
        if (start == n)
        {
            // One kind all round: one run.
            runs.emplace_back(n);
            std::iota(runs.back().begin(), runs.back().end(), std::size_t{0});
            return runs;
        }
    }

    std::vector<std::size_t> run;
    for (std::size_t k = 0; k < n; ++k)
    {
        const std::size_t i{(start + k) % n};
        if (perimeter.point_types[i] == PointType::enforcer)
        {
            if (!run.empty() && Perimeters::is_freehand(perimeter, run.back()) != Perimeters::is_freehand(perimeter, i))
            {
                runs.push_back(std::move(run));
                run.clear();
            }
            run.push_back(i);
        }
        else if (!run.empty())
        {
            runs.push_back(std::move(run));
            run.clear();
        }
    }
    if (!run.empty())
        runs.push_back(std::move(run));
    return runs;
}

// The arc-length interpolated midpoint of a painted run.
Vec2d get_run_midpoint(const Perimeters::Perimeter &perimeter, const std::vector<std::size_t> &run)
{
    if (run.size() == 1)
        return perimeter.positions[run.front()];
    double total{0.0};
    for (std::size_t i = 0; i + 1 < run.size(); ++i)
        total += (perimeter.positions[run[i + 1]] - perimeter.positions[run[i]]).norm();
    if (total <= 0.0)
        return perimeter.positions[run.front()];
    const double half{total / 2.0};
    double accumulated{0.0};
    for (std::size_t i = 0; i + 1 < run.size(); ++i)
    {
        const Vec2d &a{perimeter.positions[run[i]]};
        const Vec2d &b{perimeter.positions[run[i + 1]]};
        const double segment{(b - a).norm()};
        if (accumulated + segment >= half)
        {
            const double t{segment > 0.0 ? (half - accumulated) / segment : 0.0};
            return Vec2d{a + t * (b - a)};
        }
        accumulated += segment;
    }
    return perimeter.positions[run.back()];
}

// A vertex turning more than this (radians, either way) is a corner: a painted run that covers
// one seams on it when the corner is within corner_reach of where the paint puts the seam.
constexpr double corner_snap_angle = 55.0 * M_PI / 180.0;
// Two corners whose turns differ by less than this (radians) are as sharp as each other.
constexpr double corner_angle_slack = 1e-6;
// Slack on corner_reach, so a corner exactly at the reach is not decided by rounding.
constexpr double corner_reach_slack = 1e-6;

// Every corner a painted run covers.
std::vector<RunCorner> get_run_corners(const Perimeters::Perimeter &perimeter, const std::vector<std::size_t> &run)
{
    std::vector<RunCorner> corners;
    for (const std::size_t index : run)
    {
        if (index >= perimeter.angles.size())
            continue;
        const double turn{std::abs(perimeter.angles[index])};
        if (turn > corner_snap_angle)
            corners.push_back({perimeter.positions[index], turn});
    }
    return corners;
}

std::optional<Vec2d> corner_within_reach(const std::vector<RunCorner> &corners, const Vec2d &place)
{
    const RunCorner *best{nullptr};
    for (const RunCorner &corner : corners)
    {
        if ((corner.position - place).norm() > corner_reach + corner_reach_slack)
            continue;
        if (best == nullptr)
        {
            best = &corner;
            continue;
        }
        const bool sharper{corner.turn > best->turn + corner_angle_slack};
        const bool as_sharp_and_nearer{corner.turn >= best->turn - corner_angle_slack &&
                                       (corner.position - place).norm() < (best->position - place).norm()};
        if (sharper || as_sharp_and_nearer)
            best = &corner;
    }
    if (best == nullptr)
        return std::nullopt;
    return best->position;
}

// The distance from place to the nearest of corners; infinite when there are none.
double nearest_corner_distance(const std::vector<RunCorner> &corners, const Vec2d &place)
{
    double nearest{std::numeric_limits<double>::infinity()};
    for (const RunCorner &corner : corners)
        nearest = std::min(nearest, (corner.position - place).norm());
    return nearest;
}

// The point of a perimeter's outline nearest point.
Vec2d foot_on_outline(const Perimeters::Perimeter &perimeter, const Vec2d &point)
{
    const std::vector<Vec2d> &positions{perimeter.positions};
    const std::size_t count{positions.size()};
    if (count == 0)
        return point;
    if (count == 1)
        return positions.front();
    Vec2d foot{positions.front()};
    double nearest_distance{std::numeric_limits<double>::infinity()};
    for (std::size_t i{0}; i < count; ++i)
    {
        const Linef edge{positions[i], positions[i + 1 == count ? 0 : i + 1]};
        const auto [on_edge, distance] = Geometry::distance_to_segment_squared(edge, point);
        if (distance < nearest_distance)
        {
            foot = on_edge;
            nearest_distance = distance;
        }
    }
    return foot;
}

// Counts and logs whether a corner took the seam of a painted slice whose run covers one: `off` is the distance
// from where the paint puts the seam to the corner taken, else to the run's nearest corner.
void log_painted_corner(const double z, const bool freehand, const bool taken, const double off)
{
    // Each counter binds to its name on first use, so each name has its own call
    if (taken)
        DBG_COUNT("SEAM_PAINT_CORNER");
    else
        DBG_COUNT("SEAM_PAINT_CORNER_PASSED");
    dbg_log(DBG_PERIMETERS, z, "PERIM", "SEAM_PAINT_CORNER z=%.3f kind=%s off=%.3fmm taken=%d", z,
            freehand ? "freehand" : "straightened", off, taken ? 1 : 0);
}

// The seam target on a painted perimeter is the arc-length interpolated midpoint
// of the painted run: always on the wall (the vertex mean sits off the wall on concave arcs
// and its projection amplifies sampling jitter) and continuous under vertex flicker (a
// median vertex steps by one vertex spacing when the run gains or loses a sample, which
// prints as a staircase on a straight painted line). A corner the run covers within
// corner_reach of that midpoint takes the seam instead. With several painted runs the one
// nearest the reference keeps the column on one region; the distance is not capped, so a
// painted line that moves laterally as the wall rises is followed instead of dropped.
std::optional<PaintedTarget> get_enforcer_run_target(const Perimeters::Perimeter &perimeter,
                                                     const Vec2d &reference_position)
{
    const std::vector<std::vector<std::size_t>> runs{get_enforcer_runs(perimeter)};
    if (runs.empty())
        return std::nullopt;

    const std::vector<std::size_t> *best{&runs.front()};
    if (runs.size() > 1)
    {
        double best_distance{std::numeric_limits<double>::infinity()};
        for (const std::vector<std::size_t> &run : runs)
        {
            double run_distance{std::numeric_limits<double>::infinity()};
            for (const std::size_t index : run)
                run_distance = std::min(run_distance, (perimeter.positions[index] - reference_position).norm());
            if (run_distance < best_distance)
            {
                best_distance = run_distance;
                best = &run;
            }
        }
    }

    const std::vector<std::size_t> &run{*best};
    const bool freehand{Perimeters::is_freehand(perimeter, run.front())};
    const Vec2d midpoint{get_run_midpoint(perimeter, run)};
    PaintedTarget target{midpoint, freehand, false, midpoint, get_run_corners(perimeter, run)};
    if (const std::optional<Vec2d> corner{corner_within_reach(target.corners, midpoint)})
    {
        target.position = *corner;
        target.corner = true;
    }
    return target;
}

std::optional<Vec2d> get_enforcer_run_midpoint(const Perimeters::Perimeter &perimeter, const Vec2d &reference_position)
{
    const std::optional<PaintedTarget> target{get_enforcer_run_target(perimeter, reference_position)};
    if (!target)
        return std::nullopt;
    return target->position;
}

std::optional<SeamChoice> choose_painted_seam(const Perimeters::Perimeter &perimeter, const Vec2d &reference_position,
                                              const double max_detour)
{
    const std::optional<Vec2d> midpoint{get_enforcer_run_midpoint(perimeter, reference_position)};
    if (!midpoint)
        return std::nullopt;
    SeamChoice choice{Seams::choose_seam_point(perimeter, Nearest{*midpoint, max_detour})};
    choice.position = *midpoint;
    DBG_COUNT("SEAM_PAINT_CENTERLINE");
    return choice;
}

SeamOptions get_seam_options(const Perimeters::Perimeter &perimeter, const Vec2d &prefered_position,
                             const Perimeters::Perimeter::PointTree &points_tree, const double max_detour)
{
    const std::vector<Vec2d> &positions{perimeter.positions};

    const std::size_t closest{find_closest_point(points_tree, prefered_position.head<2>())};
    std::size_t previous{closest == 0 ? positions.size() - 1 : closest - 1};
    std::size_t next{closest == positions.size() - 1 ? 0 : closest + 1};

    const Vec2d previous_adjacent_point{positions[previous]};
    const Vec2d closest_point{positions[closest]};
    const Vec2d next_adjacent_point{positions[next]};

    const Linef previous_segment{previous_adjacent_point, closest_point};
    const auto [previous_point, previous_distance] = Geometry::distance_to_segment_squared(previous_segment,
                                                                                           prefered_position);
    const Linef next_segment{closest_point, next_adjacent_point};
    const auto [next_point, next_distance] = Geometry::distance_to_segment_squared(next_segment, prefered_position);

    const bool adjacent_forward{next_distance < previous_distance};
    const Vec2d nearest_point{adjacent_forward ? next_point : previous_point};
    const std::size_t adjacent{adjacent_forward ? next : previous};

    std::optional<std::size_t> snapped{snap_to_angle(nearest_point.head<2>(), closest, perimeter, max_detour)};

    return {
        closest, adjacent, adjacent_forward, snapped, nearest_point,
    };
}

// The seam of a perimeter on its painted column. Nearest takes an edge beside the vertex closest to
// the column, and the loop's start is projected along that edge's normal. On a long edge with no
// vertex near the column that vertex can lie on another part of the outline, which would slide the
// start along the edge, so the edge nearest the column and the column's foot on it are taken
// instead. A corner Nearest snapped to within max_detour of that foot is kept.
SeamChoice seam_on_column(const Perimeters::Perimeter &perimeter, const Vec2d &column, const double max_detour)
{
    SeamChoice choice{Seams::choose_seam_point(perimeter, Nearest{column, max_detour})};
    choice.position = column;

    const std::vector<Vec2d> &positions{perimeter.positions};
    const std::size_t count{positions.size()};
    if (count < 2)
        return choice;
    std::size_t nearest_edge{0};
    Vec2d foot{positions.front()};
    double nearest_distance{std::numeric_limits<double>::infinity()};
    for (std::size_t i{0}; i < count; ++i)
    {
        const Linef edge{positions[i], positions[i + 1 == count ? 0 : i + 1]};
        const auto [point, distance] = Geometry::distance_to_segment_squared(edge, column);
        if (distance < nearest_distance)
        {
            nearest_edge = i;
            foot = point;
            nearest_distance = distance;
        }
    }

    if (choice.previous_index == choice.next_index)
    {
        if ((positions[choice.previous_index] - foot).norm() <= max_detour)
            return choice;
    }
    else
    {
        // Two edges meeting at the column's foot are a tie, not a reason to move
        constexpr double tie{1e-6};
        const Linef chosen{positions[choice.previous_index], positions[choice.next_index]};
        const double chosen_distance{Geometry::distance_to_segment_squared(chosen, column).second};
        if (std::sqrt(chosen_distance) <= std::sqrt(nearest_distance) + tie)
            return choice;
    }
    DBG_COUNT("SEAM_PAINT_COLUMN_EDGE");
    return {nearest_edge, nearest_edge + 1 == count ? 0 : nearest_edge + 1, foot};
}

// Two painted slices up to this far apart in height (mm) belong to one stroke: a shorter gap is
// paint the slicing missed or the brush skipped, a longer one was left unpainted. A single
// paint-free slice is bridged at any layer height.
constexpr double max_bridged_gap = 0.8;
// A run midpoint farther than this (mm) from the previous painted slice's starts a new stroke,
// whatever the height between them: the paint moved to another stroke, it did not lean.
constexpr double max_stroke_step = 3.0;
// Slack on both limits, so a gap or step that equals one exactly is not decided by rounding.
constexpr double stroke_limit_slack = 1e-6;
// A straightened stroke stays one straight line unless the paint of one of its layers lies farther
// than this (mm) from the line. Then it is cut where its paint turns and each part gets its own
// line, so two strokes painted at different angles, or a curve, are not forced onto one chord.
constexpr double max_line_deviation = 1.0;

// The paint centre of one painted slice of a straightened stroke
struct PaintPoint
{
    double z;
    Vec2d midpoint;
};

// The least-squares line through some of a stroke's paint centres by height, the centre farthest
// from it and the sum of their squared distances from it.
struct LineFit
{
    double z_mean{0.0};
    Vec2d midpoint_mean{Vec2d::Zero()};
    Vec2d lean{Vec2d::Zero()};
    double worst{0.0};
    double worst_z{0.0};
    double squared_error{0.0};

    Vec2d at(const double z) const { return midpoint_mean + (z - z_mean) * lean; }
};

LineFit fit_line(const std::vector<PaintPoint> &points, const std::size_t begin, const std::size_t end)
{
    LineFit fit;
    const double count{double(end - begin)};
    for (std::size_t i = begin; i < end; ++i)
    {
        fit.z_mean += points[i].z / count;
        fit.midpoint_mean += points[i].midpoint / count;
    }
    double variance{0.0};
    Vec2d covariance{Vec2d::Zero()};
    for (std::size_t i = begin; i < end; ++i)
    {
        const double dz{points[i].z - fit.z_mean};
        variance += dz * dz;
        covariance += dz * (points[i].midpoint - fit.midpoint_mean);
    }
    if (variance > 0.0)
        fit.lean = covariance / variance;
    fit.worst_z = points[begin].z;
    for (std::size_t i = begin; i < end; ++i)
    {
        const double off{(points[i].midpoint - fit.at(points[i].z)).norm()};
        fit.squared_error += off * off;
        if (off > fit.worst)
        {
            fit.worst = off;
            fit.worst_z = points[i].z;
        }
    }
    return fit;
}

// A stroke's paint centres, lowest first, cut into runs that each lie within max_line_deviation of
// their own line. A run that does not is cut at the centre farthest from the chord between its
// ends, where the paint turns; that centre goes with whichever side it fits better, and each side
// keeps at least two centres.
std::vector<std::pair<std::size_t, std::size_t>> straight_runs(const std::vector<PaintPoint> &points)
{
    std::vector<std::pair<std::size_t, std::size_t>> runs;
    std::vector<std::pair<std::size_t, std::size_t>> pending{{0, points.size()}};
    while (!pending.empty())
    {
        const auto [begin, end]{pending.back()};
        pending.pop_back();
        std::optional<std::size_t> cut;
        if (end - begin >= 4 && fit_line(points, begin, end).worst > max_line_deviation)
        {
            const PaintPoint &low{points[begin]};
            const PaintPoint &high{points[end - 1]};
            double farthest{-1.0};
            std::size_t turn{begin + 1};
            for (std::size_t i = begin + 1; i + 1 < end; ++i)
            {
                const double t{high.z > low.z ? (points[i].z - low.z) / (high.z - low.z) : 0.0};
                const double off{(points[i].midpoint - (low.midpoint + t * (high.midpoint - low.midpoint))).norm()};
                if (off > farthest)
                {
                    farthest = off;
                    turn = i;
                }
            }
            double best{std::numeric_limits<double>::max()};
            for (const std::size_t split : {turn + 1, turn})
                if (split >= begin + 2 && end >= split + 2)
                {
                    const double error{fit_line(points, begin, split).squared_error +
                                       fit_line(points, split, end).squared_error};
                    if (error < best)
                    {
                        best = error;
                        cut = split;
                    }
                }
        }
        if (cut)
        {
            DBG_COUNT("SEAM_PAINT_SPLIT");
            pending.emplace_back(*cut, end);
            pending.emplace_back(begin, *cut);
        }
        else
            runs.emplace_back(begin, end);
    }
    std::sort(runs.begin(), runs.end());
    return runs;
}

// The painted slices of a shell split into strokes, each stroke its slice indices in order. A
// stroke is one kind of paint: a slice whose paint is the other kind starts a new stroke. Steps
// are measured between run midpoints, so a corner target never splits a stroke.
std::vector<std::vector<std::size_t>> get_painted_strokes(const Shells::Shell<> &shell,
                                                          const std::vector<std::optional<PaintedTarget>> &targets)
{
    std::vector<std::vector<std::size_t>> strokes;
    std::optional<std::size_t> previous;
    for (std::size_t k = 0; k < targets.size(); ++k)
    {
        if (!targets[k])
            continue;
        const bool bridged{previous &&
                           (k - *previous <= 2 || shell[k].boundary.slice_z - shell[*previous].boundary.slice_z <=
                                                      max_bridged_gap + stroke_limit_slack)};
        const bool stepped{previous && (targets[k]->midpoint - targets[*previous]->midpoint).norm() >
                                           max_stroke_step + stroke_limit_slack};
        const bool same_kind{previous && targets[k]->freehand == targets[*previous]->freehand};
        const bool continues{bridged && !stepped && same_kind};
        if (!continues)
        {
            if (previous)
            {
                DBG_COUNT("SEAM_PAINT_STROKE_BREAK");
                if (!bridged)
                    DBG_COUNT("SEAM_PAINT_STROKE_BREAK_HEIGHT");
                else if (!stepped)
                    DBG_COUNT("SEAM_PAINT_STROKE_BREAK_KIND");
                const double z{shell[k].boundary.slice_z};
                dbg_log(DBG_PERIMETERS, z, "PERIM",
                        "SEAM_PAINT_STROKE_BREAK reason=%s step=%.3fmm height=%.3fmm gap=%zu",
                        !bridged ? "height" : (stepped ? "step" : "kind"),
                        (targets[k]->midpoint - targets[*previous]->midpoint).norm(),
                        z - shell[*previous].boundary.slice_z, k - *previous - 1);
            }
            strokes.emplace_back();
        }
        strokes.back().push_back(k);
        previous = k;
    }
    return strokes;
}

// The painted targets and strokes of one shell, with each slice of a stroke's span on its stroke's
// raw path: a painted slice at its own target (freehand) or run midpoint (straightened), a
// paint-free slice inside the stroke at the point at its height between its painted neighbours'.
// The straightened strokes are then fitted, across shells, by get_painted_lines.
struct ShellPaint
{
    std::vector<std::optional<PaintedTarget>> targets;
    PaintedLine line;
};

// `below` holds the paint centres of the layer under the shell's first slice, in the shells below
// it. The first slice takes the run nearest one of them, so a stroke that reaches a new outline goes
// on with its own paint where another stroke shares the outline; with none, it takes the run nearest
// where its outline starts.
ShellPaint get_shell_paint(const Shells::Shell<> &shell, const std::vector<Vec2d> &below)
{
    const std::size_t n{shell.size()};
    ShellPaint paint;
    paint.targets.resize(n);
    {
        std::optional<Vec2d> previous;
        for (std::size_t k = 0; k < n; ++k)
        {
            const Perimeters::Perimeter &perimeter{shell[k].boundary};
            if (k == 0 && !below.empty())
            {
                double nearest{std::numeric_limits<double>::max()};
                for (const Vec2d &centre : below)
                {
                    std::optional<PaintedTarget> candidate{get_enforcer_run_target(perimeter, centre)};
                    if (candidate && (candidate->midpoint - centre).norm() < nearest)
                    {
                        nearest = (candidate->midpoint - centre).norm();
                        paint.targets[k] = candidate;
                    }
                }
                if (paint.targets[k])
                    DBG_COUNT("SEAM_PAINT_CONTINUED");
            }
            else
            {
                const Vec2d reference{previous ? *previous : Vec2d{perimeter.positions.front()}};
                paint.targets[k] = get_enforcer_run_target(perimeter, reference);
            }
            if (paint.targets[k])
                previous = paint.targets[k]->midpoint;
        }
    }

    paint.line = PaintedLine{std::vector<std::optional<Vec2d>>(n), get_painted_strokes(shell, paint.targets), {}};
    for (const std::vector<std::size_t> &stroke : paint.line.strokes)
    {
        const bool freehand{paint.targets[stroke.front()]->freehand};
        paint.line.stroke_freehand.push_back(freehand);
        const auto sample_of = [&](const std::size_t k)
        {
            return freehand ? paint.targets[k]->position : paint.targets[k]->midpoint;
        };
        for (std::size_t j = 0; j < stroke.size(); ++j)
        {
            const std::size_t to{stroke[j]};
            paint.line.positions[to] = sample_of(to);
            if (j == 0)
                continue;
            const std::size_t from{stroke[j - 1]};
            const Vec2d a{sample_of(from)};
            const Vec2d b{sample_of(to)};
            const double z_from{shell[from].boundary.slice_z};
            const double span{shell[to].boundary.slice_z - z_from};
            for (std::size_t gap = from + 1; gap < to; ++gap)
            {
                const double t{(shell[gap].boundary.slice_z - z_from) / span};
                paint.line.positions[gap] = a + t * (b - a);
                DBG_COUNT("SEAM_PAINT_BRIDGED");
            }
        }
        if (freehand)
        {
            DBG_COUNT_ADD("SEAM_PAINT_FREEHAND", stroke.size());
            // A freehand slice is decided on its own paint; a straightened one by its line, in get_painted_lines
            for (const std::size_t k : stroke)
            {
                const PaintedTarget &target{*paint.targets[k]};
                if (!target.corners.empty())
                    log_painted_corner(shell[k].boundary.slice_z, true, target.corner,
                                       target.corner ? (target.position - target.midpoint).norm()
                                                     : nearest_corner_distance(target.corners, target.midpoint));
            }
        }
    }
    return paint;
}

// The painted seam positions of several shells. A freehand stroke is each slice's own target,
// corner or midpoint. A straightened stroke is one straight line fitted through the run midpoints
// of its painted slices by height, so a change of layer height does not bend it, and every slice
// of its span lies on the line, unless its paint strays more than max_line_deviation from the line:
// then it is cut into straight runs where its paint turns, each with its own line. A slice whose
// run covers a corner seams in the corner only when the corner is within corner_reach of the line.
// Where a layer's outline splits around a hole or joins above it, the layers above belong to
// another shell, so a straightened stroke ending in one shell continues in another when that
// stroke starts above it within the gap and the sideways step a stroke allows: the two are fitted
// as one line. A slice outside every stroke has none.
std::vector<PaintedLine> get_painted_lines(const std::vector<const Shells::Shell<> *> &shells)
{
    // The shells are read lowest first, so the first slice of each knows the paint centres of the
    // layer below it in the shells already read
    std::vector<std::size_t> order(shells.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    const auto first_layer = [&](const std::size_t s)
    {
        return shells[s]->empty() ? std::numeric_limits<std::size_t>::max() : shells[s]->front().layer_index;
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](const std::size_t a, const std::size_t b) { return first_layer(a) < first_layer(b); });
    std::vector<ShellPaint> paint(shells.size());
    std::map<std::size_t, std::vector<Vec2d>> centres_by_layer;
    for (const std::size_t s : order)
    {
        const Shells::Shell<> &shell{*shells[s]};
        std::vector<Vec2d> below;
        if (!shell.empty() && shell.front().layer_index > 0)
            if (const auto found{centres_by_layer.find(shell.front().layer_index - 1)}; found != centres_by_layer.end())
                below = found->second;
        paint[s] = get_shell_paint(shell, below);
        for (std::size_t k = 0; k < shell.size(); ++k)
            if (paint[s].targets[k])
                centres_by_layer[shell[k].layer_index].push_back(paint[s].targets[k]->midpoint);
    }

    // The straightened strokes, each by its shell and its index in that shell's strokes
    struct StrokeRef
    {
        std::size_t shell;
        std::size_t stroke;
    };
    std::vector<StrokeRef> strokes;
    for (std::size_t s = 0; s < paint.size(); ++s)
        for (std::size_t t = 0; t < paint[s].line.strokes.size(); ++t)
            if (!paint[s].line.stroke_freehand[t])
                strokes.push_back({s, t});
    const auto slice_index = [&](const StrokeRef &ref, const bool last)
    {
        const std::vector<std::size_t> &indices{paint[ref.shell].line.strokes[ref.stroke]};
        return last ? indices.back() : indices.front();
    };
    const auto slice_of = [&](const StrokeRef &ref, const bool last) -> const Shells::Slice<> &
    {
        return (*shells[ref.shell])[slice_index(ref, last)];
    };
    const auto midpoint_of = [&](const StrokeRef &ref, const bool last) -> const Vec2d &
    {
        return paint[ref.shell].targets[slice_index(ref, last)]->midpoint;
    };

    // Every pair where one stroke could continue another in a different shell
    struct Join
    {
        std::size_t layer_gap;
        double step;
        std::size_t from;
        std::size_t to;
    };
    std::vector<Join> joins;
    for (std::size_t a = 0; a < strokes.size(); ++a)
        for (std::size_t b = 0; b < strokes.size(); ++b)
        {
            if (strokes[a].shell == strokes[b].shell)
                continue;
            const Shells::Slice<> &end{slice_of(strokes[a], true)};
            const Shells::Slice<> &start{slice_of(strokes[b], false)};
            if (start.layer_index <= end.layer_index)
                continue;
            const std::size_t layer_gap{start.layer_index - end.layer_index};
            const bool bridged{layer_gap <= 2 ||
                               start.boundary.slice_z - end.boundary.slice_z <= max_bridged_gap + stroke_limit_slack};
            const double step{(midpoint_of(strokes[b], false) - midpoint_of(strokes[a], true)).norm()};
            if (bridged && step <= max_stroke_step + stroke_limit_slack)
                joins.push_back({layer_gap, step, a, b});
        }
    // The nearest continuation wins, so a stroke reaching an outline that splits goes on with the
    // part its paint is on
    std::sort(joins.begin(), joins.end(), [](const Join &l, const Join &r)
              { return std::tie(l.layer_gap, l.step, l.from, l.to) < std::tie(r.layer_gap, r.step, r.from, r.to); });
    std::vector<std::optional<std::size_t>> next(strokes.size()), previous(strokes.size());
    for (const Join &join : joins)
        if (!next[join.from] && !previous[join.to])
        {
            next[join.from] = join.to;
            previous[join.to] = join.from;
            DBG_COUNT("SEAM_PAINT_JOINED");
        }

    for (std::size_t first = 0; first < strokes.size(); ++first)
    {
        if (previous[first])
            continue;
        std::vector<StrokeRef> chain{strokes[first]};
        for (std::optional<std::size_t> link{next[first]}; link; link = next[*link])
            chain.push_back(strokes[*link]);

        // The paint centre of every painted slice of the stroke, lowest first, cut into straight runs,
        // each with its least-squares line
        std::vector<PaintPoint> points;
        for (const StrokeRef &ref : chain)
            for (const std::size_t k : paint[ref.shell].line.strokes[ref.stroke])
                points.push_back({(*shells[ref.shell])[k].boundary.slice_z, paint[ref.shell].targets[k]->midpoint});
        const std::vector<std::pair<std::size_t, std::size_t>> runs{straight_runs(points)};
        std::vector<LineFit> fits;
        fits.reserve(runs.size());
        for (const auto &[begin, end] : runs)
            fits.push_back(fit_line(points, begin, end));
        // A slice lies on the line of the lowest run that reaches its height
        const auto on_line = [&](const double z) -> Vec2d
        {
            for (std::size_t r = 0; r + 1 < runs.size(); ++r)
                if (z <= points[runs[r].second - 1].z)
                    return fits[r].at(z);
            return fits.back().at(z);
        };

        for (const StrokeRef &ref : chain)
        {
            const Shells::Shell<> &shell{*shells[ref.shell]};
            ShellPaint &shell_paint{paint[ref.shell]};
            const std::vector<std::size_t> &indices{shell_paint.line.strokes[ref.stroke]};
            for (std::size_t k = indices.front(); k <= indices.back(); ++k)
                shell_paint.line.positions[k] = on_line(shell[k].boundary.slice_z);
            // The line places the seam: a corner the slice's paint covers takes it only within corner_reach of the
            // point of the slice's outline nearest the line
            for (const std::size_t k : indices)
            {
                const std::vector<RunCorner> &corners{shell_paint.targets[k]->corners};
                if (corners.empty())
                    continue;
                const Vec2d place{foot_on_outline(shell[k].boundary, *shell_paint.line.positions[k])};
                const std::optional<Vec2d> corner{corner_within_reach(corners, place)};
                if (corner)
                    shell_paint.line.positions[k] = *corner;
                log_painted_corner(shell[k].boundary.slice_z, false, corner.has_value(),
                                   corner ? (*corner - place).norm() : nearest_corner_distance(corners, place));
            }
        }
        DBG_COUNT_ADD("SEAM_PAINT_STRAIGHTENED", points.size());
        for (std::size_t r = 0; r < runs.size(); ++r)
        {
            const double z_first{points[runs[r].first].z};
            dbg_log(DBG_PERIMETERS, z_first, "PERIM",
                    "SEAM_PAINT_LINE z=%.3f-%.3f slices=%zu part=%zu/%zu pieces=%zu lean=(%.4f,%.4f) worst_off=%.3fmm "
                    "at_z=%.3f",
                    z_first, points[runs[r].second - 1].z, runs[r].second - runs[r].first, r + 1, runs.size(),
                    chain.size(), fits[r].lean.x(), fits[r].lean.y(), fits[r].worst, fits[r].worst_z);
        }
    }

    std::vector<PaintedLine> lines;
    lines.reserve(paint.size());
    for (ShellPaint &shell_paint : paint)
        lines.push_back(std::move(shell_paint.line));
    return lines;
}

PaintedLine get_painted_line(const Shells::Shell<> &shell)
{
    return std::move(get_painted_lines({&shell}).front());
}

std::optional<SeamChoice> LeastVisible::operator()(const Perimeters::Perimeter &perimeter, const PointType point_type,
                                                   const PointClassification point_classification) const
{
    std::optional<size_t> chosen_index;
    double visibility{std::numeric_limits<double>::infinity()};

    for (std::size_t i{0}; i < perimeter.positions.size(); ++i)
    {
        if (perimeter.point_types[i] != point_type || perimeter.point_classifications[i] != point_classification)
        {
            continue;
        }
        const double point_visibility{precalculated_visibility[i]};

        if (point_visibility < visibility)
        {
            visibility = point_visibility;
            chosen_index = i;
        }
    }

    if (chosen_index)
    {
        return {{*chosen_index, *chosen_index, perimeter.positions[*chosen_index]}};
    }
    return std::nullopt;
}

std::optional<SeamChoice> Nearest::operator()(const Perimeters::Perimeter &perimeter, const PointType point_type,
                                              const PointClassification point_classification) const
{
    const Perimeters::Perimeter::PointTrees &trees{pick_trees(perimeter, point_type)};
    const Perimeters::Perimeter::OptionalPointTree &tree = pick_tree(trees, point_classification);
    if (tree)
    {
        const SeamOptions options{get_seam_options(perimeter, prefered_position, *tree, max_detour)};
        return pick_seam_option(perimeter, options);
    }
    return std::nullopt;
}
} // namespace Impl

double VisibilityCalculator::operator()(const SeamChoice &choice, const Perimeters::Perimeter &perimeter) const
{
    double visibility = points_visibility.calculate_point_visibility(
        to_3d(choice.position, perimeter.slice_z).cast<float>());

    const double angle{choice.previous_index == choice.next_index ? perimeter.angles[choice.previous_index] : 0.0};
    visibility += get_angle_visibility_modifier(angle, convex_visibility_modifier, concave_visibility_modifier);
    return visibility;
}

double VisibilityCalculator::get_angle_visibility_modifier(double angle, const double convex_visibility_modifier,
                                                           const double concave_visibility_modifier)
{
    const double weight_max{angle > 0 ? convex_visibility_modifier : concave_visibility_modifier};
    angle = std::abs(angle);
    const double right_angle{M_PI / 2.0};
    if (angle > right_angle)
    {
        return -weight_max;
    }
    const double angle_linear_weight{angle / right_angle};
    // It is smooth and at angle 0 slope is equal to `angle linear weight`, at right angle the slope is 0 and value is equal to weight max.
    const double angle_smooth_weight{angle / right_angle * weight_max +
                                     (right_angle - angle) / right_angle * angle_linear_weight};
    return -angle_smooth_weight;
}

std::vector<Vec2d> get_starting_positions(const Shells::Shell<> &shell)
{
    const Perimeters::Perimeter &perimeter{shell.front().boundary};

    std::vector<Vec2d> enforcers{Perimeters::extract_points(perimeter, Perimeters::PointType::enforcer)};
    if (!enforcers.empty())
    {
        // One starting position per painted run, at its arc-length midpoint.
        std::vector<Vec2d> starts;
        for (const std::vector<std::size_t> &run : Impl::get_enforcer_runs(perimeter))
            if (auto midpoint = Impl::get_enforcer_run_midpoint(perimeter, perimeter.positions[run.front()]))
                starts.push_back(*midpoint);
        return starts;
    }
    std::vector<Vec2d> common{Perimeters::extract_points(perimeter, Perimeters::PointType::common)};
    if (!common.empty())
    {
        return common;
    }
    return perimeter.positions;
}

struct LeastVisiblePoint
{
    SeamChoice choice;
    double visibility;
};

struct SeamCandidate
{
    std::vector<SeamChoice> choices;
    std::vector<double> visibilities;
};

std::vector<SeamChoice> get_shell_seam(
    const Shells::Shell<> &shell, const std::function<SeamChoice(const Perimeters::Perimeter &, std::size_t)> &chooser)
{
    std::vector<SeamChoice> result;
    result.reserve(shell.size());
    for (std::size_t i{0}; i < shell.size(); ++i)
    {
        const Shells::Slice<> &slice{shell[i]};
        if (slice.boundary.is_degenerate)
        {
            if (std::optional<SeamChoice> seam_choice{choose_degenerate_seam_point(slice.boundary)})
            {
                result.push_back(*seam_choice);
            }
            else
            {
                result.emplace_back();
            }
        }
        else
        {
            const SeamChoice choice{chooser(slice.boundary, i)};
            result.push_back(choice);
        }
    }
    return result;
}

SeamCandidate get_seam_candidate(const Shells::Shell<> &shell, const Vec2d &starting_position,
                                 const SeamChoiceVisibility &visibility_calculator, const Params &params,
                                 const std::vector<std::vector<double>> &precalculated_visibility,
                                 const std::vector<LeastVisiblePoint> &least_visible_points,
                                 const PaintedColumn &painted_column)
{
    using Perimeters::Perimeter, Perimeters::AngleType;

    std::vector<double> choice_visibilities(shell.size(), 1.0);
    std::vector<SeamChoice> choices{get_shell_seam(
        shell,
        // A slice on the painted column seams on it: every painted slice and every paint-free
        // slice inside a stroke has a column position. Any other slice continues from the
        // previous seam, unless that is too far or too visible.
        [&, reference_position{starting_position}](const Perimeter &perimeter, std::size_t slice_index) mutable
        {
            if (painted_column[slice_index])
            {
                const Vec2d column_position{*painted_column[slice_index]};
                const SeamChoice column_choice{Impl::seam_on_column(perimeter, column_position, params.max_detour)};
                choice_visibilities[slice_index] = visibility_calculator(column_choice, perimeter);
                reference_position = column_position;
                return column_choice;
            }

            SeamChoice candidate{
                Seams::choose_seam_point(perimeter, Impl::Nearest{reference_position, params.max_detour})};
            const bool is_too_far{(candidate.position - reference_position).norm() > params.max_detour};
            const LeastVisiblePoint &least_visible{least_visible_points[slice_index]};

            const bool is_on_edge{candidate.previous_index == candidate.next_index &&
                                  perimeter.angle_types[candidate.next_index] != AngleType::smooth};

            if (is_on_edge)
            {
                choice_visibilities[slice_index] = precalculated_visibility[slice_index][candidate.previous_index];
            }
            else
            {
                choice_visibilities[slice_index] = visibility_calculator(candidate, perimeter);
            }
            const bool is_too_visible{choice_visibilities[slice_index] >
                                      least_visible.visibility + params.jump_visibility_threshold};
            const bool can_be_on_edge{perimeter.angle_types[least_visible.choice.next_index] != AngleType::smooth};
            if (is_too_far || (can_be_on_edge && is_too_visible))
            {
                candidate = least_visible.choice;
                // Update the reference when jumping to least-visible, where the geometry differs a lot
                reference_position = candidate.position;
            }
            return candidate;
        })};

    return {std::move(choices), std::move(choice_visibilities)};
}

using ShellVertexVisibility = std::vector<std::vector<double>>;

std::vector<ShellVertexVisibility> get_shells_vertex_visibility(const Shells::Shells<> &shells,
                                                                const SeamChoiceVisibility &visibility_calculator)
{
    std::vector<ShellVertexVisibility> result;

    result.reserve(shells.size());
    std::transform(shells.begin(), shells.end(), std::back_inserter(result),
                   [](const Shells::Shell<> &shell) { return ShellVertexVisibility(shell.size()); });

    Geometry::iterate_nested(shells,
                             [&](const std::size_t shell_index, const std::size_t slice_index)
                             {
                                 const Shells::Shell<> &shell{shells[shell_index]};
                                 const Shells::Slice<> &slice{shell[slice_index]};
                                 const std::vector<Vec2d> &positions{slice.boundary.positions};

                                 for (std::size_t point_index{0}; point_index < positions.size(); ++point_index)
                                 {
                                     result[shell_index][slice_index].emplace_back(visibility_calculator(
                                         SeamChoice{point_index, point_index, positions[point_index]}, slice.boundary));
                                 }
                             });
    return result;
}

using ShellLeastVisiblePoints = std::vector<LeastVisiblePoint>;

std::vector<ShellLeastVisiblePoints> get_shells_least_visible_points(
    const Shells::Shells<> &shells, const std::vector<ShellVertexVisibility> &precalculated_visibility)
{
    std::vector<ShellLeastVisiblePoints> result;

    result.reserve(shells.size());
    std::transform(shells.begin(), shells.end(), std::back_inserter(result),
                   [](const Shells::Shell<> &shell) { return ShellLeastVisiblePoints(shell.size()); });

    Geometry::iterate_nested(
        shells,
        [&](const std::size_t shell_index, const std::size_t slice_index)
        {
            const Shells::Shell<> &shell{shells[shell_index]};
            const Shells::Slice<> &slice{shell[slice_index]};
            const SeamChoice least_visibile{
                Seams::choose_seam_point(slice.boundary,
                                         Impl::LeastVisible{precalculated_visibility[shell_index][slice_index]})};

            const double visibility{precalculated_visibility[shell_index][slice_index][least_visibile.previous_index]};
            result[shell_index][slice_index] = LeastVisiblePoint{least_visibile, visibility};
        });
    return result;
}

using ShellStartingPositions = std::vector<Vec2d>;

std::vector<ShellStartingPositions> get_shells_starting_positions(const Shells::Shells<> &shells, const Params &params)
{
    std::vector<ShellStartingPositions> result;
    for (const Shells::Shell<> &shell : shells)
    {
        std::vector<Vec2d> starting_positions{get_starting_positions(shell)};
        result.push_back(std::move(starting_positions));
    }
    return result;
}

using ShellSeamCandidates = std::vector<SeamCandidate>;

std::vector<ShellSeamCandidates> get_shells_seam_candidates(
    const Shells::Shells<> &shells, const std::vector<ShellStartingPositions> &starting_positions,
    const SeamChoiceVisibility &visibility_calculator,
    const std::vector<ShellVertexVisibility> &precalculated_visibility,
    const std::vector<ShellLeastVisiblePoints> &least_visible_points, const Params &params)
{
    std::vector<ShellSeamCandidates> result;

    result.reserve(starting_positions.size());
    std::transform(starting_positions.begin(), starting_positions.end(), std::back_inserter(result),
                   [](const ShellStartingPositions &positions) { return ShellSeamCandidates(positions.size()); });

    // One painted column per shell, shared by all of its candidates.
    const std::vector<PaintedColumn> painted_columns{get_painted_columns(shells)};

    Geometry::iterate_nested(starting_positions,
                             [&](const std::size_t shell_index, const std::size_t starting_position_index)
                             {
                                 const Shells::Shell<> &shell{shells[shell_index]};
                                 using Perimeters::Perimeter, Perimeters::AngleType;

                                 result[shell_index][starting_position_index] = get_seam_candidate(
                                     shell, starting_positions[shell_index][starting_position_index],
                                     visibility_calculator, params, precalculated_visibility[shell_index],
                                     least_visible_points[shell_index], painted_columns[shell_index]);
                             });
    return result;
}

std::vector<SeamChoice> get_shell_seam(const Shells::Shell<> &shell, std::vector<SeamCandidate> seam_candidates,
                                       const Perimeters::Perimeter::OptionalPointTree &previous_points,
                                       const Params &params)
{
    std::vector<SeamChoice> seam;
    double visibility{std::numeric_limits<double>::infinity()};

    for (std::size_t i{0}; i < seam_candidates.size(); ++i)
    {
        using Perimeters::Perimeter, Perimeters::AngleType;

        SeamCandidate seam_candidate{seam_candidates[i]};
        const Vec2d first_point{seam_candidate.choices.front().position};

        std::optional<Vec2d> closest_point;
        if (previous_points)
        {
            std::size_t closest_point_index{find_closest_point(*previous_points, first_point)};
            Vec2d point;
            point.x() = previous_points->coordinate(closest_point_index, 0);
            point.y() = previous_points->coordinate(closest_point_index, 1);
            closest_point = point;
        }

        std::optional<double> previous_distance;
        if (closest_point)
        {
            previous_distance = (*closest_point - first_point).norm();
        }
        const bool is_near_previous{closest_point && *previous_distance < params.max_detour};

        double seam_candidate_visibility{is_near_previous
                                             ? -params.continuity_modifier * (params.max_detour - *previous_distance) /
                                                   params.max_detour
                                             : 0.0};
        for (std::size_t slice_index{}; slice_index < shell.size(); ++slice_index)
        {
            seam_candidate_visibility += seam_candidate.visibilities[slice_index];
        }

        if (seam_candidate_visibility < visibility)
        {
            seam = std::move(seam_candidate.choices);
            visibility = seam_candidate_visibility;
        }
    }

    return seam;
}

std::vector<std::vector<SeamPerimeterChoice>> get_object_seams(Shells::Shells<> &&shells,
                                                               const SeamChoiceVisibility &visibility_calculator,
                                                               const Params &params)
{
    const std::vector<ShellVertexVisibility> precalculated_visibility{
        get_shells_vertex_visibility(shells, visibility_calculator)};

    const std::vector<ShellLeastVisiblePoints> least_visible_points{
        get_shells_least_visible_points(shells, precalculated_visibility)};

    const std::vector<ShellStartingPositions> starting_positions{get_shells_starting_positions(shells, params)};

    const std::vector<ShellSeamCandidates> seam_candidates{
        get_shells_seam_candidates(shells, starting_positions, visibility_calculator, precalculated_visibility,
                                   least_visible_points, params)};

    std::vector<std::vector<SeamPerimeterChoice>> layer_seams(get_layer_count(shells));

    for (std::size_t shell_index{0}; shell_index < shells.size(); ++shell_index)
    {
        Shells::Shell<> &shell{shells[shell_index]};

        if (shell.empty())
        {
            continue;
        }

        const std::size_t layer_index{shell.front().layer_index};
        tcb::span<const SeamPerimeterChoice> previous_seams{layer_index == 0 ? tcb::span<const SeamPerimeterChoice>{}
                                                                             : layer_seams[layer_index - 1]};
        std::vector<Vec2d> previous_seams_positions;
        std::transform(previous_seams.begin(), previous_seams.end(), std::back_inserter(previous_seams_positions),
                       [](const SeamPerimeterChoice &seam) { return seam.choice.position; });

        Perimeters::Perimeter::OptionalPointTree previous_seams_positions_tree;
        const Perimeters::Perimeter::IndexToCoord index_to_coord{previous_seams_positions};
        if (!previous_seams_positions.empty())
        {
            previous_seams_positions_tree = Perimeters::Perimeter::PointTree{index_to_coord,
                                                                             index_to_coord.positions.size()};
        }

        std::vector<SeamChoice> seam{
            Aligned::get_shell_seam(shell, seam_candidates[shell_index], previous_seams_positions_tree, params)};

        for (std::size_t perimeter_id{}; perimeter_id < shell.size(); ++perimeter_id)
        {
            const SeamChoice &choice{seam[perimeter_id]};
            Perimeters::Perimeter &perimeter{shell[perimeter_id].boundary};
            layer_seams[shell[perimeter_id].layer_index].emplace_back(choice, std::move(perimeter));
        }
    }
    return layer_seams;
}

std::vector<PaintedColumn> get_painted_columns(const Shells::Shells<> &shells)
{
    std::vector<const Shells::Shell<> *> pointers;
    pointers.reserve(shells.size());
    for (const Shells::Shell<> &shell : shells)
        pointers.push_back(&shell);
    // Between two strokes there is no column: the seam mode places those seams
    std::vector<Impl::PaintedLine> lines{Impl::get_painted_lines(pointers)};
    std::vector<PaintedColumn> columns;
    columns.reserve(lines.size());
    for (Impl::PaintedLine &line : lines)
        columns.push_back(std::move(line.positions));
    return columns;
}

SeamChoice choose_column_seam(const Perimeters::Perimeter &perimeter, const Vec2d &column, const double max_detour)
{
    const SeamChoice choice{Impl::seam_on_column(perimeter, column, max_detour)};
    DBG_COUNT("SEAM_PAINT_CENTERLINE");
    return choice;
}

} // namespace Luminary::Seams::Aligned
