///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationOutline.hpp"

#include "Calibration.hpp"
#include "CalibrationRecipe.hpp"

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/mesh/slicer/TriangleMeshSlicer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

// mm: a point this much nearer to the center of its ring's box than the farthest point is still among the farthest,
// so that points equally far in exact arithmetic are all found
constexpr double FARTHEST_TOLERANCE_MM = 1e-9;

Vec2d to_mm(const Point &point)
{
    return Vec2d(unscaled(point.x()), unscaled(point.y()));
}

// The distance from p to the segment from a to b, or to a where the segment has no length
double distance_to_segment(const Vec2d &p, const Vec2d &a, const Vec2d &b)
{
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double length2 = dx * dx + dy * dy;
    if (length2 <= 0.)
        return std::hypot(p.x() - a.x(), p.y() - a.y());
    const double t = std::clamp(((p.x() - a.x()) * dx + (p.y() - a.y()) * dy) / length2, 0., 1.);
    return std::hypot(p.x() - (a.x() + t * dx), p.y() - (a.y() + t * dy));
}

// Douglas-Peucker on an open line: true for each point that is kept. Both ends are kept, and every point farther than
// tolerance from the segment between the kept points around it; of several equally far, the first.
std::vector<bool> douglas_peucker(const std::vector<Vec2d> &points, double tolerance)
{
    const size_t count = points.size();
    if (count < 3)
        return std::vector<bool>(count, true);
    std::vector<bool> keep(count, false);
    keep.front() = true;
    keep.back() = true;
    std::vector<std::pair<size_t, size_t>> spans = {{0, count - 1}};
    while (!spans.empty())
    {
        const auto [first, last] = spans.back();
        spans.pop_back();
        if (last <= first + 1)
            continue;
        double worst = -1.;
        size_t at = first;
        for (size_t k = first + 1; k < last; ++k)
        {
            const double distance = distance_to_segment(points[k], points[first], points[last]);
            if (distance > worst)
            {
                worst = distance;
                at = k;
            }
        }
        if (worst > tolerance)
        {
            keep[at] = true;
            spans.emplace_back(first, at);
            spans.emplace_back(at, last);
        }
    }
    return keep;
}

// One ring of calibration_tidy. The ring that comes back starts at the point it was opened at.
Points tidy_ring(const Points &input, double tolerance)
{
    // A point equal to the one before it is dropped, the first point compared with the last
    Points ring;
    ring.reserve(input.size());
    for (size_t k = 0; k < input.size(); ++k)
        if (input[k] != input[(k + input.size() - 1) % input.size()])
            ring.push_back(input[k]);
    if (ring.size() < 4)
        return ring;

    const size_t count = ring.size();
    std::vector<Vec2d> points;
    points.reserve(count);
    for (const Point &point : ring)
        points.push_back(to_mm(point));
    Vec2d lowest = points.front();
    Vec2d highest = points.front();
    for (const Vec2d &point : points)
    {
        lowest = lowest.cwiseMin(point);
        highest = highest.cwiseMax(point);
    }
    const Vec2d center = 0.5 * (lowest + highest);
    double farthest = 0.;
    for (const Vec2d &point : points)
        farthest = std::max(farthest, std::hypot(point.x() - center.x(), point.y() - center.y()));
    size_t start = count;
    for (size_t k = 0; k < count; ++k)
        if (std::hypot(points[k].x() - center.x(), points[k].y() - center.y()) >= farthest - FARTHEST_TOLERANCE_MM &&
            (start == count || ring[k] < ring[start]))
            start = k;

    // The ring as an open line from that point around to that point again
    std::vector<Vec2d> line;
    line.reserve(count + 1);
    for (size_t k = 0; k <= count; ++k)
        line.push_back(points[(start + k) % count]);
    const std::vector<bool> keep = douglas_peucker(line, tolerance);
    std::vector<size_t> kept;
    // The line's last point is its first again
    for (size_t k = 0; k < count; ++k)
        if (keep[k])
            kept.push_back((start + k) % count);
    // The point the ring was opened at is tested against its two neighbours as every other point was
    if (kept.size() >= 4 &&
        distance_to_segment(points[kept.front()], points[kept.back()], points[kept[1]]) <= tolerance)
        kept.erase(kept.begin());

    Points tidied;
    tidied.reserve(kept.size());
    for (const size_t index : kept)
        tidied.push_back(ring[index]);
    return tidied;
}

