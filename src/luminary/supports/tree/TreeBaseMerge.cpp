///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "TreeBaseMerge.hpp"

#include <utility>

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"

namespace Luminary::FFFTreeSupport
{

namespace
{
// Whether the island and the base stay connected once their union is inset by half the minimum
// neck: one piece of the inset then covers part of both. `grown` is the island grown by the fuse
// distance, which is what turns a flush boundary into an overlap.
bool connected_through_neck(const Polygons &base, const ExPolygon &island, const ExPolygons &grown, coord_t min_neck)
{
    const ExPolygons inset = offset_ex(union_ex(base, grown), -0.5f * float(min_neck));
    for (const ExPolygon &piece : inset)
        if (!intersection(piece, island).empty() && !intersection(base, piece).empty())
            return true;
    return false;
}
} // namespace

TreeBaseMerge merge_tree_base(const Polygons &base, const ExPolygons &prior_islands, coord_t fuse, coord_t min_neck)
{
    TreeBaseMerge result;
    result.kept.reserve(prior_islands.size());
    for (const ExPolygon &island : prior_islands)
    {
        ExPolygons grown;
        if (!base.empty())
            grown = offset_ex(island, float(fuse));
        if (grown.empty() || intersection(grown, base).empty())
        {
            // Not in contact with the base.
            result.kept.emplace_back(island);
            continue;
        }

        // The join decision.
        const bool joined = connected_through_neck(base, island, grown, min_neck);

        if (!joined)
        {
            result.kept.emplace_back(island);
            ++result.rejected_neck;
            continue;
        }
        append(result.absorbed, std::move(grown));
    }

    if (result.absorbed.empty())
        result.base = base;
    else
        result.base = union_(base, to_polygons(result.absorbed));
    return result;
}

} // namespace Luminary::FFFTreeSupport
