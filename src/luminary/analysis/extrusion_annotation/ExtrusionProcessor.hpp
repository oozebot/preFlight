///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2022 - 2023 Pavel Mikuš @Godrak, Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <stdlib.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>
#include <ostream>
#include <unordered_map>
#include <utility>
#include <vector>
#include <functional>
#include <cstdlib>

#include "luminary/geometry/index/AABBTreeLines.hpp"
#include "luminary/layer/support_spots/SupportSpotsGenerator.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/geometry/diagnostics/SVG.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/toolpath/flow/Flow.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/core/Exception.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp"

namespace Luminary
{
class CurledLine;
class Linef;
} // namespace Luminary

namespace Luminary::ExtrusionProcessor
{

// The dynamic fan's grid in percent: a request between two fan bands is rounded to it. The fan's
// resolution vs G-code size knob, safe range 1 to 10.
static constexpr float OVERHANG_FAN_QUANTUM = 5.f;

// A dynamic fan decrease of one grid step or less inside a smooth path is held at the fan in force; a
// larger decrease is emitted, and an increase always is.
const constexpr float MIN_FAN_SPEED_NEGATIVE_CHANGE_TO_EMIT = OVERHANG_FAN_QUANTUM;

struct ExtendedPoint
{
    Vec2d position;
    float distance;
    float curvature;
};

struct OverhangSpeeds
{
    float print_speed;
    float fan_speed;
};

struct PropertiesEstimationConfig
{
    bool add_corners{};
    bool prev_layer_boundary_offset{};
    float flow_width;
    float max_line_length{-1.0f};
    // The curvature windows are only read by the support spots search; the overhang split
    // turns them off.
    bool compute_curvature{true};
};

template<bool SIGNED_DISTANCE, typename POINTS, typename L>
std::vector<ExtendedPoint> estimate_points_properties(const POINTS &input_points,
                                                      const AABBTreeLines::LinesDistancer<L> &unscaled_prev_layer,
                                                      const PropertiesEstimationConfig &config)
{
    bool looped = input_points.front() == input_points.back();
    std::function<size_t(size_t, size_t)> get_prev_index = [](size_t idx, size_t count)
    {
        if (idx > 0)
        {
            return idx - 1;
        }
        else
            return idx;
    };
    if (looped)
    {
        get_prev_index = [](size_t idx, size_t count)
        {
            if (idx == 0)
                idx = count;
            return --idx;
        };
    };
    std::function<size_t(size_t, size_t)> get_next_index = [](size_t idx, size_t size)
    {
        if (idx + 1 < size)
        {
            return idx + 1;
        }
        else
            return idx;
    };
    if (looped)
    {
        get_next_index = [](size_t idx, size_t count)
        {
            if (++idx == count)
                idx = 0;
            return idx;
        };
    };

    using AABBScalar = typename AABBTreeLines::LinesDistancer<L>::Scalar;
    if (input_points.empty())
        return {};
    float boundary_offset = config.prev_layer_boundary_offset ? 0.5 * config.flow_width : 0.0f;

    std::vector<ExtendedPoint> points;
    points.reserve(input_points.size() * 1.5);

    {
        ExtendedPoint start_point{unscaled(input_points.front())};
        auto [distance, nearest_line, x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
            start_point.position.cast<AABBScalar>());
        start_point.distance = distance + boundary_offset;
        points.push_back(start_point);
    }
    for (size_t i = 1; i < input_points.size(); i++)
    {
        ExtendedPoint next_point{unscaled(input_points[i])};
        auto [distance, nearest_line, x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
            next_point.position.cast<AABBScalar>());
        next_point.distance = distance + boundary_offset;

        if (((points.back().distance > boundary_offset + EPSILON) != (next_point.distance > boundary_offset + EPSILON)))
        {
            const ExtendedPoint &prev_point = points.back();
            auto intersections = unscaled_prev_layer.template intersections_with_line<true>(
                L{prev_point.position.cast<AABBScalar>(), next_point.position.cast<AABBScalar>()});
            for (const auto &intersection : intersections)
            {
                ExtendedPoint p{};
                p.position = intersection.first.template cast<double>();
                p.distance = boundary_offset;
                points.push_back(p);
            }
        }
        points.push_back(next_point);
    }

    if (config.add_corners)
    {
        std::vector<ExtendedPoint> new_points;
        new_points.reserve(points.size() * 2);
        new_points.push_back(points.front());
        for (int point_idx = 0; point_idx < int(points.size()) - 1; ++point_idx)
        {
            const ExtendedPoint &curr = points[point_idx];
            const ExtendedPoint &next = points[point_idx + 1];

            if ((curr.distance > -boundary_offset && curr.distance < boundary_offset + 2.0f) ||
                (next.distance > -boundary_offset && next.distance < boundary_offset + 2.0f))
            {
                double line_len = (next.position - curr.position).norm();
                if (line_len > 4.0f)
                {
                    double a0 = std::clamp((curr.distance + 3 * boundary_offset) / line_len, 0.0, 1.0);
                    double a1 = std::clamp(1.0f - (next.distance + 3 * boundary_offset) / line_len, 0.0, 1.0);
                    double t0 = std::min(a0, a1);
                    double t1 = std::max(a0, a1);

                    if (t0 < 1.0)
                    {
                        auto p0 = curr.position + t0 * (next.position - curr.position);
                        auto [p0_dist, p0_near_l, p0_x] =
                            unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
                                p0.cast<AABBScalar>());
                        ExtendedPoint new_p{};
                        new_p.position = p0;
                        new_p.distance = float(p0_dist + boundary_offset);
                        new_points.push_back(new_p);
                    }
                    if (t1 > 0.0)
                    {
                        auto p1 = curr.position + t1 * (next.position - curr.position);
                        auto [p1_dist, p1_near_l, p1_x] =
                            unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
                                p1.cast<AABBScalar>());
                        ExtendedPoint new_p{};
                        new_p.position = p1;
                        new_p.distance = float(p1_dist + boundary_offset);
                        new_points.push_back(new_p);
                    }
                }
            }
            new_points.push_back(next);
        }
        points = std::move(new_points);
    }

    if (config.max_line_length > 0)
    {
        std::vector<ExtendedPoint> new_points;
        new_points.reserve(points.size() * 2);
        {
            for (size_t i = 0; i + 1 < points.size(); i++)
            {
                const ExtendedPoint &curr = points[i];
                const ExtendedPoint &next = points[i + 1];
                new_points.push_back(curr);
                double len = (next.position - curr.position).squaredNorm();
                double t = sqrt((config.max_line_length * config.max_line_length) / len);
                size_t new_point_count = 1.0 / t;
                for (size_t j = 1; j < new_point_count + 1; j++)
                {
                    Vec2d pos = curr.position * (1.0 - j * t) + next.position * (j * t);
                    auto [p_dist, p_near_l, p_x] =
                        unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(pos.cast<AABBScalar>());
                    ExtendedPoint new_p{};
                    new_p.position = pos;
                    new_p.distance = float(p_dist + boundary_offset);
                    new_points.push_back(new_p);
                }
            }
            new_points.push_back(points.back());
        }
        points = std::move(new_points);
    }

    if (!config.compute_curvature)
        return points;

    float accumulated_distance = 0;
    std::vector<float> distances_for_curvature(points.size());
    for (size_t point_idx = 0; point_idx < points.size(); ++point_idx)
    {
        const ExtendedPoint &a = points[point_idx];
        const ExtendedPoint &b = points[get_prev_index(point_idx, points.size())];

        distances_for_curvature[point_idx] = (b.position - a.position).norm();
        accumulated_distance += distances_for_curvature[point_idx];
    }

    if (accumulated_distance > EPSILON)
        for (float window_size : {3.0f, 9.0f, 16.0f})
        {
            for (int point_idx = 0; point_idx < int(points.size()); ++point_idx)
            {
                ExtendedPoint &current = points[point_idx];

                Vec2d back_position = current.position;
                {
                    size_t back_point_index = point_idx;
                    float dist_backwards = 0;
                    while (dist_backwards < window_size * 0.5 &&
                           back_point_index != get_prev_index(back_point_index, points.size()))
                    {
                        float line_dist = distances_for_curvature[get_prev_index(back_point_index, points.size())];
                        if (dist_backwards + line_dist > window_size * 0.5)
                        {
                            back_position = points[back_point_index].position +
                                            (window_size * 0.5 - dist_backwards) *
                                                (points[get_prev_index(back_point_index, points.size())].position -
                                                 points[back_point_index].position)
                                                    .normalized();
                            dist_backwards += window_size * 0.5 - dist_backwards + EPSILON;
                        }
                        else
                        {
                            dist_backwards += line_dist;
                            back_point_index = get_prev_index(back_point_index, points.size());
                        }
                    }
                }

                Vec2d front_position = current.position;
                {
                    size_t front_point_index = point_idx;
                    float dist_forwards = 0;
                    while (dist_forwards < window_size * 0.5 &&
                           front_point_index != get_next_index(front_point_index, points.size()))
                    {
                        float line_dist = distances_for_curvature[front_point_index];
                        if (dist_forwards + line_dist > window_size * 0.5)
                        {
                            front_position = points[front_point_index].position +
                                             (window_size * 0.5 - dist_forwards) *
                                                 (points[get_next_index(front_point_index, points.size())].position -
                                                  points[front_point_index].position)
                                                     .normalized();
                            dist_forwards += window_size * 0.5 - dist_forwards + EPSILON;
                        }
                        else
                        {
                            dist_forwards += line_dist;
                            front_point_index = get_next_index(front_point_index, points.size());
                        }
                    }
                }

                float new_curvature = angle(current.position - back_position, front_position - current.position) /
                                      window_size;
                if (abs(current.curvature) < abs(new_curvature))
                {
                    current.curvature = new_curvature;
                }
            }
        }

    return points;
}