// radians: an end of a wall where the outline turns by more than this is a corner, and has a sample next to it
constexpr double MARK_CORNER_TURN = Geometry::deg2rad(CAL_MARK_FACING_DEG);
// A wall faces as a sample does when its unit normal and the sample's have a dot product of at least this
const double MARK_FACING_COS = std::cos(Geometry::deg2rad(CAL_MARK_FACING_DEG));

// Adds one ring of calibration_mark_outline, its walls and its samples, and lengthens unread to the ring's longest
// stretch with no sample where that is longer
void read_ring(const Polygon &ring, bool contour, CalibrationMarkOutline &read)
{
    std::vector<Vec2d> points;
    points.reserve(ring.points.size());
    for (const Point &point : ring.points)
        points.push_back(to_mm(point));
    if (points.size() < 3)
        return;
    // A contour counterclockwise and a hole clockwise keep the body on the left
    if (ring.is_counter_clockwise() != contour)
        std::reverse(points.begin(), points.end());
    const size_t count = points.size();
    std::vector<double> turns(count);
    std::vector<double> lengths(count);
    for (size_t k = 0; k < count; ++k)
    {
        const Vec2d in = points[k] - points[(k + count - 1) % count];
        const Vec2d out = points[(k + 1) % count] - points[k];
        turns[k] = std::atan2(in.x() * out.y() - in.y() * out.x(), in.dot(out));
        lengths[k] = out.norm();
    }

    // The longest run of walls with no sample, added up around the ring. A ring with no sample counts whole.
    size_t first_read = count;
    for (size_t k = 0; k < count && first_read == count; ++k)
        if (lengths[k] >= CAL_MARK_EDGE_READ_MM)
            first_read = k;
    double longest = 0.;
    if (first_read == count)
        for (const double length : lengths)
            longest += length;
    else
    {
        double run = 0.;
        for (size_t step = 1; step <= count; ++step)
        {
            const size_t k = (first_read + step) % count;
            if (lengths[k] >= CAL_MARK_EDGE_READ_MM)
            {
                longest = std::max(longest, run);
                run = 0.;
            }
            else
                run += lengths[k];
        }
    }
    read.unread = std::max(read.unread, longest);

    for (size_t k = 0; k < count; ++k)
    {
        const size_t next = (k + 1) % count;
        const Vec2d &a = points[k];
        read.walls.emplace_back(a, points[next]);
        const double length = lengths[k];
        if (length < CAL_MARK_EDGE_READ_MM || length <= 0.)
            continue;
        const Vec2d along = (points[next] - a) / length;
        // A quarter turn clockwise from the wall's direction points out of the body
        const Vec2d out(along.y(), -along.x());
        const auto add = [&](double to_start)
        {
            read.samples.push_back(
                {a + to_start * along, out, length, to_start, length - to_start, turns[k], turns[next]});
        };
        // The 1e-9 keeps a wall whose length is a whole number of samples' lengths from a piece more
        const int pieces = std::max(1, int(std::ceil(length / CAL_MARK_SAMPLE_MM - 1e-9)));
        // Where the outline turns at an end of the wall, a sample next to that end reads the corner, unless the
        // wall's first sample is already that near
        const bool corners = 0.5 * length / double(pieces) > CAL_MARK_CORNER_MM;
        if (corners && std::abs(turns[k]) > MARK_CORNER_TURN)
            add(CAL_MARK_CORNER_MM);
        for (int i = 0; i < pieces; ++i)
            add((double(i) + 0.5) / double(pieces) * length);
        if (corners && std::abs(turns[next]) > MARK_CORNER_TURN)
            add(length - CAL_MARK_CORNER_MM);
    }
}

// mm: a point this near an edge of the bed or of an outline is on it, as the resolver's own test of a bed takes it
constexpr double BED_EDGE_MM = 1e-6;

// True where both coordinates are finite numbers
bool finite_point(const Vec2d &point)
{
    return std::isfinite(point.x()) && std::isfinite(point.y());
}

// The quarter turns, 0 to 3, of an angle that is a whole number of them, a negative one included; -1 for any other
// angle
int quarter_turns(double degrees)
{
    if (!std::isfinite(degrees) || std::fmod(degrees, 90.) != 0.)
        return -1;
    // std::fmod is exact, so the remainder is a whole number of quarters between -3 and 3
    const int quarters = int(std::fmod(degrees, 360.) / 90.);
    return (quarters % 4 + 4) % 4;
}

