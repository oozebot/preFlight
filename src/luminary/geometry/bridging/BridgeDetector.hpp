///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Pavel Mikuš @Godrak, Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2014 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2015 Maksim Derbasov @ntfshard
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
///|/ Provisional module: bridging belongs with fill by subject, and sits in geometry because its includers precede fill.
///|/
#pragma once

#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/geometry/moments/PrincipalComponents2D.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"

namespace Luminary
{

//return ideal bridge direction and unsupported bridge endpoints distance.
inline std::tuple<Vec2d, double> detect_bridging_direction(const Lines &floating_edges, const Polygons &overhang_area)
{
    if (floating_edges.empty())
    {
        // consider this area anchored from all sides, pick bridging direction that will likely yield shortest bridges
        auto [pc1, pc2] = compute_principal_components(overhang_area);
        if (pc2 == Vec2f::Zero())
        { // overhang may be smaller than resolution. In this case, any direction is ok
            return {Vec2d{1.0, 0.0}, 0.0};
        }
        else
        {
            return {pc2.normalized().cast<double>(), 0.0};
        }
    }

    // Overhang is not fully surrounded by anchors, in that case, find such direction that will minimize the number of bridge ends/180turns in the air
    std::unordered_map<double, Vec2d> directions{};
    for (const Line &l : floating_edges)
    {
        Vec2d normal = l.normal().cast<double>().normalized();
        double quantized_angle = std::ceil(std::atan2(normal.y(), normal.x()) * 1000.0);
        directions.emplace(quantized_angle, normal);
    }
    std::vector<std::pair<Vec2d, double>> direction_costs{};
    // it is acutally cost of a perpendicular bridge direction - we find the minimal cost and then return the perpendicular dir
    for (const auto &d : directions)
    {
        direction_costs.emplace_back(d.second, 0.0);
    }

    for (const Line &l : floating_edges)
    {
        Vec2d line = (l.b - l.a).cast<double>();
        for (auto &dir_cost : direction_costs)
        {
            // the dot product already contains the length of the line. dir_cost.first is normalized.
            dir_cost.second += std::abs(line.dot(dir_cost.first));
        }
    }

    Vec2d result_dir = Vec2d::Ones();
    double min_cost = std::numeric_limits<double>::max();
    for (const auto &cost : direction_costs)
    {
        if (cost.second < min_cost)
        {
            // now flip the orientation back and return the direction of the bridge extrusions
            result_dir = Vec2d{cost.first.y(), -cost.first.x()};
            min_cost = cost.second;
        }
    }

    return {result_dir, min_cost};
};

struct BridgeSpanScore
{
    double longest = 0.; // scaled
    double mean = 0.;    // scaled, weighted by area
};
// Runs over `air` of the straight lines along the unit vector `dir`.
inline BridgeSpanScore bridge_span_score(const ExPolygons &air, const Vec2d &dir)
{
    // In the frame of the lines (u along them, v across them) the vertex offsets v cut the plane into strips. Inside a
    // strip a line crosses the same edges at every offset, so a run's length is linear in the offset: the runs are
    // read at one third and two thirds of the strip and extended to both ends of it.
    struct Turned
    {
        double u, v;
    };
    struct Edge
    {
        double ua, va, ub, vb, lo, hi;
    };
    const double c = dir.x();
    const double s = dir.y();
    std::vector<Edge> edges;
    std::vector<double> offsets;
    std::vector<Turned> ring;
    for (const ExPolygon &expolygon : air)
        for (size_t icontour = 0; icontour < expolygon.num_contours(); ++icontour)
        {
            // Each vertex is turned once, so the strips and both edges at a vertex read one offset.
            ring.clear();
            for (const Point &p : expolygon.contour_or_hole(icontour).points)
                ring.push_back({double(p.x()) * c + double(p.y()) * s, -double(p.x()) * s + double(p.y()) * c});
            for (size_t i = 0; i < ring.size(); ++i)
            {
                const Turned &a = ring[i];
                const Turned &b = ring[(i + 1) % ring.size()];
                offsets.push_back(a.v);
                if (a.v != b.v)
                    edges.push_back({a.u, a.v, b.u, b.v, std::min(a.v, b.v), std::max(a.v, b.v)});
            }
        }
    std::sort(offsets.begin(), offsets.end());
    std::sort(edges.begin(), edges.end(), [](const Edge &l, const Edge &r) { return l.lo < r.lo; });

    BridgeSpanScore out;
    double area = 0.;
    double squares = 0.;
    // Edges sorted by their lower offset enter the active list once and leave it once.
    std::vector<size_t> active;
    std::vector<double> at1;
    std::vector<double> at2;
    size_t next = 0;
    for (size_t i = 0; i + 1 < offsets.size(); ++i)
    {
        const double a = offsets[i];
        const double b = offsets[i + 1];
        // Offsets under one scaled unit apart are the same offset.
        if (b - a < 1.)
            continue;
        const double v1 = a + (b - a) / 3.;
        const double v2 = a + 2. * (b - a) / 3.;
        // A line at offset v crosses an edge when lo <= v < hi.
        while (next < edges.size() && edges[next].lo <= v1)
            active.push_back(next++);
        active.erase(std::remove_if(active.begin(), active.end(), [&edges, v1](size_t e) { return edges[e].hi <= v1; }),
                     active.end());
        at1.clear();
        at2.clear();
        for (size_t e : active)
        {
            const Edge &edge = edges[e];
            const double du = (edge.ub - edge.ua) / (edge.vb - edge.va);
            at1.push_back(edge.ua + (v1 - edge.va) * du);
            at2.push_back(edge.ua + (v2 - edge.va) * du);
        }
        std::sort(at1.begin(), at1.end());
        std::sort(at2.begin(), at2.end());
        // Crossings sorted along the line pair up into runs over the air.
        for (size_t j = 0; j + 1 < at1.size(); j += 2)
        {
            const double c1 = at1[j + 1] - at1[j];
            const double c2 = at2[j + 1] - at2[j];
            // The run at both ends of the strip.
            const double ca = 2. * c1 - c2;
            const double cb = 2. * c2 - c1;
            out.longest = std::max(out.longest, std::max(ca, cb));
            area += 0.5 * (ca + cb) * (b - a);
            squares += (ca * ca + ca * cb + cb * cb) / 3. * (b - a);
        }
    }
    out.mean = area > 0. ? squares / area : 0.;
    return out;
}

// Directions a ring bridge tries: 0, 5, ... 175 degrees.
inline constexpr int ring_bridge_candidates = 36;
struct RingBridgeDirection
{
    int candidate = -2; // 0 to 35: that multiple of 5 degrees; -1: the principal direction kept; -2: no air
    double angle = 0.;  // the value for Surface::bridge_angle
    BridgeSpanScore score;
    double principal_angle = 0.;
    BridgeSpanScore principal_score;
};
// `air`: the part of the bridge with nothing under it. `bridge`: the bridge's polygons, for its principal
// direction; empty for the 36 directions alone.
inline RingBridgeDirection ring_bridge_direction(const ExPolygons &air, const Polygons &bridge)
{
    // Runs compare in tenths of a millimetre (1e5 scaled units).
    const auto tenths = [](double run)
    {
        return std::llround(run / 1e5);
    };
    RingBridgeDirection out;
    // The candidate whose longest run is shortest; a tie goes to the shorter mean run, then to the lower angle.
    long long best_longest = 0;
    long long best_mean = 0;
    for (int k = 0; k < ring_bridge_candidates; ++k)
    {
        const double theta = M_PI * double(k) / double(ring_bridge_candidates);
        const BridgeSpanScore score = bridge_span_score(air, Vec2d(std::cos(theta), std::sin(theta)));
        const long long longest = tenths(score.longest);
        const long long mean = tenths(score.mean);
        if (out.candidate < 0 || longest < best_longest || (longest == best_longest && mean < best_mean))
        {
            out.candidate = k;
            out.score = score;
            best_longest = longest;
            best_mean = mean;
        }
    }
    // The principal direction and its angle as a bridge with no floating edge stores them.
    if (!bridge.empty())
    {
        const Vec2d dir = std::get<0>(detect_bridging_direction(Lines{}, bridge));
        out.principal_angle = M_PI + std::atan2(dir.y(), dir.x());
    }
    if (out.score.longest <= 0.)
    {
        // Nothing under the bridge is air.
        out.candidate = -2;
        out.angle = out.principal_angle;
        return out;
    }
    // No trigonometric function, so 0 and 90 degrees store the very values the principal components give for X and Y.
    out.angle = M_PI * (1. + out.candidate / double(ring_bridge_candidates));
    if (!bridge.empty())
    {
        // The principal direction is kept unless a candidate's longest run is shorter by a tenth or more.
        out.principal_score = bridge_span_score(air, Vec2d(std::cos(out.principal_angle - M_PI),
                                                           std::sin(out.principal_angle - M_PI)));
        if (out.principal_score.longest > 0. && tenths(out.principal_score.longest) <= best_longest)
        {
            out.candidate = -1;
            out.angle = out.principal_angle;
            out.score = out.principal_score;
        }
    }
    return out;
}

struct AnchoredBridgeDirection
{
    double angle = 0.;
    bool ring = false; // the bridge has a hole and air under it
    RingBridgeDirection detail;
};
// Direction of a bottom bridge none of whose boundary lies over air. `lower_slices`: the layer below.
inline AnchoredBridgeDirection anchored_bridge_direction(const ExPolygon &bridge, const Polygons &lower_slices)
{
    AnchoredBridgeDirection out;
    const Polygons polygons = to_polygons(bridge);
    if (bridge.holes.empty())
    {
        const Vec2d dir = std::get<0>(detect_bridging_direction(Lines{}, polygons));
        out.angle = M_PI + std::atan2(dir.y(), dir.x());
        return out;
    }
    out.detail = ring_bridge_direction(diff_ex(ExPolygons{bridge}, lower_slices), polygons);
    out.ring = out.detail.candidate != -2;
    // One of the 36 directions stores its angle; a kept principal direction, or no air, stores the principal angle.
    out.angle = out.detail.candidate >= 0 ? out.detail.angle : out.detail.principal_angle;
    return out;
}

//return ideal bridge direction and unsupported bridge endpoints distance.
inline std::tuple<Vec2d, double> detect_bridging_direction(const Polygons &to_cover, const Polygons &anchors_area)
{
    Polygons overhang_area = diff(to_cover, anchors_area);
    Lines floating_edges = to_lines(diff_pl(to_polylines(overhang_area), expand(anchors_area, float(SCALED_EPSILON))));
    return detect_bridging_direction(floating_edges, overhang_area);
}

} // namespace Luminary
