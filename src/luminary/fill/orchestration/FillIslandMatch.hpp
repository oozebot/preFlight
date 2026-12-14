///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <cstdint>

#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"

namespace Luminary
{

// How one island takes one SurfaceFill.
enum class IslandFillMatch : unsigned char
{
    Skip,   // the fill has no region: no island takes it
    Own,    // the island's fill is composite, or the fill is filed under the island's fill region
    Rematch // the fill is filed under another region: the island's fill region generates and stores it
};

struct IslandFillAssignment
{
    IslandFillMatch match;
    uint32_t region_id; // the region that generates and stores the extrusions; 0 with Skip
};

// fill_region_id is SurfaceFill::region_id, size_t(-1) when the fill was created without a region.
IslandFillAssignment assign_fill_to_island(size_t fill_region_id, uint32_t island_fill_region_id,
                                           bool island_fill_composite);

// The expolygons whose box meets the given box, in their order. boxes[i] is the box of expolygons[i].
// Boxes that only touch meet.
ExPolygons expolygons_meeting_box(const ExPolygons &expolygons, const BoundingBoxes &boxes, const BoundingBox &box);

// What an island takes of a fill filed under another region: the part inside the island's slice and
// inside its fill area. slice_area receives the area of the part inside the slice alone, in the units
// of ExPolygon::area() (scaled coordinates squared).
ExPolygons rematch_geometry(const ExPolygons &fill, const ExPolygon &island_slice, const ExPolygons &island_fill_area,
                            double &slice_area);

} // namespace Luminary
