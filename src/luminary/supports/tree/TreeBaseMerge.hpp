///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>

#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary::FFFTreeSupport
{

// The fuse distance. Flush boundaries are grown by it so their union is one outline with no slit,
// and it is the margin of the region an absorbed island is clipped out of its own layer with. It
// stays far below half an extrusion width, which is how deep an island's own wall loops sit.
// Safe range 0.005 to 0.05 mm.
inline constexpr double tree_base_fuse_mm = 0.02;
inline constexpr coord_t tree_base_fuse = scaled<coord_t>(tree_base_fuse_mm);

struct TreeBaseMerge
{
    // The base with every joined island unioned in.
    Polygons base;
    // The joined islands grown by the fuse distance: the region that leaves the earlier layer.
    ExPolygons absorbed;
    // The islands not joined, as passed in.
    ExPolygons kept;
    // Islands that touch the base only through a neck narrower than min_neck. They are in kept.
    size_t rejected_neck = 0;
};

// Merges the tree islands an earlier support pass drew on a layer into the base a later tree pass
// assembled for the same layer, so the two print as one outline instead of as loops side by side.
// An island is joined when, grown by fuse, it overlaps the base, and one piece of their union
// inset by min_neck / 2 reaches both the island and the base: the connection is then at least
// min_neck wide, so a wall generator draws the two as one loop and the island is not left as a
// loop too short to print. Each island is decided on its own, in input order. Every other island
// is returned in kept. With no island joined the base comes back as the same polygons, not
// re-unioned.
TreeBaseMerge merge_tree_base(const Polygons &base, const ExPolygons &prior_islands, coord_t fuse, coord_t min_neck);

} // namespace Luminary::FFFTreeSupport
