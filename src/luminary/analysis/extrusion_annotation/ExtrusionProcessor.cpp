///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ExtrusionProcessor.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <iterator>
#include <map>
#include <optional>
#include <cstddef>
#include <vector>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/core/Exception.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/geometry/contours/Polygon.hpp"

namespace Luminary::ExtrusionProcessor
{

ExtrusionPaths calculate_and_split_overhanging_extrusions(
    const ExtrusionPath &path, const AABBTreeLines::LinesDistancer<Linef> &unscaled_prev_layer,
    const AABBTreeLines::LinesDistancer<CurledLine> &prev_layer_curled_lines)
{
    ExtrusionProcessor::PropertiesEstimationConfig config{};
    config.add_corners = true;
    config.prev_layer_boundary_offset = true;
    config.flow_width = path.width();
    config.compute_curvature = false;
    std::vector<ExtendedPoint> extended_points = estimate_points_properties<true>(path.polyline.points,
                                                                                  unscaled_prev_layer, config);

    std::vector<std::pair<float, float>> calculated_distances(extended_points.size());

    for (size_t i = 0; i < extended_points.size(); i++)
    {
        const ExtendedPoint &curr = extended_points[i];
        const ExtendedPoint &next = extended_points[i + 1 < extended_points.size() ? i + 1 : i];

        // The following code artifically increases the distance to provide slowdown for extrusions that are over curled lines
        float proximity_to_curled_lines = 0.0;
        const double dist_limit = 10.0 * path.width();
        {
            Vec2d middle = 0.5 * (curr.position + next.position);
            auto line_indices = prev_layer_curled_lines.all_lines_in_radius(Point::new_scale(middle),
                                                                            scale_(dist_limit));
            if (!line_indices.empty())
            {
                double len = (next.position - curr.position).norm();
                // Curled lines are sampled near the segment midpoint, so a long segment is slowed as a
                // whole or not at all. For segments over 8 mm the projected curled length decides whether
                // the slowdown is worth it.
                if (len > 8)
                {
                    Vec2d dir = Vec2d(next.position - curr.position) / len;
                    Vec2d right = Vec2d(-dir.y(), dir.x());

                    Polygon box_of_influence = {
                        scaled(Vec2d(curr.position + right * dist_limit)),
                        scaled(Vec2d(next.position + right * dist_limit)),
                        scaled(Vec2d(next.position - right * dist_limit)),
                        scaled(Vec2d(curr.position - right * dist_limit)),
                    };

                    double projected_lengths_sum = 0;
                    for (size_t idx : line_indices)
                    {
                        const CurledLine &line = prev_layer_curled_lines.get_line(idx);
                        Lines inside = intersection_ln({{line.a, line.b}}, {box_of_influence});
                        if (inside.empty())
                            continue;
                        double projected_length = abs(
                            dir.dot(unscaled(Vec2d((inside.back().b - inside.back().a).cast<double>()))));
                        projected_lengths_sum += projected_length;
                    }
                    if (projected_lengths_sum < 0.4 * len)
                    {
                        line_indices.clear();
                    }
                }

                for (size_t idx : line_indices)
                {
                    const CurledLine &line = prev_layer_curled_lines.get_line(idx);
                    float distance_from_curled = unscaled(line_alg::distance_to(line, Point::new_scale(middle)));
                    float proximity = (1.0 - (distance_from_curled / dist_limit)) *
                                      (1.0 - (distance_from_curled / dist_limit)) *
                                      (line.curled_height /
                                       (path.height() * 10.0f)); // max_curled_height_factor from SupportSpotGenerator
                    proximity_to_curled_lines = std::max(proximity_to_curled_lines, proximity);
                }
            }
        }
        calculated_distances[i].first = std::max(curr.distance, next.distance);
        calculated_distances[i].second = proximity_to_curled_lines;
    }

    ExtrusionPaths result;
    ExtrusionAttributes new_attrs = path.attributes();
    new_attrs.overhang_attributes = std::optional<OverhangAttributes>(
        {calculated_distances[0].first, calculated_distances[0].first, calculated_distances[0].second});
    result.emplace_back(new_attrs);
    result.back().polyline.append(Point::new_scale(extended_points[0].position));
    size_t sequence_start_index = 0;
    for (size_t i = 1; i < extended_points.size(); i++)
    {
        result.back().polyline.append(Point::new_scale(extended_points[i].position));
        result.back().overhang_attributes_mutable()->end_distance_from_prev_layer = extended_points[i].distance;

        // Moderate tolerance to reduce excessive path splitting while preserving real overhang transitions.
        // start_distance is seeded from the max-collapsed segment distance, so each sub-path runs at
        // its most-overhanging point's speed. That is fine while this tolerance is small (the per-sub-path
        // distance spread is bounded by it). If this is ever coarsened, seed start_distance from the true
        // endpoint (extended_points[sequence_start_index].distance) to match per-point interpolation.
        if (std::abs(calculated_distances[sequence_start_index].first - calculated_distances[i].first) <
                0.01 * path.attributes().width &&
            std::abs(calculated_distances[sequence_start_index].second - calculated_distances[i].second) < 0.001)
        {
            // do not start new path, the attributes are similar enough
        }
        else if (i + 1 < extended_points.size())
        { // do not start new path if this is last point!
            // start new path, parameters differ
            new_attrs.overhang_attributes->start_distance_from_prev_layer = calculated_distances[i].first;
            new_attrs.overhang_attributes->end_distance_from_prev_layer = calculated_distances[i].first;
            new_attrs.overhang_attributes->proximity_to_curled_lines = calculated_distances[i].second;
            sequence_start_index = i;
            result.emplace_back(new_attrs);
            result.back().polyline.append(Point::new_scale(extended_points[i].position));
        }
    }

    return result;
};

ExtrusionEntityCollection calculate_and_split_overhanging_extrusions(
    const ExtrusionEntityCollection *ecc, const AABBTreeLines::LinesDistancer<Linef> &unscaled_prev_layer,
    const AABBTreeLines::LinesDistancer<CurledLine> &prev_layer_curled_lines)
{
    ExtrusionEntityCollection result{};
    result.no_sort = ecc->no_sort;
    for (const auto *e : ecc->entities)
    {
        if (auto *col = dynamic_cast<const ExtrusionEntityCollection *>(e))
        {
            result.append(
                calculate_and_split_overhanging_extrusions(col, unscaled_prev_layer, prev_layer_curled_lines));
        }
        else if (auto *loop = dynamic_cast<const ExtrusionLoop *>(e))
        {
            ExtrusionLoop new_loop = *loop;
            new_loop.paths.clear();

            ExtrusionPaths paths{loop->paths};
            if (!paths.empty())
            {
                ExtrusionPath &first_path{paths.front()};
                ExtrusionPath &last_path{paths.back()};

                if (first_path.attributes() == last_path.attributes())
                {
                    if (first_path.polyline.size() > 1 && last_path.polyline.size() > 2)
                    {
                        const Line start{first_path.polyline.front(), *std::next(first_path.polyline.begin())};
                        const Line end{last_path.polyline.back(), *std::next(last_path.polyline.rbegin())};

                        if (std::abs(start.direction() - end.direction()) < 1e-5)
                        {
                            first_path.polyline.points.front() = *std::next(last_path.polyline.points.rbegin());
                            last_path.polyline.points.pop_back();
                        }
                    }
                }
            }

            for (const ExtrusionPath &p : paths)
            {
                auto resulting_paths = calculate_and_split_overhanging_extrusions(p, unscaled_prev_layer,
                                                                                  prev_layer_curled_lines);
                new_loop.paths.insert(new_loop.paths.end(), resulting_paths.begin(), resulting_paths.end());
            }
            result.append(new_loop);
        }
        else if (auto *mp = dynamic_cast<const ExtrusionMultiPath *>(e))
        {
            ExtrusionMultiPath new_mp = *mp;
            new_mp.paths.clear();
            for (const ExtrusionPath &p : mp->paths)
            {
                auto paths = calculate_and_split_overhanging_extrusions(p, unscaled_prev_layer,
                                                                        prev_layer_curled_lines);
                new_mp.paths.insert(new_mp.paths.end(), paths.begin(), paths.end());
            }
            result.append(new_mp);
        }
        else if (auto *op = dynamic_cast<const ExtrusionPathOriented *>(e))
        {
            auto paths = calculate_and_split_overhanging_extrusions(*op, unscaled_prev_layer, prev_layer_curled_lines);
            for (const ExtrusionPath &p : paths)
            {
                result.append(ExtrusionPathOriented(p.polyline, p.attributes()));
            }
        }
        else if (auto *p = dynamic_cast<const ExtrusionPath *>(e))
        {
            auto paths = calculate_and_split_overhanging_extrusions(*p, unscaled_prev_layer, prev_layer_curled_lines);
            result.append(paths);
        }
        else
        {
            throw Luminary::InvalidArgument("Unknown extrusion entity type");
        }
    }
    return result;
};

OverhangBandReference overhang_band_reference(const FullPrintConfig &config, const ExtrusionRole &role,
                                              double max_volumetric_flow, double max_print_speed,
                                              double path_mm3_per_mm)
{
    OverhangBandReference reference;
    reference.speed = config.get_abs_value(role.is_external() ? "external_perimeter_speed" : "perimeter_speed");
    reference.automatic = config.auto_speed.value || reference.speed == 0;
    if (reference.automatic && max_volumetric_flow > 0)
        reference.speed = std::min(max_volumetric_flow / path_mm3_per_mm, max_print_speed);
    return reference;
}

// A band table read at `key`: a key on a configured band, or past either end of the bands, gets that
// band's value exactly. A key between two bands is interpolated linearly and rounded to the `quantum`
// grid so consecutive segments on a gentle gradient collapse to one value (fewer F or M106 changes,
// smaller G-code); the rounded value is kept within the two bands' values and stays within half a grid
// step of the true curve. With `keep_positive` a positive value that rounds to 0 keeps its unrounded
// value. The keys are distances in the engine and overhang percents on the settings surfaces.
static constexpr float OVERHANG_SPEED_QUANTUM = 2.f; // mm/s; quality vs G-code-size knob, safe range 1-5
static float interpolate_speed(const std::map<float, float> &values, float key, float quantum, bool keep_positive)
{
    assert(!values.empty()); // always holds: the fully supported anchor is never dropped
    auto upper = values.lower_bound(key);
    if (upper == values.end())
    {
        return values.rbegin()->second; // beyond full overhang: the most-overhang band's speed
    }
    if (upper == values.begin() || upper->first == key)
    {
        return upper->second; // fully supported, or exactly on a band: that band's speed
    }
    auto lower = std::prev(upper);
    const float span = upper->first - lower->first;
    const float t = (span > 0.f) ? (key - lower->first) / span : 1.f;
    const float speed = (1.f - t) * lower->second + t * upper->second;
    const float slower = std::min(lower->second, upper->second);
    const float faster = std::max(lower->second, upper->second);
    const float rounded = std::round(speed / quantum) * quantum;
    const float bounded = std::clamp(rounded, slower, faster);
    // A print speed never rounds down to 0 (that would emit an F0 move): it keeps the unrounded speed.
    return (keep_positive && speed > 0.f && bounded <= 0.f) ? speed : bounded;
}

// Print speed: the band table on the 2 mm/s grid, never rounded to 0
static float interpolate_print_speed(const std::map<float, float> &values, float key)
{
    return interpolate_speed(values, key, OVERHANG_SPEED_QUANTUM, true);
}

// Fan speed: the band table on the fan's grid. A request that rounds to 0 is 0, the layer's own fan.
static float interpolate_fan(const std::map<float, float> &values, float key)
{
    return interpolate_speed(values, key, OVERHANG_FAN_QUANTUM, false);
}

// True when `key` lies strictly between two keys of the table: not on a key and not past either end
static bool key_between_bands(const std::map<float, float> &values, float key)
{
    const auto upper = values.lower_bound(key);
    return upper != values.end() && upper != values.begin() && upper->first != key;
}

// Distance past the previous layer of a curve point on a wall of this width
static float overhang_point_distance(float width, int overhang_percent)
{
    return width * (1.f - (float(100 - overhang_percent) / 100.f));
}

// The distance table of the overhang speed curve. Built from full overhang to the anchor, so on a
// collapsed width the anchor is the key that stays. With dynamic overhang speeds off the result's
// print speed is discarded.
static std::map<float, float> calc_print_speed_sections(const ExtrusionAttributes &attributes,
                                                        const FullPrintConfig &config, const float reference_speed,
                                                        const float default_speed)
{
    const std::vector<OverhangCurvePoint> points = overhang_speed_curve(config, attributes.role.is_external(),
                                                                        reference_speed, default_speed);
    std::map<float, float> speed_sections;
    for (auto point = points.rbegin(); point != points.rend(); ++point)
    {
        if (!point->dropped)
            speed_sections[overhang_point_distance(attributes.width, point->overhang_percent)] = point->speed;
    }
    return speed_sections;
}

// The distance table of the dynamic fan curve, built in the same order. With dynamic fan speeds off
// the result's fan speed is discarded.
static std::map<float, float> calc_fan_speed_sections(const ExtrusionAttributes &attributes,
                                                      const FullPrintConfig &config, const size_t extruder_id)
{
    const std::vector<OverhangFanPoint> points = overhang_fan_curve(config, extruder_id);
    std::map<float, float> fan_speed_sections;
    for (auto point = points.rbegin(); point != points.rend(); ++point)
        fan_speed_sections[overhang_point_distance(attributes.width, point->overhang_percent)] = float(
            point->fan_speed);
    return fan_speed_sections;
}

OverhangSpeeds calculate_overhang_speed(const ExtrusionAttributes &attributes, const FullPrintConfig &config,
                                        const size_t extruder_id, const float reference_speed,
                                        const float default_speed, const std::optional<float> &current_fan_speed)
{
    assert(attributes.overhang_attributes.has_value());

    // Print speed and fan speed are both read from their distance tables by interpolate_speed(): the
    // speed on the 2 mm/s grid, the fan on the OVERHANG_FAN_QUANTUM grid. Between two bands the fan is
    // interpolated, never snapped to a band. Use the results as they are, do not apply further
    // arithmetic.
    const float start_distance = attributes.overhang_attributes->start_distance_from_prev_layer;
    const float end_distance = attributes.overhang_attributes->end_distance_from_prev_layer;

    const std::map<float, float> speed_sections = calc_print_speed_sections(attributes, config, reference_speed,
                                                                            default_speed);
    const std::map<float, float> fan_speed_sections = calc_fan_speed_sections(attributes, config, extruder_id);

    const float extrusion_speed = std::min(interpolate_print_speed(speed_sections, start_distance),
                                           interpolate_print_speed(speed_sections, end_distance));
    const float curled_base_speed = interpolate_print_speed(
        speed_sections, attributes.width * attributes.overhang_attributes->proximity_to_curled_lines);

    // The fan is the request at the more overhanging end: the splitter seeds each piece at its most
    // overhanging point, so the end with the larger distance past the previous layer decides
    const float deciding_distance = std::max(start_distance, end_distance);
    const float fan_speed = interpolate_fan(fan_speed_sections, deciding_distance);

    OverhangSpeeds overhang_speeds = {std::min(curled_base_speed, extrusion_speed), fan_speed};
    if (!config.enable_dynamic_overhang_speeds)
    {
        overhang_speeds.print_speed = -1;
    }

    if (!config.enable_dynamic_fan_speeds.get_at(extruder_id))
    {
        overhang_speeds.fan_speed = -1;
    }
    else
    {
        // The deciding end lies between two bands of the fan curve
        if (key_between_bands(fan_speed_sections, deciding_distance))
            DBG_COUNT("OVERHANG_FAN_INTERPOLATED");
        // The more overhanging end requests more fan than the other end
        if (fan_speed > interpolate_fan(fan_speed_sections, std::min(start_distance, end_distance)))
            DBG_COUNT("OVERHANG_FAN_END_DIFFERS");

        if (current_fan_speed.has_value() && (fan_speed < *current_fan_speed) &&
            (*current_fan_speed - fan_speed) <= MIN_FAN_SPEED_NEGATIVE_CHANGE_TO_EMIT)
        {
            // An increase is always emitted; a decrease only when it exceeds the minimum change.
            overhang_speeds.fan_speed = *current_fan_speed;
        }
    }

    return overhang_speeds;
}

std::vector<OverhangCurvePoint> overhang_speed_curve(const FullPrintConfig &config, bool external,
                                                     float reference_speed, float anchor_speed)
{
    const float speed_base = reference_speed > 0 ? reference_speed : anchor_speed;

    // An external wall (the serpentine included) follows the external bands, an inner wall the inner
    // bands; listed from a quarter to full overhang
    std::array<ConfigOptionFloatOrPercent, 4> bands{
        external ? config.external_overhang_speed_3 : config.overhang_speed_3,
        external ? config.external_overhang_speed_2 : config.overhang_speed_2,
        external ? config.external_overhang_speed_1 : config.overhang_speed_1,
        external ? config.external_overhang_speed_0 : config.overhang_speed_0};

    // Every band of the wall's set left at 0: treat the set as unconfigured and fall back to the
    // default bands (percent of the reference speed) instead of applying no slowdown at all. The
    // values are the bands' defaults.
    if (std::all_of(bands.begin(), bands.end(), [speed_base](const ConfigOptionFloatOrPercent &band)
                    { return band.get_abs_value(speed_base) < EPSILON; }))
    {
        bands = {ConfigOptionFloatOrPercent{85, true}, ConfigOptionFloatOrPercent{70, true},
                 ConfigOptionFloatOrPercent{55, true}, ConfigOptionFloatOrPercent{40, true}};
    }

    // The fully supported anchor is always kept so the table is never empty
    std::vector<OverhangCurvePoint> points;
    points.reserve(5);
    points.push_back({0, (anchor_speed < EPSILON) ? speed_base : anchor_speed, false});
    for (size_t i = 0; i < bands.size(); ++i)
    {
        const float speed = float(bands[i].get_abs_value(speed_base));
        // Drop an individual zero band so interpolation bridges from the configured neighbours rather
        // than substituting the base speed (which would make worse overhangs print faster).
        points.push_back({int(25 * (i + 1)), speed, speed < EPSILON});
    }
    for (OverhangCurvePoint &point : points)
    {
        if (point.dropped)
            point.speed = interpolate_overhang_speed(points, float(point.overhang_percent));
    }
    return points;
}

float interpolate_overhang_speed(const std::vector<OverhangCurvePoint> &points, float overhang_percent)
{
    std::map<float, float> kept;
    for (const OverhangCurvePoint &point : points)
    {
        if (!point.dropped)
            kept[float(point.overhang_percent)] = point.speed;
    }
    return kept.empty() ? 0.f : interpolate_print_speed(kept, overhang_percent);
}

float interpolate_overhang_fan(const std::vector<OverhangFanPoint> &points, float overhang_percent)
{
    std::map<float, float> table;
    for (const OverhangFanPoint &point : points)
        table[float(point.overhang_percent)] = float(point.fan_speed);
    return table.empty() ? 0.f : interpolate_fan(table, overhang_percent);
}

std::vector<OverhangFanPoint> overhang_fan_curve(const FullPrintConfig &config, size_t extruder_id)
{
    return {{0, 0},
            {25, config.overhang_fan_speed_3.get_at(extruder_id)},
            {50, config.overhang_fan_speed_2.get_at(extruder_id)},
            {75, config.overhang_fan_speed_1.get_at(extruder_id)},
            {100, config.overhang_fan_speed_0.get_at(extruder_id)}};
}

} // namespace Luminary::ExtrusionProcessor