ExtrusionPaths calculate_and_split_overhanging_extrusions(
    const ExtrusionPath &path, const AABBTreeLines::LinesDistancer<Linef> &unscaled_prev_layer,
    const AABBTreeLines::LinesDistancer<CurledLine> &prev_layer_curled_lines);

ExtrusionEntityCollection calculate_and_split_overhanging_extrusions(
    const ExtrusionEntityCollection *ecc, const AABBTreeLines::LinesDistancer<Linef> &unscaled_prev_layer,
    const AABBTreeLines::LinesDistancer<CurledLine> &prev_layer_curled_lines);

// The speed a percentage band of the overhang speed curve is a percentage of, for a path of this wall
// kind: the external perimeter speed for an external role (the serpentine included), the perimeter
// speed for an inner one. Under auto speed, or with that wall speed at 0, it is the volumetric speed
// of the path itself (max_volumetric_flow / path_mm3_per_mm, capped by max_print_speed) when a
// volumetric flow is set, and `automatic` is true; the caller applies the volumetric cap after.
struct OverhangBandReference
{
    double speed{0.};
    bool automatic{false};
};
OverhangBandReference overhang_band_reference(const FullPrintConfig &config, const ExtrusionRole &role,
                                              double max_volumetric_flow, double max_print_speed,
                                              double path_mm3_per_mm);

