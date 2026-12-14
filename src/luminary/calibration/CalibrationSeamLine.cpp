///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationSeamLine.hpp"

#include "Calibration.hpp"
#include "CalibrationOutline.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/gcode/seams/SeamPlacer.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/mesh/paint/TriangleSelector.hpp"
#include "luminary/mesh/slicer/TriangleMeshSlicer.hpp"
#include "luminary/model/scene/Model.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace Luminary
{

// A ridge's layer that the line does not reach takes the seam of the painted layers above and below it. The seam code
// bridges one layer with no paint at any layer height, and more only within 0.8 mm, so the line holds only while a
// ridge is one layer tall.
static_assert(CAL_RIDGE.layers == 1);

namespace
{

// The distance from p to the segment from a to b
double to_segment(const Vec3d &p, const Vec3d &a, const Vec3d &b)
{
    const Vec3d along = b - a;
    const double length2 = along.squaredNorm();
    const double t = length2 > 0. ? std::clamp((p - a).dot(along) / length2, 0., 1.) : 0.;
    return (a + t * along - p).norm();
}

// The distance between the segment from p1 to q1 and the segment from p2 to q2, from the nearest point of each, each
// held to its own segment
double between_segments(const Vec3d &p1, const Vec3d &q1, const Vec3d &p2, const Vec3d &q2)
{
    const Vec3d d1 = q1 - p1;
    const Vec3d d2 = q2 - p2;
    const double a = d1.squaredNorm();
    const double e = d2.squaredNorm();
    // A segment of no length is a point
    if (!(a > 0.))
        return to_segment(p1, p2, q2);
    if (!(e > 0.))
        return to_segment(p2, p1, q1);
    const Vec3d r = p1 - p2;
    const double b = d1.dot(d2);
    const double c = d1.dot(r);
    const double f = d2.dot(r);
    const double denominator = a * e - b * b;
    // Parallel segments are measured from the first one's start
    double s = denominator > 0. ? std::clamp((b * f - c * e) / denominator, 0., 1.) : 0.;
    double t = (b * s + f) / e;
    if (t < 0.)
    {
        t = 0.;
        s = std::clamp(-c / a, 0., 1.);
    }
    else if (t > 1.)
    {
        t = 1.;
        s = std::clamp((b - c) / a, 0., 1.);
    }
    return (p1 + s * d1 - (p2 + t * d2)).norm();
}

// True where q, a point in the plane of the triangle a, b, c whose normal is n, lies inside the triangle or on an edge
bool inside_triangle(const Vec3d &q, const Vec3d &a, const Vec3d &b, const Vec3d &c, const Vec3d &n)
{
    return (b - a).cross(q - a).dot(n) >= 0. && (c - b).cross(q - b).dot(n) >= 0. && (a - c).cross(q - c).dot(n) >= 0.;
}

// The distance from the triangle a, b, c to the segment from p to q: 0 where the segment passes through the triangle,
// else the nearest of the segment to the triangle's three edges and of the segment's two ends to the triangle's inside
double triangle_to_segment(const Vec3d &a, const Vec3d &b, const Vec3d &c, const Vec3d &p, const Vec3d &q)
{
    double nearest = std::min(
        {between_segments(a, b, p, q), between_segments(b, c, p, q), between_segments(c, a, p, q)});
    const Vec3d n = (b - a).cross(c - a);
    const double n2 = n.squaredNorm();
    // A triangle with no area is its edges
    if (!(n2 > 0.))
        return nearest;
    const double above_p = (p - a).dot(n);
    const double above_q = (q - a).dot(n);
    if (above_p != above_q && ((above_p <= 0. && above_q >= 0.) || (above_p >= 0. && above_q <= 0.)) &&
        inside_triangle(p + (q - p) * (above_p / (above_p - above_q)), a, b, c, n))
        return 0.;
    for (const Vec3d *end : {&p, &q})
    {
        const double above = (*end - a).dot(n);
        if (inside_triangle(*end - (above / n2) * n, a, b, c, n))
            nearest = std::min(nearest, std::abs(above) / std::sqrt(n2));
    }
    return nearest;
}

} // namespace

std::optional<CalibrationSeamLine> calibration_seam_line(const indexed_triangle_set &body, const Vec2d &spot,
                                                         double low, double high)
{
    // Each cut is made at its height in single precision, as the mesh is, and the line is drawn through those heights
    const float low_z = float(low);
    const float high_z = float(high);
    if (body.indices.empty() || body.vertices.empty() || !(high_z > low_z))
        return std::nullopt;
    double bottom = std::numeric_limits<double>::infinity();
    double top = -std::numeric_limits<double>::infinity();
    for (const stl_vertex &vertex : body.vertices)
    {
        bottom = std::min(bottom, double(vertex.z()));
        top = std::max(top, double(vertex.z()));
    }
    // The Regular mode with no closing radius and no simplification, as the ridges are cut
    const std::vector<ExPolygons> cuts = slice_mesh_ex(body, {low_z, high_z}, MeshSlicingParamsEx{});
    if (cuts.size() != 2)
        return std::nullopt;
    // Each cut is read as it is cut: leaving out points near a straight line would move the nearest point by a facet
    // far from the spot
    const std::optional<Vec2d> lower = calibration_nearest_on_outline(cuts[0], spot);
    const std::optional<Vec2d> upper = calibration_nearest_on_outline(cuts[1], spot);
    if (!lower || !upper)
        return std::nullopt;
    // mm in X and in Y for each mm up
    const Vec2d lean = (*upper - *lower) / (double(high_z) - double(low_z));
    const auto at = [&lower, &lean, low_z](double z)
    {
        const Vec2d xy = *lower + (z - double(low_z)) * lean;
        return Vec3d(xy.x(), xy.y(), z);
    };
    CalibrationSeamLine line;
    line.foot = at(bottom);
    line.head = at(top);
    return line;
}

// The stroke is started once in each group of the part's triangles that it touches and that are joined by their
// edges, from the triangle of the group nearest the line. The brush spreads from there over every triangle it touches,
// so a part whose meshes do not touch each other, as a Ridges part's shells do not, is painted on each of them, and no
// group is painted twice.
size_t calibration_paint_seam_line(ModelVolume &part, const CalibrationSeamLine &line, double width)
{
    const double radius = 0.5 * width;
    // The brush needs a width and a stroke whose two ends are apart
    if (!(radius > 0.) || !line.foot.allFinite() || !line.head.allFinite() ||
        !((line.head - line.foot).squaredNorm() > 0.))
        return 0;
    const TriangleMesh &mesh = part.mesh();
    const indexed_triangle_set &its = mesh.its;
    const Transform3d &matrix = part.get_matrix();

    // Each triangle's distance from the line, in the object's coordinates; infinite for a triangle whose box does not
    // meet the stroke's
    std::vector<Vec3d> vertices;
    vertices.reserve(its.vertices.size());
    for (const stl_vertex &vertex : its.vertices)
        vertices.push_back(matrix * vertex.cast<double>());
    const Vec3d stroke_low = line.foot.cwiseMin(line.head) - Vec3d::Constant(radius);
    const Vec3d stroke_high = line.foot.cwiseMax(line.head) + Vec3d::Constant(radius);
    std::vector<double> distance(its.indices.size(), std::numeric_limits<double>::infinity());
    for (size_t f = 0; f < its.indices.size(); ++f)
    {
        const stl_triangle_vertex_indices &face = its.indices[f];
        const Vec3d &a = vertices[size_t(face[0])];
        const Vec3d &b = vertices[size_t(face[1])];
        const Vec3d &c = vertices[size_t(face[2])];
        if ((a.cwiseMax(b).cwiseMax(c).array() < stroke_low.array()).any() ||
            (a.cwiseMin(b).cwiseMin(c).array() > stroke_high.array()).any())
            continue;
        distance[f] = triangle_to_segment(a, b, c, line.foot, line.head);
    }

    TriangleSelector selector(mesh);
    // The stroke is laid over the paint the part has, as a stroke of the painting tool is
    selector.deserialize(part.seam_facets.get_data(), false);
    // The brush works in the part's mesh coordinates and takes its width in the object's
    const Transform3d to_mesh = matrix.inverse();
    const Vec3f first = (to_mesh * line.foot).cast<float>();
    const Vec3f second = (to_mesh * line.head).cast<float>();
    // The brush looks along the line, so its pointer reaches only the faces at the line's two ends
    const Vec3f source = first - (second - first);
    Transform3d no_translation = matrix;
    no_translation.translation() = Vec3d::Zero();

    const std::vector<Vec3i> neighbors = its_face_neighbors(its);
    std::vector<bool> grouped(its.indices.size(), false);
    std::vector<size_t> group;
    bool stroked = false;
    for (size_t f = 0; f < its.indices.size(); ++f)
    {
        if (grouped[f] || !(distance[f] <= radius))
            continue;
        group.assign(1, f);
        grouped[f] = true;
        size_t start = f;
        for (size_t i = 0; i < group.size(); ++i)
        {
            const size_t g = group[i];
            if (distance[g] < distance[start])
                start = g;
            for (int side = 0; side < 3; ++side)
            {
                const coord_t next = neighbors[g][side];
                if (next >= 0 && !grouped[size_t(next)] && distance[size_t(next)] <= radius)
                {
                    grouped[size_t(next)] = true;
                    group.push_back(size_t(next));
                }
            }
        }
        selector.select_patch(int(start),
                              std::make_unique<TriangleSelector::Capsule3D>(first, second, source, float(radius),
                                                                            matrix, TriangleSelector::ClippingPlane{}),
                              TriangleStateType::ENFORCER, no_translation, true);
        stroked = true;
    }
    // A part the stroke does not reach keeps its paint as it was, and its timestamp with it
    if (stroked)
        part.seam_facets.set(selector);
    return size_t(std::max(0, selector.num_facets(TriangleStateType::ENFORCER)));
}

// Each text is laid with the project reader's own set_triangle_from_string, which takes the numbers rising and tests
// neither their order nor their range in a shipped build, so both are tested here
size_t calibration_set_seam_paint(ModelVolume &part, const std::vector<CalibrationPaintedTriangle> &paint, size_t first,
                                  size_t step, size_t copies)
{
    const size_t triangles = part.mesh().its.indices.size();
    FacetsAnnotation &facets = part.seam_facets;
    size_t painted = 0;
    for (size_t copy = 0; copy < copies; ++copy)
        for (const CalibrationPaintedTriangle &entry : paint)
        {
            // A number below 0 names no triangle of any mesh, so it is past the part's triangles too
            const size_t offset = first + copy * step;
            if (entry.triangle < 0 || size_t(entry.triangle) >= triangles ||
                offset >= triangles - size_t(entry.triangle))
            {
                DBG_COUNT_LOAD("CAL_SEAM_PAINT_PAST_MESH");
                continue;
            }
            const int number = int(offset + size_t(entry.triangle));
            const std::vector<TriangleSelector::TriangleBitStreamMapping> &held = facets.get_data().triangles_to_split;
            if (!held.empty() && number <= held.back().triangle_idx)
            {
                DBG_COUNT_LOAD("CAL_SEAM_PAINT_OUT_OF_ORDER");
                continue;
            }
            const size_t before = held.size();
            facets.set_triangle_from_string(number, entry.paint);
            if (facets.get_data().triangles_to_split.size() > before)
                ++painted;
        }
    if (painted > 0)
    {
        facets.shrink_to_fit();
        // A new timestamp, as a stroke of the painting tool gives one, so that a copy of the part's paint to another
        // part is made and a print sees the paint as changed
        facets.touch();
    }
    return painted;
}

Seams::Params calibration_seam_params(Seams::Params params, const Model &model)
{
    if (model.calibration() == nullptr)
        return params;
    // Compared in single precision, so a reach of 0.05 held in either precision is not counted
    if (float(params.perimeter.painting_radius) != float(CAL_SEAM_REACH_MM))
        DBG_COUNT("CAL_SEAM_REACH_HELD");
    params.perimeter.painting_radius = CAL_SEAM_REACH_MM;
    return params;
}

} // namespace Luminary
