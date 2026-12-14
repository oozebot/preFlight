///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2021 Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <vector>

#include "luminary/geometry/contours/Polygon.hpp" // Polygons is an alias, so the definition has to be visible here.
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp" // The return type, returned by value.
#include "luminary/layer/print/PrintBase.hpp"                        // PrintTryCancel is taken by value.
#include "luminary/geometry/contours/ExPolygon.hpp"                  // ExPolygons is returned by value.

namespace Luminary
{

class Print;

// Produce brim lines around those objects, that have the brim enabled.
// Collect islands_area to be merged into the final 1st layer convex hull.
ExtrusionEntityCollection make_brim(const Print &print, PrintTryCancel try_cancel, Polygons &islands_area);

// The inner brim of a hole with nothing inside it: a band of whole brim lines along the hole wall, the brim
// separation away from it. hole is counter-clockwise; brim_separation and spacing are scaled. Empty for no
// whole line; the whole hole, less the separation, when the band is wider than the hole.
ExPolygons innermost_hole_brim_band(const Polygon &hole, float brim_separation, size_t loops, float spacing);

// One first-layer island of one instance, placed on the plate, with the two offsets the regular inner brim
// reads. The caller makes each offset once per object island and translates it per instance. An island is pooled
// when grown is not empty (an inner brim type with a width of at least one whole line).
struct InnerBrimIsland
{
    ExPolygons solid; // the island grown by its object's brim separation
    ExPolygons grown; // grown by separation and inner brim width in whole lines; empty when not pooled
    Polygons holes;   // the island's holes, counter-clockwise; read only when pooled
};

struct InnerBrimCounts
{
    size_t cut_objects = 0;    // islands not pooled whose solid met the pooled region and was cut out of it
    size_t foreign_growth = 0; // pieces removed: growth that reached a pocket its island does not border
};

// The regions of the inner brim on a plate with no ear or painted object. The pooled region is the pooled growths
// less the pooled solids, inside the pooled holes. Every other solid that meets it is cut out of it. A pocket is a
// hole of the union of the solids less the outlines standing directly in it; in every pocket, the growth of a
// pooled island that does not border the pocket is removed, except where the growth of one that does covers it.
ExPolygons regular_inner_brim_regions(const std::vector<InnerBrimIsland> &islands, InnerBrimCounts *counts = nullptr);

} // namespace Luminary
