///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <functional>
#include <vector>

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary
{

// One support layer as the hole fill sees it.
struct BaobabHoleSlab
{
    coordf_t bottom_z, print_z;
    Polygons polygons;
};

// Where a kept hole's shaft starts: under a hole of an interface layer, beside the outside outline
// of an interface level or of the layer above, or under a hole the object pierces. Recorded, never tested.
enum class BaobabHoleTop
{
    Hole,
    Outline,
    Object
};

// How a kept hole's shaft ends one layer down: its void joins the outside of the support, or
// polygon of the layer below lies under it. Recorded, never tested.
enum class BaobabShaftEnd
{
    Bay,
    Floor
};

struct BaobabHoleCounts
{
    size_t kept_object = 0, kept_open = 0, kept_level = 0, kept_small = 0, sealed = 0, too_small = 0;
    size_t ends_bay = 0, ends_floor = 0;
    // Holes this pass filled that open into a hole kept on the layer above. 0 whenever the rule holds.
    size_t shaft_sealed = 0;
};

enum class BaobabHoleRecordKind
{
    Hole,
    End,
    ShaftSealed,
    Unwalled
};
enum class BaobabHoleVerdict
{
    Object,
    Open,
    SmallKept,
    TooSmall
};
enum class BaobabUnwalledCause
{
    Material,
    Filled
};

// One [BAOBAB-HOLE] record: a hole that is not plainly sealed, a shaft end, a filled hole the guard
// counts, or an unwalled interface hole. A member its kind does not use keeps its default.
struct BaobabHoleRecord
{
    BaobabHoleRecordKind kind = BaobabHoleRecordKind::Hole;
    // Index into base. Hole and ShaftSealed: the hole's layer. End: the layer the shaft does not
    // reach. Unwalled: the base layer the interface hole rests on.
    size_t layer = 0;
    // Hole and ShaftSealed: the hole's void. End: the void of the kept hole that ends. Unwalled: the
    // interface hole. A void with base standing in it is a contour with holes.
    ExPolygons region;
    BoundingBox box;                                           // of region
    Point at;                                                  // centroid of the hole's contour
    BaobabHoleVerdict verdict = BaobabHoleVerdict::Open;       // Hole
    BaobabHoleTop top = BaobabHoleTop::Outline;                // Hole
    BaobabShaftEnd end = BaobabShaftEnd::Floor;                // End
    BaobabUnwalledCause cause = BaobabUnwalledCause::Material; // Unwalled
    // Areas, in scaled units squared.
    double void_area = 0.;    // Hole, End, ShaftSealed: the area of region
    double open_area = 0.;    // Hole: the part of the void that is open above
    double under_area = 0.;   // ShaftSealed: step 3's measure
    double area = 0.;         // Unwalled: the interface hole
    double covered_area = 0.; // Unwalled: the base under it
    double filled_area = 0.;  // Unwalled: the part of covered_area inside filled[layer]
};

// Decides every hole of every base layer, top down. base does not descend in z and holds one slab per base
// layer, a layer with no polygons included; a slab is rewritten only where one of its holes was
// filled. interfaces are the interface layers as they print, in any order. object_at(i) is the
// object standing at base layer i (may be empty). It is called at most once per layer, and only
// for a layer that has a hole. filled is resized to base.size(), and filled[i] receives the holes
// of base layer i that were filled. log, when given, receives one record per hole that is not
// plainly sealed, one per shaft end and one per hole the guard counts.
BaobabHoleCounts baobab_decide_base_holes(std::vector<BaobabHoleSlab> &base,
                                          const std::vector<BaobabHoleSlab> &interfaces,
                                          const std::function<Polygons(size_t)> &object_at, coord_t bead,
                                          std::vector<Polygons> &filled, std::vector<BaobabHoleRecord> *log = nullptr);

// Counts the holes of the interface that have base under them on the base layer they rest on, so no
// wall loop runs along that part of their edge. Reads the layers it is given and decides nothing.
// base and filled are indexed as in the decision. filled names the cause: base that lies in a hole
// the decision filled, or base the canopy drew.
size_t baobab_count_unwalled_holes(const std::vector<BaobabHoleSlab> &base,
                                   const std::vector<BaobabHoleSlab> &interfaces, const std::vector<Polygons> &filled,
                                   coord_t bead, std::vector<BaobabHoleRecord> *log = nullptr);

// What a canopy slice loses to positive slicing: the holes of the ring's own pieces, less any piece
// of the ring standing inside one. A piece under min_area is left out.
Polygons baobab_ring_holes(const Polygons &ring_polygons, double min_area);

} // namespace Luminary