// The speed and fan speed of an overhanging segment. The band set is the path's wall kind's
// (external_overhang_speed_N for an external role, overhang_speed_N for an inner one) and
// `reference_speed` is what its percentage bands are of, overhang_band_reference() after the cap. The
// fan is the dynamic fan curve's request at the more overhanging end (the larger distance past the
// previous layer, the point the splitter seeds each piece at), interpolated between the curve's points
// on the OVERHANG_FAN_QUANTUM grid; a decrease of up to MIN_FAN_SPEED_NEGATIVE_CHANGE_TO_EMIT from
// `current_fan_speed` is held. -1 marks a switch that is off.
OverhangSpeeds calculate_overhang_speed(const ExtrusionAttributes &attributes, const FullPrintConfig &config,
                                        size_t extruder_id, float reference_speed, float default_speed,
                                        const std::optional<float> &current_fan_speed);

// One point of the overhang speed curve. `overhang_percent` is how much of the wall width reaches past
// the previous layer (0 fully supported, 100 fully over air) and `speed` is in mm/s. A band at 0 is
// left out of the curve: it is `dropped`, and its speed is what its neighbours interpolate to there.
struct OverhangCurvePoint
{
    int overhang_percent;
    float speed;
    bool dropped;
};

// The overhang speed curve calculate_overhang_speed() prints a wall of this kind with, whether or not
// dynamic overhang speeds are on: the points at 0, 25, 50, 75 and 100% overhang. The 0% point is
// `anchor_speed` (the reference when the anchor is 0), the others the kind's bands
// (external_overhang_speed_N for an external wall, overhang_speed_N for an inner one), a percentage
// band of `reference_speed` (of the anchor when the reference is 0). A set with every band at 0 falls
// back to 40/55/70/85%. A band above the anchor is returned as typed; the engine prints no faster
// than the anchor.
std::vector<OverhangCurvePoint> overhang_speed_curve(const FullPrintConfig &config, bool external,
                                                     float reference_speed, float anchor_speed);

// The speed of the curve at `overhang_percent`: a point's speed exactly on a kept point or past either
// end, otherwise linear between the two neighbouring kept points, rounded to the engine's grid.
float interpolate_overhang_speed(const std::vector<OverhangCurvePoint> &points, float overhang_percent);

// One point of the dynamic fan curve, fan speed in percent.
struct OverhangFanPoint
{
    int overhang_percent;
    int fan_speed;
};

// The dynamic fan curve of an extruder at 0, 25, 50, 75 and 100% overhang, whether or not dynamic fan
// speeds are on. The 0% point carries 0, which means the layer's own fan. The engine never snaps a
// segment to a point: between two points it interpolates linearly on the OVERHANG_FAN_QUANTUM grid
// (interpolate_overhang_fan()), and under automatic cooling the cooling buffer floors every request at
// the layer's fan.
std::vector<OverhangFanPoint> overhang_fan_curve(const FullPrintConfig &config, size_t extruder_id);

// The fan the curve requests at `overhang_percent`, by the rule calculate_overhang_speed() prints with:
// a point's fan exactly on a point or past either end, otherwise linear between the two neighbouring
// points, rounded to OVERHANG_FAN_QUANTUM and kept within the two points' fans. A request that rounds
// to 0 is 0.
float interpolate_overhang_fan(const std::vector<OverhangFanPoint> &points, float overhang_percent);

} // namespace Luminary::ExtrusionProcessor
