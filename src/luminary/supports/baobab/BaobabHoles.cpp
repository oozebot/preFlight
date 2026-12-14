///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "BaobabHoles.hpp"

#include <algorithm>
#include <cassert>
#include <utility>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/supports/baobab/BaobabSupport.hpp"

namespace Luminary
{

namespace
{
// The least area the rule counts: one bead square.
double bead_square(const coord_t bead)
{
    return sqr(double(bead));
}

// The least void that starts a shaft of its own: a square as wide as the base's wall loops.
double shaft_floor(const coord_t bead)
{
    return sqr(double(Baobab::wall_count) * double(bead));
}

// The region a hole encloses, wound as a contour.
Polygon hole_region(const Polygon &hole)
{
    Polygon region = hole;
    region.reverse();
    return region;
}

// Every piece of polys with its holes filled.
Polygons outline_of(const Polygons &polys)
{
    Polygons out;
    for (ExPolygon &piece : union_ex(polys))
        out.emplace_back(std::move(piece.contour));
    return out;
}

// The holes of polys, each as the region it encloses.
Polygons holes_of(const Polygons &polys)
{
    Polygons out;
    for (const ExPolygon &piece : union_ex(polys))
        for (const Polygon &hole : piece.holes)
            out.emplace_back(hole_region(hole));
    return out;
}

// The area two sets share, in scaled units squared.
double overlap_area(const Polygons &a, const Polygons &b)
{
    if (a.empty() || b.empty())
        return 0.;
    return area(intersection(a, b));
}

// A slab rests on the highest base layer whose top is at or below its bottom, found by z since the
// arrays are compacted. The top base layer takes slabs up to one more layer of its own height; a
// slab above that lies on other slabs and rests on no base layer.
bool rests_on(const std::vector<BaobabHoleSlab> &base, const size_t b, const BaobabHoleSlab &slab)
{
    const BaobabHoleSlab &layer = base[b];
    const coordf_t next = b + 1 < base.size() ? base[b + 1].print_z : layer.print_z + (layer.print_z - layer.bottom_z);
    return slab.bottom_z >= layer.print_z - EPSILON && slab.bottom_z < next - EPSILON;
}

// The interface slabs resting on each base layer.
std::vector<std::vector<const BaobabHoleSlab *>> resting_slabs(const std::vector<BaobabHoleSlab> &base,
                                                               const std::vector<BaobabHoleSlab> &interfaces)
{
    std::vector<std::vector<const BaobabHoleSlab *>> resting(base.size());
    for (const BaobabHoleSlab &slab : interfaces)
        for (size_t b = 0; b < base.size(); ++b)
            if (rests_on(base, b, slab))
                resting[b].push_back(&slab);
    return resting;
}

// A slab whose z span overlaps the base layer's stands on that layer's own layer.
bool on_own_layer(const BaobabHoleSlab &layer, const BaobabHoleSlab &slab)
{
    return std::min(layer.print_z, slab.print_z) - std::max(layer.bottom_z, slab.bottom_z) > EPSILON;
}

// What the slabs resting on one base layer cover. Slabs whose spans overlap are one level and cover
// together. A connected piece of a slab stands on another slab when its bottom is at or above the
// other's top and a bead square or more of it lies over the other's polygons; inside the other's
// outline such a piece is no cover, and the lower slab alone covers there, holes and all.
Polygons resting_cover(const std::vector<const BaobabHoleSlab *> &resting, const double bead_sq)
{
    Polygons cover;
    for (const BaobabHoleSlab *slab : resting)
        for (const ExPolygon &piece : union_ex(slab->polygons))
        {
            const Polygons piece_polys = to_polygons(piece);
            Polygons under;
            for (const BaobabHoleSlab *other : resting)
                if (other != slab && slab->bottom_z >= other->print_z - EPSILON &&
                    overlap_area(piece_polys, other->polygons) >= bead_sq)
                    polygons_append(under, outline_of(other->polygons));
            polygons_append(cover, under.empty() ? piece_polys : diff(piece_polys, under));
        }
    return union_(cover);
}

// A hole kept on a base layer, as the layer below reads it.
struct KeptHole
{
    ExPolygons void_ex;
    Polygons void_polys;
    Point at;
    BaobabHoleTop top;
    bool by_object;
};

// A hole the decision filled, with what the guard reads of it.
struct FilledHole
{
    ExPolygons void_ex;
    Polygons open;
    Point at;
    double void_area;
};

BaobabHoleRecord make_record(const BaobabHoleRecordKind kind, const size_t layer, const ExPolygons &region,
                             const Point &at)
{
    BaobabHoleRecord out;
    out.kind = kind;
    out.layer = layer;
    out.region = region;
    out.box = get_extents(region);
    out.at = at;
    return out;
}

// Where a kept hole's shaft starts, read from its open part: under a hole of the interface resting on
// its layer, or under a kept hole of the layer above that starts there; else under a hole the object
// pierces, or under a kept hole that starts there; else beside an outline.
BaobabHoleTop shaft_top(const Polygons &open, const Polygons &iface_holes, const Polygons &hole_tops,
                        const Polygons &object_tops, const double bead_sq)
{
    if (overlap_area(open, iface_holes) >= bead_sq || overlap_area(open, hole_tops) >= bead_sq)
        return BaobabHoleTop::Hole;
    if (overlap_area(open, object_tops) >= bead_sq)
        return BaobabHoleTop::Object;
    return BaobabHoleTop::Outline;
}
} // namespace

BaobabHoleCounts baobab_decide_base_holes(std::vector<BaobabHoleSlab> &base,
                                          const std::vector<BaobabHoleSlab> &interfaces,
                                          const std::function<Polygons(size_t)> &object_at, const coord_t bead,
                                          std::vector<Polygons> &filled, std::vector<BaobabHoleRecord> *log)
{
    BaobabHoleCounts counts;
    const double bead_sq = bead_square(bead);
    const double floor_area = shaft_floor(bead);
    const std::vector<std::vector<const BaobabHoleSlab *>> resting = resting_slabs(base, interfaces);

    // The holes kept on the layer above: each one, the union of their voids, and their voids by where
    // their shafts start.
    std::vector<KeptHole> kept_above;
    Polygons kept_union_above;
    Polygons hole_tops_above;
    Polygons object_tops_above;
    filled.assign(base.size(), Polygons());
    for (size_t L = base.size(); L-- > 0;)
    {
        BaobabHoleSlab &layer = base[L];
        Polygons &filled_here = filled[L];
        std::vector<KeptHole> kept_here;
        std::vector<FilledHole> filled_holes;
        if (!layer.polygons.empty())
        {
            bool prepared = false;
            Polygons object_here;
            Polygons cover;
            Polygons iface_holes;
            // Decides one hole; true when it is filled.
            auto decide = [&](const Polygon &hole)
            {
                const Polygon region = hole_region(hole);
                const Polygons region_polys{region};
                // The void: the hole less any base standing in it. A hole of an island standing in it
                // stays part of it, so a hole round a kept hole is kept too and is never erased round it.
                const ExPolygons void_ex = diff_ex(region_polys, layer.polygons);
                const Polygons void_polys = to_polygons(void_ex);
                const double void_area = area(void_ex);
                // The part of the void open above.
                const Polygons open = diff(void_polys, cover);
                const double open_area = area(open);
                const Point at = region.centroid();
                auto record = [&](const BaobabHoleVerdict verdict, const BaobabHoleTop top)
                {
                    if (log == nullptr)
                        return;
                    BaobabHoleRecord out = make_record(BaobabHoleRecordKind::Hole, L, void_ex, at);
                    out.verdict = verdict;
                    out.top = top;
                    out.void_area = void_area;
                    out.open_area = open_area;
                    log->push_back(std::move(out));
                };
                auto keep = [&](const BaobabHoleVerdict verdict, const BaobabHoleTop top)
                {
                    ++counts.kept_open;
                    if (verdict == BaobabHoleVerdict::SmallKept)
                        ++counts.kept_small;
                    if (top != BaobabHoleTop::Hole)
                        ++counts.kept_level;
                    kept_here.push_back(KeptHole{void_ex, void_polys, at, top, false});
                    record(verdict, top);
                };
                auto fill = [&]()
                {
                    filled_here.push_back(region);
                    filled_holes.push_back(FilledHole{void_ex, open, at, void_area});
                };
                // 1: the object pierces it, whatever stands over it.
                if (!object_here.empty() && !intersection(region_polys, object_here).empty())
                {
                    ++counts.kept_object;
                    kept_here.push_back(KeptHole{void_ex, void_polys, at, BaobabHoleTop::Object, true});
                    record(BaobabHoleVerdict::Object, BaobabHoleTop::Object);
                    return false;
                }
                // 2: under a bead square of it is open above, so the support over it seals it.
                if (open_area < bead_sq)
                {
                    ++counts.sealed;
                    fill();
                    return true;
                }
                const BaobabHoleTop top = shaft_top(open, iface_holes, hole_tops_above, object_tops_above, bead_sq);
                // 3: it opens into a hole kept on the layer above, so it carries that hole's loops.
                if (overlap_area(open, kept_union_above) >= bead_sq)
                {
                    keep(void_area < floor_area ? BaobabHoleVerdict::SmallKept : BaobabHoleVerdict::Open, top);
                    return false;
                }
                // 4: a void this small would be more wall than hole.
                if (void_area < floor_area)
                {
                    ++counts.too_small;
                    fill();
                    record(BaobabHoleVerdict::TooSmall, top);
                    return true;
                }
                // 5: it starts a shaft of its own.
                keep(BaobabHoleVerdict::Open, top);
                return false;
            };
            // Every test runs on copies. The layer is written back as its own union with the filled
            // holes erased, and only when a hole was filled, so a layer with none keeps its points.
            ExPolygons expolys = union_ex(layer.polygons);
            bool removed = false;
            for (ExPolygon &expoly : expolys)
            {
                if (expoly.holes.empty())
                    continue;
                if (!prepared)
                {
                    prepared = true;
                    if (object_at)
                        object_here = object_at(L);
                    // Inside the outline of the interface resting here that interface alone covers;
                    // outside it the base of the layer above as decided: a filled hole covers, a kept
                    // hole does not.
                    const Polygons iface_cover = resting_cover(resting[L], bead_sq);
                    Polygons iface_outline;
                    for (const ExPolygon &piece : union_ex(iface_cover))
                    {
                        iface_outline.emplace_back(piece.contour);
                        for (const Polygon &hole : piece.holes)
                            iface_holes.emplace_back(hole_region(hole));
                    }
                    cover = iface_cover;
                    if (L + 1 < base.size())
                        polygons_append(cover, diff(base[L + 1].polygons, iface_outline));
                }
                const size_t holes_before = expoly.holes.size();
                expoly.holes.erase(std::remove_if(expoly.holes.begin(), expoly.holes.end(), decide),
                                   expoly.holes.end());
                removed = removed || expoly.holes.size() != holes_before;
            }
            if (removed)
                layer.polygons = to_polygons(std::move(expolys));
        }
        // The voids kept here, by any step: what the layer below opens into and what a shaft above
        // continues into.
        Polygons kept_union_here;
        for (const KeptHole &kept : kept_here)
            polygons_append(kept_union_here, kept.void_polys);
        // The guard: a hole filled here that opens into a hole kept on the layer above, by step 3's own
        // measure. The rule keeps such a hole, so with the steps in order it never counts.
        for (const FilledHole &hole : filled_holes)
        {
            const double under = overlap_area(hole.open, kept_union_above);
            if (under < bead_sq)
                continue;
            ++counts.shaft_sealed;
            if (log != nullptr)
            {
                BaobabHoleRecord out = make_record(BaobabHoleRecordKind::ShaftSealed, L, hole.void_ex, hole.at);
                out.void_area = hole.void_area;
                out.under_area = under;
                log->push_back(std::move(out));
            }
        }
        // Shaft ends: a hole the rule kept on the layer above that continues into no hole kept here. A
        // bay when a bead square of its void lies over no polygon of this layer as decided, else a floor.
        for (const KeptHole &kept : kept_above)
        {
            if (kept.by_object || overlap_area(kept.void_polys, kept_union_here) >= bead_sq)
                continue;
            const bool bay = area(diff(kept.void_polys, layer.polygons)) >= bead_sq;
            if (bay)
                ++counts.ends_bay;
            else
                ++counts.ends_floor;
            if (log != nullptr)
            {
                BaobabHoleRecord out = make_record(BaobabHoleRecordKind::End, L, kept.void_ex, kept.at);
                out.end = bay ? BaobabShaftEnd::Bay : BaobabShaftEnd::Floor;
                out.void_area = area(kept.void_ex);
                log->push_back(std::move(out));
            }
        }
        // What the layer below reads of this one.
        hole_tops_above.clear();
        object_tops_above.clear();
        for (const KeptHole &kept : kept_here)
        {
            if (kept.top == BaobabHoleTop::Hole)
                polygons_append(hole_tops_above, kept.void_polys);
            else if (kept.top == BaobabHoleTop::Object)
                polygons_append(object_tops_above, kept.void_polys);
        }
        kept_union_above = std::move(kept_union_here);
        kept_above = std::move(kept_here);
    }
    return counts;
}

size_t baobab_count_unwalled_holes(const std::vector<BaobabHoleSlab> &base,
                                   const std::vector<BaobabHoleSlab> &interfaces, const std::vector<Polygons> &filled,
                                   const coord_t bead, std::vector<BaobabHoleRecord> *log)
{
    assert(filled.size() == base.size());
    const double bead_sq = bead_square(bead);
    const double floor_area = shaft_floor(bead);
    const std::vector<std::vector<const BaobabHoleSlab *>> resting = resting_slabs(base, interfaces);
    const Polygons no_filled;
    size_t count = 0;
    for (size_t b = 0; b < base.size(); ++b)
    {
        if (resting[b].empty())
            continue;
        const Polygons cover = resting_cover(resting[b], bead_sq);
        const Polygons cover_holes = holes_of(cover);
        if (cover_holes.empty())
            continue;
        // The outlines of the slabs standing on this layer's own layer: a hole inside them is that
        // slab's own region, and base inside them is not under the hole.
        Polygons own;
        for (const BaobabHoleSlab &slab : interfaces)
            if (on_own_layer(base[b], slab))
                polygons_append(own, outline_of(slab.polygons));
        const Polygons material = own.empty() ? base[b].polygons : diff(base[b].polygons, own);
        // filled is read only within its own length.
        const Polygons &filled_here = b < filled.size() ? filled[b] : no_filled;
        for (const Polygon &hole : cover_holes)
        {
            // The hole less every piece of the cover standing in it: base under such a piece is under
            // the interface. A hole of that piece is a hole of the cover and is read on its own.
            const Polygons standing = outline_of(intersection(Polygons{hole}, cover));
            const ExPolygons hole_ex = standing.empty() ? ExPolygons{ExPolygon(hole)}
                                                        : diff_ex(Polygons{hole}, standing);
            const Polygons hole_polys = to_polygons(hole_ex);
            const double hole_area = area(hole_ex);
            if (hole_area < floor_area)
                continue;
            if (area(own.empty() ? hole_polys : diff(hole_polys, own)) < bead_sq)
                continue;
            const Polygons covered = intersection(hole_polys, material);
            const double covered_area = area(covered);
            if (covered_area < floor_area)
                continue;
            const double filled_area = overlap_area(covered, filled_here);
            ++count;
            if (log != nullptr)
            {
                BaobabHoleRecord out = make_record(BaobabHoleRecordKind::Unwalled, b, hole_ex, hole.centroid());
                out.cause = filled_area >= floor_area ? BaobabUnwalledCause::Filled : BaobabUnwalledCause::Material;
                out.area = hole_area;
                out.covered_area = covered_area;
                out.filled_area = filled_area;
                log->push_back(std::move(out));
            }
        }
    }
    return count;
}

Polygons baobab_ring_holes(const Polygons &ring_polygons, const double min_area)
{
    const Polygons holes = holes_of(ring_polygons);
    if (holes.empty())
        return {};
    // A piece is measured net of the ring's material inside it.
    Polygons out;
    for (ExPolygon &piece : diff_ex(holes, ring_polygons))
        if (piece.area() >= min_area)
            polygons_append(out, std::move(piece));
    return out;
}

} // namespace Luminary
