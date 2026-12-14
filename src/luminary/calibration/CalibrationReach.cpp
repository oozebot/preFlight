///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationReach.hpp"

#include "Calibration.hpp"
#include "CalibrationOutline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace Luminary
{

namespace
{

// The bounds of the halving: a scale is never halved below the least nor doubled past the most
constexpr double SCALE_LEAST = 1e-6;
constexpr double SCALE_MOST = 1e6;

// The runs of one ring, read with the body on the ring's left: an island's contour counterclockwise, a hole clockwise
void append_runs(const Polygon &polygon, bool contour, double inset, std::vector<CalibrationWallRun> &runs)
{
    const size_t count = polygon.points.size();
    if (count < 3)
        return;
    std::vector<Vec2d> ring;
    ring.reserve(count);
    for (const Point &point : polygon.points)
        ring.emplace_back(unscaled(point.x()), unscaled(point.y()));
    if (polygon.is_counter_clockwise() != contour)
        std::reverse(ring.begin(), ring.end());
    // The turn at each corner in radians, above 0 where the ring turns left: with the body on the left, a corner that
    // points out of the body
    std::vector<double> turns(count);
    for (size_t k = 0; k < count; ++k)
    {
        const Vec2d &before = ring[(k + count - 1) % count];
        const Vec2d &at = ring[k];
        const Vec2d &after = ring[(k + 1) % count];
        const double ux = at.x() - before.x();
        const double uy = at.y() - before.y();
        const double vx = after.x() - at.x();
        const double vy = after.y() - at.y();
        turns[k] = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
    }
    for (size_t k = 0; k < count; ++k)
    {
        const size_t next = (k + 1) % count;
        const double length = std::hypot(ring[next].x() - ring[k].x(), ring[next].y() - ring[k].y());
        // A wall laid inset inside the outline is inset * tan(turn / 2) shorter than the edge at a corner that turns
        // out of the body, and as much longer at one that turns into it
        const double lost = inset * (std::tan(0.5 * turns[k]) + std::tan(0.5 * turns[next]));
        runs.push_back({length, lost});
    }
}

} // namespace

std::vector<CalibrationWallRun> calibration_runs(const ExPolygons &outline, double inset)
{
    std::vector<CalibrationWallRun> runs;
    for (const ExPolygon &island : calibration_tidy(outline, CAL_RUN_TIDY_MM))
    {
        append_runs(island.contour, true, inset, runs);
        for (const Polygon &hole : island.holes)
            append_runs(hole, false, inset, runs);
    }
    return runs;
}

double calibration_speed_share(const std::vector<CalibrationWallRun> &runs, double scale, double v, double a,
                               double bare)
{
    const double reach = v * v / a;
    double at_speed = 0.;
    double paths = 0.;
    for (const CalibrationWallRun &run : runs)
    {
        const double path = std::max(0., scale * run.length - run.lost);
        paths += path;
        if (path >= bare * reach)
            at_speed += path - reach;
    }
    return paths > 0. ? at_speed / paths : 0.;
}

double calibration_reach_speed(const std::vector<CalibrationWallRun> &runs, double scale, double a, double bare)
{
    double longest = 0.;
    for (const CalibrationWallRun &run : runs)
        longest = std::max(longest, scale * run.length - run.lost);
    // A path from a stop to a stop just reaches v where it is bare * v * v / a long
    return longest > 0. && a > 0. && bare > 0. ? std::sqrt(a * longest / bare) : 0.;
}

double calibration_held_speed(const std::vector<CalibrationWallRun> &runs, double scale, double a, double bare)
{
    const double share_enough = 1. - 1. / CAL_REACH_FACE_FACTOR;
    // The share only falls as the speed rises, and above the reach no path runs at the speed at all, so the bracket is
    // halved between 0 and the reach. Its lower end is returned: the share there is enough, and it is never above the
    // reach.
    double low = 0.;
    double high = calibration_reach_speed(runs, scale, a, bare);
    while (true)
    {
        const double middle = 0.5 * (low + high);
        if (middle <= low || middle >= high)
            return low;
        if (calibration_speed_share(runs, scale, middle, a, bare) >= share_enough)
            low = middle;
        else
            high = middle;
    }
}

double calibration_needed_scale(const std::vector<std::vector<CalibrationWallRun>> &outlines, double v, double a,
                                double bare)
{
    const double share_enough = 1. - 1. / CAL_REACH_FACE_FACTOR;
    const auto enough = [&outlines, v, a, bare, share_enough](double scale)
    {
        return std::all_of(outlines.begin(), outlines.end(),
                           [scale, v, a, bare, share_enough](const std::vector<CalibrationWallRun> &runs)
                           { return calibration_speed_share(runs, scale, v, a, bare) >= share_enough; });
    };
    double low = 1.;
    double high = 1.;
    if (enough(high))
    {
        // Halved until the share is not enough
        while (enough(low) && low > SCALE_LEAST)
        {
            high = low;
            low = 0.5 * low;
        }
        if (enough(low))
            return low;
    }
    else
    {
        // Doubled until it is
        while (!enough(high) && high < SCALE_MOST)
        {
            low = high;
            high = 2. * high;
        }
    }
    // The bracket is halved until it no longer narrows, and its larger end is returned
    while (true)
    {
        const double middle = 0.5 * (low + high);
        if (middle <= low || middle >= high)
            return high;
        if (enough(middle))
            high = middle;
        else
            low = middle;
    }
}

} // namespace Luminary
