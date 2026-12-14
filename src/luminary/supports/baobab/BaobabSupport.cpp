///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "BaobabSupport.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "luminary/supports/tree/TreeSupportCommon.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/contours/Polyline.hpp"

namespace Luminary
{

namespace
{
#ifdef PREFLIGHT_TEST_HOOKS
// A knob's override from the environment, else the default. Zero is a valid value and disables the
// knob; only a negative or unparseable value falls back.
double env_knob(const char *name, double fallback)
{
    const char *raw = std::getenv(name);
    if (raw == nullptr)
        return fallback;
    const double parsed = std::atof(raw);
    return parsed >= 0. ? parsed : fallback;
}
#endif
} // namespace

// A knob's value: in a build with the test hooks, its environment override when set; otherwise the
// default, the variable's name compiled out with the rest
#ifdef PREFLIGHT_TEST_HOOKS
#define BAOBAB_KNOB(name, fallback) env_knob(name, fallback)
#else
#define BAOBAB_KNOB(name, fallback) static_cast<double>(fallback)
#endif

bool is_baobab_object(const PrintObject &print_object)
{
    // True when the pass being run is a Baobab pass. A purely Baobab-painted object is
    // Baobab in every pass regardless of the style dropdown. A multi-type object gets one
    // engine pass per painted type, and the dispatcher pins the style to the pass it is
    // running - so on those objects the style is the disambiguator: the shared tree and
    // toolpath code serves organic work under smsOrganic and baobab work under smsBaobab.
    if (print_object.config().support_material_style.value == smsBaobab)
        return true;
    return print_object.has_baobab_enforcers() && !print_object.has_snug_enforcers() &&
           !print_object.has_grid_enforcers() && !print_object.has_organic_enforcers();
}

double baobab_taper_angle_deg()
{
    static const double value = BAOBAB_KNOB("PREFLIGHT_BAOBAB_TAPER_DEG", Baobab::taper_angle_deg);
    return value;
}

coord_t baobab_max_growth_per_layer(coord_t support_line_width)
{
    return support_line_width / 2;
}

double baobab_taper_angle_rad(const FFFTreeSupport::TreeSupportMeshGroupSettings &settings)
{
    const double requested_deg = baobab_taper_angle_deg();
    const double requested = requested_deg > 0. ? requested_deg * M_PI / 180.
                                                : settings.support_baobab_max_canopy_angle;
    const double bead_limit = std::atan2(double(baobab_max_growth_per_layer(settings.support_line_width)),
                                         double(settings.layer_height));
    return std::min(requested, bead_limit);
}

Polygon baobab_disk(const Point &center, coord_t radius)
{
    if (radius <= 0)
        return {};
    // Chord tolerance fixes the vertex count, so a disk is as round as it needs to be and no rounder.
    const double tolerance = scaled<double>(0.02);
    const double ratio = std::clamp(1. - tolerance / double(radius), -1., 1.);
    const auto segments = std::clamp<size_t>(size_t(std::ceil(M_PI / std::acos(ratio))), 16, 128);
    Polygon out;
    out.points.reserve(segments);
    for (size_t i = 0; i < segments; ++i)
    {
        const double angle = 2. * M_PI * double(i) / double(segments);
        out.points.emplace_back(
            center + Point(coord_t(double(radius) * std::cos(angle)), coord_t(double(radius) * std::sin(angle))));
    }
    return out;
}

Polylines baobab_lines_one_track(Polylines lines, coord_t clearance, double min_length, double min_piece,
                                 size_t &dropped, size_t &trimmed)
{
    if (lines.size() < 2)
        return lines;
    // The longest first; lines of one length keep the order they came in.
    std::stable_sort(lines.begin(), lines.end(),
                     [](const Polyline &a, const Polyline &b) { return a.length() > b.length(); });
    // Round joins and ends, so the clearance holds from every point of a kept line. For a round offset the
    // fourth argument is its arc tolerance.
    const double arc_tolerance = double(scaled<coord_t>(0.001));
    Polylines kept;
    Polygons taken;
    // Per line: how many pieces of it are drawn, and their length.
    std::vector<size_t> pieces_drawn(lines.size(), 0);
    std::vector<double> length_drawn(lines.size(), 0.);
    const auto take = [&](Polylines &&pieces, size_t idx)
    {
        if (pieces.empty())
            return;
        pieces_drawn[idx] += pieces.size();
        for (const Polyline &piece : pieces)
            length_drawn[idx] += piece.length();
        append(taken, offset(pieces, float(clearance), JoinType::Round, arc_tolerance, EndType::Round));
        append(kept, std::move(pieces));
    };
    // The lines: the longest whole, then of each next longest the pieces clear of everything taken that are
    // at least `min_length` long.
    for (size_t idx = 0; idx < lines.size(); ++idx)
    {
        Polylines pieces;
        if (idx == 0)
            pieces.emplace_back(lines[idx]);
        else
            for (Polyline &piece : diff_pl(lines[idx], taken))
                if (piece.length() >= min_length)
                    pieces.emplace_back(std::move(piece));
        take(std::move(pieces), idx);
    }
    // Then what is left of each line clear of everything drawn, in pieces of at least `min_piece`. The
    // stretch of the line is cut off the loop, so nothing else prints there.
    for (size_t idx = 1; idx < lines.size(); ++idx)
    {
        Polylines pieces;
        for (Polyline &piece : diff_pl(lines[idx], taken))
            if (piece.length() >= min_piece)
                pieces.emplace_back(std::move(piece));
        take(std::move(pieces), idx);
    }
    // A line is cut back when it comes back in pieces or loses more than a micron.
    for (size_t idx = 1; idx < lines.size(); ++idx)
        if (pieces_drawn[idx] == 0)
            ++dropped;
        else if (pieces_drawn[idx] > 1 || length_drawn[idx] < lines[idx].length() - arc_tolerance)
            ++trimmed;
    return kept;
}

BaobabWallPaths baobab_wall_paths(const Polygons &outer, int wall, coord_t width, coord_t spacing)
{
    BaobabWallPaths out;
    const auto inset = float(0.5 * double(width) + double(wall) * double(spacing));
    out.loops = offset(outer, -inset);
    if (wall == 0 || out.loops.empty())
        return out;

    const auto half_spacing = float(0.5 * double(spacing));
    const auto tolerance = float(scaled<coord_t>(0.001));
    const double min_line = Baobab::wall_line_min_widths * double(width);
    const double min_piece = Baobab::wall_piece_min_widths * double(width);

    // Where the loop's two sides are at least one spacing apart.
    const Polygons room = opening(out.loops, half_spacing);
    const Polygons room_edge = room.empty() ? Polygons() : offset(room, tolerance);
    const Polygons room_reach = room.empty() ? Polygons() : offset(room, half_spacing);

    Polygons cut;
    for (const ExPolygon &stretch : diff_ex(out.loops, room_edge))
    {
        // A stretch shorter than the shortest loop cannot hold a line.
        if (stretch.contour.length() < 2. * min_line)
            continue;
        // The centre line, taken on the stretch grown to one spacing wide so a stretch of any width is
        // a sound body. It runs half a spacing past a free end of the stretch.
        Polylines axis;
        for (const ExPolygon &body : offset_ex(stretch, half_spacing))
            body.medial_axis(double(SCALED_EPSILON), 3. * double(spacing), &axis);
        if (axis.empty())
        {
            ++out.axis_empty;
            continue;
        }
        // A line ends half a spacing from the loop it meets.
        if (!room_reach.empty())
            axis = diff_pl(axis, room_reach);
        Polylines lines;
        for (Polyline &line : axis)
            if (line.length() >= min_line)
                lines.emplace_back(std::move(line));
        // No line: a corner of the loop, which stays. A stretch that does not branch gives a line before
        // its contour reaches twice (the minimum plus two spacings); one half a spacing past that is counted.
        if (lines.empty())
        {
            if (stretch.contour.length() >= 2. * (min_line + 2.5 * double(spacing)))
                ++out.no_line;
            continue;
        }
        ++out.cut;
        out.lines_short += axis.size() - lines.size();
        append(out.lines, std::move(lines));
        append(cut, offset(stretch, tolerance));
    }
    if (cut.empty())
        return out;

    out.changed = true;
    out.loops = diff(out.loops, cut);
    // Where a centre line came back in pieces that cross or run side by side, one of them is drawn, and of
    // the others what lies clear of it.
    out.lines = baobab_lines_one_track(std::move(out.lines), spacing, min_line, min_piece, out.lines_shared,
                                       out.lines_trimmed);
    // A fixed direction and order: each line starts at its lower end (x, then y), lines sorted by start.
    const auto before = [](const Point &a, const Point &b)
    {
        return a.x() != b.x() ? a.x() < b.x() : a.y() < b.y();
    };
    for (Polyline &line : out.lines)
        if (before(line.points.back(), line.points.front()))
            line.reverse();
    std::sort(out.lines.begin(), out.lines.end(),
              [&before](const Polyline &a, const Polyline &b) { return before(a.points.front(), b.points.front()); });
    return out;
}

void baobab_apply_tree_settings(FFFTreeSupport::TreeSupportMeshGroupSettings &settings, const PrintObjectConfig &config)
{
    // Baobab has its own settings group: every routing value comes from the support_baobab_*
    // options, so the Organic options cannot retune a baobab object. In a build with the test hooks,
    // environment variables override four of them without a rebuild (BAOBAB_KNOB). Only baobab objects
    // route through this function, so stock organic is untouched.
    settings.support_tree_angle = std::clamp<double>(config.support_baobab_angle * M_PI / 180., 0.,
                                                     0.5 * M_PI - EPSILON);
    settings.support_tree_angle_slow = std::clamp<double>(config.support_baobab_angle_slow * M_PI / 180., 0.,
                                                          settings.support_tree_angle - EPSILON);
    settings.support_tree_branch_diameter = scaled<coord_t>(
        BAOBAB_KNOB("PREFLIGHT_BAOBAB_TRUNK_MM", config.support_baobab_trunk_diameter));
    settings.support_tree_branch_diameter_angle = std::clamp<double>(config.support_baobab_trunk_diameter_angle * M_PI /
                                                                         180.,
                                                                     0., 0.5 * M_PI - EPSILON);
    settings.support_tree_branch_distance = scaled<coord_t>(
        BAOBAB_KNOB("PREFLIGHT_BAOBAB_GATHER_MM", config.support_baobab_trunk_distance));
    settings.support_baobab_trunk_consolidation = scaled<coord_t>(
        BAOBAB_KNOB("PREFLIGHT_BAOBAB_BRIDGE_MM", config.support_baobab_trunk_consolidation));
    // Branch density has no baobab meaning (tips are seeded by the trunk distance), but it
    // feeds the along-a-line sampling distance, which stays at its stock value: pin it so the
    // Organic option cannot retune it.
    settings.support_tree_top_rate = 15.;
    // Tips are never printed - every interface tip becomes a canopy and the hemisphere is only
    // the rejection fallback - so the tip diameter is derived, not asked: two beads wide,
    // never wider than the trunk.
    settings.support_tree_tip_diameter = std::min(coord_t(2 * settings.support_line_width),
                                                  settings.support_tree_branch_diameter);
    settings.support_tree_min_opening = scaled<coord_t>(std::max(0., config.support_baobab_min_opening.value));
    settings.support_baobab_plant_on_model = config.support_baobab_plant_on_model.value;
#ifdef PREFLIGHT_TEST_HOOKS
    // Its override from the environment, in a build with the test hooks
    if (const char *plant_env = std::getenv("PREFLIGHT_BAOBAB_PLANT"); plant_env != nullptr)
        settings.support_baobab_plant_on_model = std::atoi(plant_env) != 0;
#endif
    // Planting is baobab's own permission to touch the model; buildplate-only stays an
    // auto-supports option and has no say here. support_rests_on_model derives from this
    // field downstream, so overwriting it is the whole decoupling.
    settings.support_material_buildplate_only = !settings.support_baobab_plant_on_model;
}

} // namespace Luminary
