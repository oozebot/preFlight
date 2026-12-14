///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "DrawnMesh.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <vector>

namespace Luminary
{

namespace
{

constexpr double MIN_SEGMENT_MM = 1e-6;
constexpr size_t BOX_VERTICES = 8;
constexpr size_t BOX_TRIANGLES = 12;
constexpr size_t PRISM_VERTICES = 16;
constexpr size_t PRISM_TRIANGLES = 28;

// The largest magnitude a coordinate may have and still be stored as a finite float
constexpr double FLOAT_LIMIT = static_cast<double>(std::numeric_limits<float>::max());

// cos and sin of 0, 45, 90 ... 315 degrees: the prism's corners, the first on +X
constexpr double DIAGONAL = 0.70710678118654752440;
constexpr double CORNERS[8][2] = {{1., 0.},  {DIAGONAL, DIAGONAL},   {0., 1.},  {-DIAGONAL, DIAGONAL},
                                  {-1., 0.}, {-DIAGONAL, -DIAGONAL}, {0., -1.}, {DIAGONAL, -DIAGONAL}};

// A box's twelve faces over its vertices 0 to 3 about the first point and 4 to 7 about the second, each
// four left low, right low, right high, left high: start, end, bottom, top, left side, right side
constexpr int BOX_FACES[12][3] = {{0, 1, 2}, {0, 2, 3}, {4, 6, 5}, {4, 7, 6}, {0, 4, 5}, {0, 5, 1},
                                  {3, 2, 6}, {3, 6, 7}, {0, 3, 7}, {0, 7, 4}, {1, 5, 6}, {1, 6, 2}};

bool above_zero(double value)
{
    return std::isfinite(value) && value > 0.;
}

// A coordinate stays finite as float with up to half a width added; false for one that is not finite
bool storable(double coordinate, double half)
{
    return std::fabs(coordinate) + half <= FLOAT_LIMIT;
}

double segment_length(const DrawnPoint &a, const DrawnPoint &b)
{
    return std::hypot(b.x - a.x, b.y - a.y);
}

bool has_box(const DrawnPoint &a, const DrawnPoint &b)
{
    return segment_length(a, b) >= MIN_SEGMENT_MM;
}

void push(DrawnMesh &mesh, double x, double y, double z)
{
    mesh.vertices.push_back({static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)});
}

void triangle(DrawnMesh &mesh, int base, int a, int b, int c)
{
    mesh.triangles.push_back({base + a, base + b, base + c});
}

void add_box(DrawnMesh &mesh, const DrawnPoint &a, const DrawnPoint &b, double half, double low, double high)
{
    // Half a width to the left as seen along the segment
    const double length = segment_length(a, b);
    const double left_x = -(b.y - a.y) / length * half;
    const double left_y = (b.x - a.x) / length * half;
    const int base = static_cast<int>(mesh.vertices.size());
    for (const DrawnPoint *p : {&a, &b})
    {
        push(mesh, p->x + left_x, p->y + left_y, low);
        push(mesh, p->x - left_x, p->y - left_y, low);
        push(mesh, p->x - left_x, p->y - left_y, high);
        push(mesh, p->x + left_x, p->y + left_y, high);
    }
    for (const auto &face : BOX_FACES)
        triangle(mesh, base, face[0], face[1], face[2]);
}

// Vertices 0 to 7 are the low corners counter-clockwise from +X seen from above, 8 to 15 the high ones
void add_prism(DrawnMesh &mesh, const DrawnPoint &p, double half, double low, double high)
{
    const int base = static_cast<int>(mesh.vertices.size());
    for (const double z : {low, high})
        for (const auto &corner : CORNERS)
            push(mesh, p.x + corner[0] * half, p.y + corner[1] * half, z);
    for (int i = 0; i < 8; ++i)
    {
        const int j = (i + 1) % 8;
        triangle(mesh, base, i, j, 8 + j);
        triangle(mesh, base, i, 8 + j, 8 + i);
    }
    for (int i = 1; i < 7; ++i)
        triangle(mesh, base, 8, 8 + i, 9 + i);
    for (int i = 1; i < 7; ++i)
        triangle(mesh, base, 0, i + 1, i);
}

} // namespace

DrawnMesh drawn_pattern_mesh(const DrawnPattern &pattern)
{
    if (pattern.refused != DrawnRefusal::None)
        return {};

    // The underside of every layer, and behind the last the pattern's top
    std::vector<double> undersides(pattern.heights.size() + 1, 0.);
    for (size_t k = 0; k < pattern.heights.size(); ++k)
    {
        if (!above_zero(pattern.heights[k]))
            return {};
        undersides[k + 1] = undersides[k] + pattern.heights[k];
    }
    if (!(undersides.back() <= FLOAT_LIMIT))
        return {};

    // Every path is tested and every triangle counted before a vertex is stored
    size_t boxes = 0;
    size_t prisms = 0;
    for (const DrawnPath &path : pattern.paths)
    {
        if (path.points.size() < 2 || path.layer < 0 || static_cast<size_t>(path.layer) >= pattern.heights.size() ||
            !above_zero(path.width))
            return {};
        const double half = path.width / 2.;
        for (const DrawnPoint &p : path.points)
            if (!storable(p.x, half) || !storable(p.y, half))
                return {};
        for (size_t k = 1; k < path.points.size(); ++k)
            if (has_box(path.points[k - 1], path.points[k]))
                ++boxes;
        prisms += path.points.size() - (path.continues ? 1 : 0);
        if (boxes * BOX_TRIANGLES + prisms * PRISM_TRIANGLES > DRAWN_MESH_MAX_TRIANGLES)
            return {};
    }

    DrawnMesh mesh;
    mesh.boxes = boxes;
    mesh.vertices.reserve(boxes * BOX_VERTICES + prisms * PRISM_VERTICES);
    mesh.triangles.reserve(boxes * BOX_TRIANGLES + prisms * PRISM_TRIANGLES);

    // The boxes of every path first, then the prisms
    for (const DrawnPath &path : pattern.paths)
    {
        const size_t layer = static_cast<size_t>(path.layer);
        for (size_t k = 1; k < path.points.size(); ++k)
            if (has_box(path.points[k - 1], path.points[k]))
                add_box(mesh, path.points[k - 1], path.points[k], path.width / 2., undersides[layer],
                        undersides[layer + 1]);
    }
    for (const DrawnPath &path : pattern.paths)
    {
        const size_t layer = static_cast<size_t>(path.layer);
        // The first point of a path that continues is the last point of the path before it
        for (size_t k = path.continues ? 1 : 0; k < path.points.size(); ++k)
            add_prism(mesh, path.points[k], path.width / 2., undersides[layer], undersides[layer + 1]);
    }
    return mesh;
}

} // namespace Luminary