// Twice the area of the triangle o, a, b: above 0 where a to b turns counterclockwise about o
double cross(const Vec2d &o, const Vec2d &a, const Vec2d &b)
{
    return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x());
}

// The convex hull of points by Andrew's monotone chain: counterclockwise from the point lowest in X and then in Y,
// with no point on a straight stretch between two others. Fewer than three different points come back sorted, each
// once. Empty where a point is not a finite number, which no order can sort.
std::vector<Vec2d> convex_hull_of(std::vector<Vec2d> points)
{
    if (!std::all_of(points.begin(), points.end(), finite_point))
        return {};
    std::sort(points.begin(), points.end(),
              [](const Vec2d &a, const Vec2d &b) { return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if (points.size() < 3)
        return points;
    std::vector<Vec2d> hull(2 * points.size());
    size_t count = 0;
    // The lower chain from left to right, then the upper chain back
    for (const Vec2d &point : points)
    {
        while (count >= 2 && cross(hull[count - 2], hull[count - 1], point) <= 0.)
            --count;
        hull[count++] = point;
    }
    const size_t lower = count + 1;
    for (size_t k = points.size() - 1; k-- > 0;)
    {
        while (count >= lower && cross(hull[count - 2], hull[count - 1], points[k]) <= 0.)
            --count;
        hull[count++] = points[k];
    }
    // The last point is the first again
    hull.resize(count - 1);
    return hull;
}

// Adds a mesh's vertices in X and Y, each at scale times its distance from the middle of the box from lowest to
// highest. That distance is worked out as the distance from lowest less half the box, so that a vertex at lowest or
// at highest lands on half the box times the scale to the last bit, and the box of the points is the box times the
// scale wherever the box is the points' own.
void add_vertices(const CalibrationMesh &mesh, const Vec2d &lowest, const Vec2d &highest, double scale,
                  std::vector<Vec2d> &points)
{
    const Vec2d half = 0.5 * (highest - lowest);
    points.reserve(points.size() + mesh.mesh.vertices.size());
    for (const stl_vertex &vertex : mesh.mesh.vertices)
        points.push_back(scale * ((Vec2d(double(vertex.x()), double(vertex.y())) - lowest) - half));
}

// The signed distance of p from the line through a and b, above 0 on its left; the distance from a where a and b are
// one point
double side_of(const Vec2d &a, const Vec2d &b, const Vec2d &p)
{
    const Vec2d along = b - a;
    const double length = along.norm();
    if (length == 0.)
        return (p - a).norm();
    return (along.x() * (p.y() - a.y()) - along.y() * (p.x() - a.x())) / length;
}

// Two segments that cross at a point inside both; segments that only touch do not cross
bool segments_cross(const Vec2d &a, const Vec2d &b, const Vec2d &c, const Vec2d &d)
{
    const auto apart = [](double s, double t)
    {
        return (s > BED_EDGE_MM && t < -BED_EDGE_MM) || (s < -BED_EDGE_MM && t > BED_EDGE_MM);
    };
    return apart(side_of(c, d, a), side_of(c, d, b)) && apart(side_of(a, b, c), side_of(a, b, d));
}

// Inside a ring of three points or more, or within BED_EDGE_MM of one of its edges
bool inside_ring(const std::vector<Vec2d> &ring, const Vec2d &p)
{
    bool inside = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
    {
        const Vec2d &a = ring[i];
        const Vec2d &b = ring[j];
        if (distance_to_segment(p, a, b) <= BED_EDGE_MM)
            return true;
        if ((a.y() > p.y()) != (b.y() > p.y()) && p.x() < (b.x() - a.x()) * (p.y() - a.y()) / (b.y() - a.y()) + a.x())
            inside = !inside;
    }
    return inside;
}

// The distance from p to the nearest edge of a closed ring; a ring of one point is that point
double distance_to_ring(const std::vector<Vec2d> &ring, const Vec2d &p)
{
    double nearest = std::numeric_limits<double>::infinity();
    for (size_t k = 0; k < ring.size(); ++k)
        nearest = std::min(nearest, distance_to_segment(p, ring[k], ring[(k + 1) % ring.size()]));
    return nearest;
}

// Where the edge between p and q crosses the height z, worked out from its lower end, so that two faces that share the
// edge get the same point to the last bit
Vec3d crossing_at(const Vec3d &p, const Vec3d &q, double z)
{
    const Vec3d &low = p.z() < q.z() ? p : q;
    const Vec3d &high = p.z() < q.z() ? q : p;
    return low + (z - low.z()) / (high.z() - low.z()) * (high - low);
}

// The part of a convex polygon at or above the height z, or at or below it
std::vector<Vec3d> cut_at(const std::vector<Vec3d> &polygon, double z, bool above)
{
    std::vector<Vec3d> kept;
    const size_t count = polygon.size();
    for (size_t k = 0; k < count; ++k)
    {
        const Vec3d &p = polygon[k];
        const Vec3d &q = polygon[(k + 1) % count];
        const bool p_in = above ? p.z() >= z : p.z() <= z;
        const bool q_in = above ? q.z() >= z : q.z() <= z;
        if (p_in)
            kept.push_back(p);
        // The two ends are on either side of z, so the edge is not level
        if (p_in != q_in)
            kept.push_back(crossing_at(p, q, z));
    }
    return kept;
}

} // namespace

std::vector<Vec2d> calibration_column_outline(int sides, double diameter)
{
    std::vector<Vec2d> corners;
    if (sides < 3)
        return corners;
    corners.reserve(size_t(sides));
    const double radius = 0.5 * diameter;
    for (int k = 0; k < sides; ++k)
    {
        // Corner k is at 90 + (2k + 3) * 180 / sides degrees
        const double angle = PI * (0.5 + double(2 * k + 3) / double(sides));
        corners.emplace_back(radius * std::cos(angle), radius * std::sin(angle));
    }
    double lowest = std::numeric_limits<double>::infinity();
    double highest = -std::numeric_limits<double>::infinity();
    for (const Vec2d &corner : corners)
    {
        lowest = std::min(lowest, corner.y());
        highest = std::max(highest, corner.y());
    }
    const double shift = -0.5 * (lowest + highest);
    for (Vec2d &corner : corners)
        corner.y() += shift;
    return corners;
}

std::vector<ExPolygons> calibration_body_outlines(const CalibrationRecipe &recipe, const std::vector<double> &heights)
{
    // Every outline is empty for a body that is neither a fixed mesh nor a column
    std::vector<ExPolygons> outlines(heights.size());
    if (heights.empty())
        return outlines;
    const CalibrationBody &body = recipe.body;
    const CalibrationMesh *fixed = body.object.empty() ? nullptr : recipe.mesh(body.object);
    if (fixed != nullptr)
    {
        // The mesh where the builder puts it: its box centred on the origin in X and Y and its bottom at 0, moved in
        // double and rounded to the mesh's floats once
        const Vec3d centre = 0.5 * (fixed->lowest + fixed->highest);
        Transform3d to_origin = Transform3d::Identity();
        to_origin.translation() = Vec3d(-centre.x(), -centre.y(), -fixed->lowest.z());
        indexed_triangle_set moved = fixed->mesh;
        its_transform(moved, to_origin);
        const double height = fixed->highest.z() - fixed->lowest.z();
        std::vector<float> zs;
        zs.reserve(heights.size());
        for (const double share : heights)
            zs.push_back(float(share * height));
        // The Regular mode with no closing radius and no simplification, so every point of the cut is kept
        const MeshSlicingParamsEx params;
        std::vector<ExPolygons> cut = slice_mesh_ex(moved, zs, params);
        if (cut.size() == outlines.size())
            outlines = std::move(cut);
        return outlines;
    }
    if (body.kind == CalibrationBodyKind::Tower && body.shape == CalibrationTowerShape::Column)
    {
        // A column has the same outline at every height; its corners are rounded to the nearest nanometre
        Points corners;
        for (const Vec2d &corner : calibration_column_outline(body.sides, body.diameter_mm))
            corners.emplace_back(corner.x() / SCALING_FACTOR, corner.y() / SCALING_FACTOR);
        if (corners.size() >= 3)
            outlines.assign(heights.size(), ExPolygons{ExPolygon(corners)});
    }
    return outlines;
}

ExPolygons calibration_tidy(const ExPolygons &outline, double tolerance)
{
    ExPolygons tidied;
    tidied.reserve(outline.size());
    for (const ExPolygon &island : outline)
    {
        ExPolygon kept;
        kept.contour.points = tidy_ring(island.contour.points, tolerance);
        // An island or a hole left with fewer than three points has no area
        if (kept.contour.points.size() < 3)
            continue;
        for (const Polygon &hole : island.holes)
        {
            Points ring = tidy_ring(hole.points, tolerance);
            if (ring.size() >= 3)
                kept.holes.emplace_back(ring);
        }
        tidied.push_back(std::move(kept));
    }
    return tidied;
}

CalibrationMarkOutline calibration_mark_outline(const ExPolygons &outline)
{
    CalibrationMarkOutline read;
    for (const ExPolygon &island : calibration_tidy(outline, CAL_MARK_EDGE_NOISE_MM))
    {
        read_ring(island.contour, true, read);
        for (const Polygon &hole : island.holes)
            read_ring(hole, false, read);
    }
    return read;
}

std::optional<double> calibration_mark_reach(const AABBTreeLines::LinesDistancer<Linef> &walls,
                                             const CalibrationMarkSample &sample)
{
    const Linesf &lines = walls.get_lines();
    if (lines.empty())
        return std::nullopt;
    // A wall of no length faces nowhere
    const auto faces = [&sample](const Linef &wall)
    {
        const Vec2d direction = wall.b - wall.a;
        return direction.squaredNorm() > 0. &&
               Vec2d(direction.y(), -direction.x()).dot(sample.out) >= MARK_FACING_COS * direction.norm();
    };
    // The nearest wall of the whole outline is the nearest facing one whenever it faces, which it nearly always does
    const auto [distance, nearest, point] = walls.distance_from_lines_extra<false>(sample.at);
    if (nearest >= lines.size() || !(distance <= CAL_MARK_REACH_MM))
        return std::nullopt;
    if (faces(lines[nearest]))
        return (point - sample.at).dot(sample.out);
    std::optional<Vec2d> found;
    double found_distance2 = 0.;
    for (const size_t index : walls.all_lines_in_radius(sample.at, CAL_MARK_REACH_MM))
    {
        const Linef &wall = lines[index];
        if (!faces(wall))
            continue;
        // The sample's projection on the wall, held between its two ends
        const Vec2d direction = wall.b - wall.a;
        const double t = std::clamp((sample.at - wall.a).dot(direction) / direction.squaredNorm(), 0., 1.);
        const Vec2d on_wall = wall.a + t * direction;
        const double distance2 = (on_wall - sample.at).squaredNorm();
        if (distance2 > CAL_MARK_REACH_MM * CAL_MARK_REACH_MM)
            continue;
        if (!found.has_value() || distance2 < found_distance2)
        {
            found = on_wall;
            found_distance2 = distance2;
        }
    }
    if (!found.has_value())
        return std::nullopt;
    return (*found - sample.at).dot(sample.out);
}

std::optional<Vec2d> calibration_nearest_on_outline(const ExPolygons &outline, const Vec2d &spot)
{
    // A spot that is not finite is nearest to no point
    if (!std::isfinite(spot.x()) || !std::isfinite(spot.y()))
        return std::nullopt;
    std::optional<Vec2d> nearest;
    double nearest2 = 0.;
    for (const ExPolygon &island : outline)
    {
        const Points &ring = island.contour.points;
        for (size_t k = 0; k < ring.size(); ++k)
        {
            const Vec2d a = to_mm(ring[k]);
            const Vec2d along = to_mm(ring[(k + 1) % ring.size()]) - a;
            const double length2 = along.squaredNorm();
            const double t = length2 > 0. ? std::clamp((spot - a).dot(along) / length2, 0., 1.) : 0.;
            const Vec2d at = a + t * along;
            // Of several points equally near, the first found
            const double distance2 = (at - spot).squaredNorm();
            if (!nearest.has_value() || distance2 < nearest2)
            {
                nearest = at;
                nearest2 = distance2;
            }
        }
    }
    return nearest;
}

void calibration_lean_faces(const indexed_triangle_set &mesh, const Transform3d &trafo,
                            std::vector<CalibrationLeanFace> &faces)
{
    for (const stl_triangle_vertex_indices &triangle : mesh.indices)
    {
        CalibrationLeanFace face;
        bool in_mesh = true;
        for (int corner = 0; corner < 3; ++corner)
        {
            const int64_t index = triangle(corner);
            if (index < 0 || size_t(index) >= mesh.vertices.size())
            {
                in_mesh = false;
                break;
            }
            face[size_t(corner)] = trafo * mesh.vertices[size_t(index)].cast<double>();
        }
        if (!in_mesh)
            continue;
        const Vec3d normal = (face[1] - face[0]).cross(face[2] - face[0]);
        const double length = normal.norm();
        // A triangle with no area has no normal and is not taken
        if (!(length > 0.))
            continue;
        // Both are read from the normal, so that a turned or stretched mesh's rounding leaves a face as it was
        const bool upright = std::abs(normal.z()) <= CAL_MARK_LEAN_SHARE * length;
        const bool level = std::hypot(normal.x(), normal.y()) <= CAL_MARK_LEAN_SHARE * length;
        if (!upright && !level)
            faces.push_back(face);
    }
}

ExPolygons calibration_lean_between(const std::vector<CalibrationLeanFace> &faces, double lower, double upper)
{
    if (!(upper > lower))
        return {};
    Polygons pieces;
    for (const CalibrationLeanFace &face : faces)
    {
        const double lowest = std::min({face[0].z(), face[1].z(), face[2].z()});
        const double highest = std::max({face[0].z(), face[1].z(), face[2].z()});
        if (!(highest > lower) || !(lowest < upper))
            continue;
        const std::vector<Vec3d> part = cut_at(cut_at({face[0], face[1], face[2]}, lower, true), upper, false);
        if (part.size() < 3)
            continue;
        Polygon flat;
        for (const Vec3d &point : part)
            flat.points.emplace_back(coord_t(std::llround(point.x() / SCALING_FACTOR)),
                                     coord_t(std::llround(point.y() / SCALING_FACTOR)));
        const double area = flat.area();
        if (area == 0.)
            continue;
        // A face that looks down lays flat clockwise, and the union counts winding, so it would cancel a piece that
        // looks up over the same ground
        if (area < 0.)
            flat.reverse();
        pieces.push_back(std::move(flat));
    }
    if (pieces.empty())
        return {};
    return union_ex(pieces);
}

std::vector<Vec2d> calibration_turned(const std::vector<Vec2d> &points, double degrees)
{
    std::vector<Vec2d> turned;
    turned.reserve(points.size());
    const int quarters = quarter_turns(degrees);
    if (quarters >= 0)
    {
        for (const Vec2d &point : points)
            switch (quarters)
            {
            case 1:
                turned.emplace_back(-point.y(), point.x());
                break;
            case 2:
                turned.emplace_back(-point.x(), -point.y());
                break;
            case 3:
                turned.emplace_back(point.y(), -point.x());
                break;
            default:
                turned.push_back(point);
                break;
            }
        return turned;
    }
    const double angle = Geometry::deg2rad(degrees);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    for (const Vec2d &point : points)
        turned.emplace_back(c * point.x() - s * point.y(), s * point.x() + c * point.y());
    return turned;
}

BoundingBoxf calibration_turned_box(const std::vector<Vec2d> &points, double degrees)
{
    BoundingBoxf box;
    for (const Vec2d &point : calibration_turned(points, degrees))
        box.merge(point);
    return box;
}

std::vector<Vec2d> calibration_body_hull(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    const CalibrationBody &body = recipe.body;
    // The body as the builder makes it, tried in the builder's order: a fixed mesh, a column, a stack, and a box for
    // any other body. A mesh's vertices are gathered and their hull taken; a column's and a box's corners are the hull.
    std::vector<Vec2d> points;
    bool vertices = true;
    if (!body.object.empty())
    {
        if (const CalibrationMesh *fixed = recipe.mesh(body.object); fixed != nullptr)
        {
            // The builder scales a fixed mesh in X and Y only where it has ridges
            const double scale = resolved.marks.empty() ? 1. : resolved.body_scale;
            add_vertices(*fixed, fixed->lowest.head<2>(), fixed->highest.head<2>(), scale, points);
            // A base under it takes the fixed mesh's move and scale in X and Y. A base not in the recipe leaves no
            // outline.
            if (!body.base.empty())
            {
                if (const CalibrationMesh *base = recipe.mesh(body.base); base != nullptr)
                    add_vertices(*base, fixed->lowest.head<2>(), fixed->highest.head<2>(), scale, points);
                else
                    points.clear();
            }
        }
    }
    else if (body.kind == CalibrationBodyKind::Tower && body.shape == CalibrationTowerShape::Column)
    {
        points = calibration_column_outline(body.sides, body.diameter_mm * resolved.body_scale);
        vertices = false;
    }
    else if (!body.per_band.empty() && !resolved.bands.empty())
    {
        const CalibrationMesh *band = recipe.mesh(body.per_band);
        const CalibrationMesh *base = body.base.empty() ? nullptr : recipe.mesh(body.base);
        if (band != nullptr && (body.base.empty() || base != nullptr))
        {
            // The copies are stacked in Z only, so in X and Y the stack is the band's mesh and the base's, centred on
            // the box of both
            Vec2d lowest = band->lowest.head<2>();
            Vec2d highest = band->highest.head<2>();
            if (base != nullptr)
            {
                lowest = lowest.cwiseMin(base->lowest.head<2>());
                highest = highest.cwiseMax(base->highest.head<2>());
            }
            add_vertices(*band, lowest, highest, 1., points);
            if (base != nullptr)
                add_vertices(*base, lowest, highest, 1., points);
        }
    }
    else
    {
        // A box of body_size, as the builder makes a box tower, a drawn body and a stack with no band; a box tower with
        // ridges is grown by them on every side, as its stepped box is
        const double out = resolved.marks.empty() ? 0. : resolved.mark_out;
        const double x = 0.5 * resolved.body_size.x() + out;
        const double y = 0.5 * resolved.body_size.y() + out;
        points = {Vec2d(-x, -y), Vec2d(x, -y), Vec2d(x, y), Vec2d(-x, y)};
        vertices = false;
    }

    if (points.empty())
    {
        DBG_COUNT_LOAD("CAL_HULL_EMPTY");
        return {};
    }
    if (!std::all_of(points.begin(), points.end(), finite_point))
    {
        DBG_COUNT_LOAD("CAL_HULL_NOT_FINITE");
        return {};
    }
    if (!vertices)
        return points;
    return convex_hull_of(std::move(points));
}

bool calibration_outline_on_bed(const std::vector<Vec2d> &bed, const std::vector<Vec2d> &outline, double reach)
{
    if (bed.size() < 3 || outline.empty() || !std::isfinite(reach) ||
        !std::all_of(bed.begin(), bed.end(), finite_point) ||
        !std::all_of(outline.begin(), outline.end(), finite_point))
        return false;
    const double least = reach - BED_EDGE_MM;
    // Every corner of the outline is on the bed and at least reach from each of its edges
    for (const Vec2d &point : outline)
        if (!inside_ring(bed, point) || distance_to_ring(bed, point) < least)
            return false;
    // No corner of the bed is inside the outline or nearer to it than reach; a corner on the outline's edge is not
    // inside it
    for (const Vec2d &corner : bed)
    {
        const double nearest = distance_to_ring(outline, corner);
        if (nearest < least || (outline.size() >= 3 && nearest > BED_EDGE_MM && inside_ring(outline, corner)))
            return false;
    }
    // No edge of the bed crosses an edge of the outline, so the bed's outside reaches into the outline nowhere between
    // the corners, as a slot that runs through the outline would
    for (size_t i = 0; i < outline.size(); ++i)
        for (size_t j = 0, k = bed.size() - 1; j < bed.size(); k = j++)
            if (segments_cross(outline[i], outline[(i + 1) % outline.size()], bed[k], bed[j]))
                return false;
    return true;
}

double calibration_length_around(const std::vector<Vec2d> &outline, double degrees, const std::vector<Vec2d> &places)
{
    if (outline.empty() || places.empty())
        return 0.;
    const std::vector<Vec2d> turned = calibration_turned(outline, degrees);
    BoundingBoxf box;
    for (const Vec2d &point : turned)
        box.merge(point);
    const Vec2d middle = box.center();
    std::vector<Vec2d> copies;
    copies.reserve(turned.size() * places.size());
    for (const Vec2d &place : places)
        for (const Vec2d &point : turned)
            copies.push_back(point - middle + place);
    const std::vector<Vec2d> hull = convex_hull_of(std::move(copies));
    // A hull of two points is a line, and the line around it runs there and back
    if (hull.size() == 2)
        return 2. * (hull[1] - hull[0]).norm();
    double length = 0.;
    if (hull.size() >= 3)
        for (size_t k = 0; k < hull.size(); ++k)
            length += (hull[(k + 1) % hull.size()] - hull[k]).norm();
    return length;
}

} // namespace Luminary
