///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace Luminary
{

// The beads of a pattern as triangles, for a view. It is never sliced.
struct DrawnMesh
{
    std::vector<std::array<float, 3>> vertices; // mm, about the pattern's origin; z 0 is under the first layer
    std::vector<std::array<int, 3>> triangles;  // counter-clockwise seen from outside
    size_t boxes = 0;                           // the first 8 * boxes vertices are the segments' boxes
};

inline constexpr size_t DRAWN_MESH_MAX_TRIANGLES = 2000000;

// One box per segment of every path, in the order of the paths: between the segment's two points, as
// wide as the path, from the underside of its layer to its top. Eight vertices and twelve triangles
// a segment: four about its first point, then four about its second, each four left low, right low,
// right high, left high as seen along the segment; a segment shorter than 1e-6 mm gives none. Behind
// the boxes, one prism of eight sides per point of a path, as wide as the path, on its layer, a corner
// on +X; the first point of a path that continues has none. Sixteen vertices and twenty-eight
// triangles a point. Empty for a refused pattern, for one with a path of fewer than two points, a
// layer outside its heights, a width or a height that is not above 0 or a number that is not finite,
// and for one that would take more than DRAWN_MESH_MAX_TRIANGLES. All of these are tested before a
// vertex is stored.
DrawnMesh drawn_pattern_mesh(const DrawnPattern &pattern);

} // namespace Luminary
