///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2023 Tomáš Mészáros @tamasmeszaros
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <type_traits>

#include <luminary/arrange/packing/NFPArrangeItemTraits.hpp>
#include <luminary/arrange/packing/Beds.hpp>
#include <luminary/arrange/packing/DataStoreTraits.hpp>
#include <luminary/core/diagnostics/DebugCounters.hpp>

namespace Luminary
{
namespace arr2
{

// Every instantiation of find_initial_position counts here, so the counter has one registration site
inline void count_irregular_bed_off_center()
{
    DBG_COUNT_LOAD("ARRANGE_IRREGULAR_BED_OFF_CENTER");
}

template<class Itm, class Bed, class Context>
bool find_initial_position(Itm &itm, const Vec2crd &sink, const Bed &bed, const Context &packing_context)
{
    bool ret = false;

    if constexpr (std::is_convertible_v<Bed, RectangleBed> || std::is_convertible_v<Bed, InfiniteBed> ||
                  std::is_convertible_v<Bed, CircleBed>)
    {
        if (all_items_range(packing_context).empty())
        {
            auto rotations = allowed_rotations(itm);
            set_rotation(itm, 0.);
            auto chull = envelope_convex_hull(itm);

            for (double rot : rotations)
            {
                auto chullcpy = chull;
                chullcpy.rotate(rot);
                auto bbitm = bounding_box(chullcpy);

                Vec2crd cb = sink;
                Vec2crd ci = bbitm.center();

                Vec2crd d = cb - ci;
                bbitm.translate(d);

                if (bounding_box(bed).contains(bbitm))
                {
                    rotate(itm, rot);
                    translate(itm, d);
                    ret = true;
                    break;
                }
            }
        }
    }
    else if constexpr (std::is_convertible_v<Bed, IrregularBed>)
    {
        // The packer tries positions only along the edge of the free area, so on an empty bed of any
        // other outline the first item would land against the edge nearest the sink. Put it at the sink
        // when its hull fits wholly inside the outline there.
        if (all_items_range(packing_context).empty())
        {
            const ExPolygons &outline = static_cast<const IrregularBed &>(bed).poly;
            auto rotations = allowed_rotations(itm);
            set_rotation(itm, 0.);
            auto chull = envelope_convex_hull(itm);

            for (double rot : rotations)
            {
                auto placed = chull;
                placed.rotate(rot);
                Vec2crd d = sink - bounding_box(placed).center();
                placed.translate(d);

                if (diff_ex(placed, outline).empty())
                {
                    rotate(itm, rot);
                    translate(itm, d);
                    ret = true;
                    break;
                }
            }

            // The hull crosses the outline at the sink at every allowed rotation (a notch, or a sink
            // outside the bed); the packer places the item. This also runs in the arranger's trial that
            // packs each item alone on an empty bed, so it counts once per item there.
            if (!ret)
                count_irregular_bed_off_center();
        }
    }

    return ret;
}

template<class ArrItem>
std::optional<Vec2crd> get_gravity_sink(const ArrItem &itm)
{
    constexpr const char *SinkKey = "sink";

    std::optional<Vec2crd> ret;

    auto ptr = get_data<Vec2crd>(itm, SinkKey);

    if (ptr)
        ret = *ptr;

    return ret;
}

template<class ArrItem>
bool is_wipe_tower(const ArrItem &itm)
{
    constexpr const char *Key = "is_wipe_tower";

    return has_key(itm, Key);
}

} // namespace arr2
} // namespace Luminary
