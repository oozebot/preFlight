///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2019 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas, David Kocík @kocikdav
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ExtrusionOrder.hpp"

#include <algorithm>
#include <cassert>
#include <cinttypes>

#include "luminary/gcode/emit/path/SmoothPath.hpp"
#include "luminary/toolpath/ordering/ShortestPath.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp"
#include "luminary/toolpath/extrusion/ExtrusionRole.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/gcode/wipe_tower/WipeTowerIntegration.hpp"
#include "luminary/toolpath/arc_welder/ArcWelder.hpp"
#include "luminary/layer/region/LayerRegion.hpp"
#include "luminary/layer/print/Print.hpp"

namespace Luminary::GCode::ExtrusionOrder
{

bool is_overriden(const ExtrusionEntityCollection &eec, const LayerTools &layer_tools, const std::size_t instance_id)
{
    return layer_tools.wiping_extrusions().get_extruder_override(&eec, instance_id) > -1;
}

int get_extruder_id(const ExtrusionEntityCollection &eec, const LayerTools &layer_tools, const PrintRegion &region,
                    const std::size_t instance_id)
{
    if (is_overriden(eec, layer_tools, instance_id))
    {
        return layer_tools.wiping_extrusions().get_extruder_override(&eec, instance_id);
    }

    const int extruder_id = layer_tools.extruder(eec, region);
    if (!layer_tools.has_extruder(extruder_id))
    {
        // Extruder is not in layer_tools - we'll print it by last extruder on this layer (could
        // happen e.g. when a wiping object is taller than others - dontcare extruders are
        // eradicated from layer_tools)
        return layer_tools.extruders.back();
    }
    return extruder_id;
}

Point get_gcode_point(const InstancePoint &point, const Point &offset)
{
    return point.local_point + offset;
}

InstancePoint get_instance_point(const Point &point, const Point &offset)
{
    return {point - offset};
}

std::optional<Point> get_gcode_point(const std::optional<InstancePoint> &point, const Point &offset)
{
    if (point)
    {
        return get_gcode_point(*point, offset);
    }
    return std::nullopt;
}

std::optional<InstancePoint> get_instance_point(const std::optional<Point> &point, const Point &offset)
{
    if (point)
    {
        return get_instance_point(*point, offset);
    }
    return std::nullopt;
}

using ExtractEntityPredicate = std::function<bool(const ExtrusionEntityCollection &, const PrintRegion &)>;

ExtrusionEntitiesPtr extract_infill_extrusions(const PrintRegion &region, const ExtrusionEntityCollection &fills,
                                               const LayerExtrusionRanges::const_iterator &begin,
                                               const LayerExtrusionRanges::const_iterator &end,
                                               const ExtractEntityPredicate &should_pick_extrusion)
{
    ExtrusionEntitiesPtr result;
    for (auto it = begin; it != end; ++it)
    {
        assert(it->region() == begin->region());
        const LayerExtrusionRange &range{*it};
        for (uint32_t fill_id : range)
        {
            assert(dynamic_cast<ExtrusionEntityCollection *>(fills.entities[fill_id]));

            auto *eec{static_cast<ExtrusionEntityCollection *>(fills.entities[fill_id])};
            if (eec == nullptr || eec->empty() || !should_pick_extrusion(*eec, region))
            {
                continue;
            }

            if (eec->can_reverse())
            {
                // Flatten the infill collection for better path planning.
                for (auto *ee : eec->entities)
                {
                    result.emplace_back(ee);
                }
            }
            else
            {
                result.emplace_back(eec);
            }
        }
    }
    return result;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const SmoothPath &path);

std::vector<Perimeter> extract_perimeter_extrusions(const Print &print, const Layer &layer, const LayerIsland &island,
                                                    const ExtractEntityPredicate &should_pick_extrusion,
                                                    const unsigned extruder_id, const Point &offset,
                                                    std::optional<Point> &previous_position,
                                                    const PathSmoothingFunction &smooth_path)
{
    std::vector<Perimeter> result;

    const LayerRegion &layerm = *layer.get_region(island.perimeters.region());
    const PrintRegion &region = print.get_print_region(layerm.region().print_region_id());

    for (uint32_t perimeter_id : island.perimeters)
    {
        // Extrusions inside islands are expected to be ordered already.
        // Don't reorder them.
        assert(dynamic_cast<ExtrusionEntityCollection *>(layerm.perimeters().entities[perimeter_id]));
        auto *eec = static_cast<ExtrusionEntityCollection *>(layerm.perimeters().entities[perimeter_id]);
        if (eec == nullptr || eec->empty() || !should_pick_extrusion(*eec, region))
        {
            continue;
        }

        // An extra overhang perimeter ring: a raw, exactly closed path preceding the island's
        // loops, with a seam baked in at slicing time.
        auto as_extra_ring = [](ExtrusionEntity *e) -> ExtrusionPath *
        {
            auto *p = dynamic_cast<ExtrusionPath *>(e);
            return (p != nullptr && p->role() == ExtrusionRole::OverhangPerimeter && p->polyline.size() > 3 &&
                    p->first_point() == p->last_point())
                       ? p
                       : nullptr;
        };

        // Single-entity processing, shared by the generic flow and by entities that sit between
        // an extras run and its seam-authority loop.
        auto process_entity = [&](ExtrusionEntity *entity)
        {
            std::optional<InstancePoint> last_position{get_instance_point(previous_position, offset)};
            bool reverse_loop{false};
            if (auto loop = dynamic_cast<const ExtrusionLoop *>(entity))
            {
                const bool is_hole = loop->is_clockwise();
                reverse_loop = print.config().prefer_clockwise_movements ? !is_hole : is_hole;
            }
            auto [path, wipe_offset]{smooth_path(&layer, &region, ExtrusionEntityReference{*entity, reverse_loop},
                                                 extruder_id, last_position)};
            previous_position = get_gcode_point(last_position, offset);
            if (!path.empty())
            {
                result.push_back(Perimeter{std::move(path), reverse_loop, entity, wipe_offset});
            }
        };

        const ExtrusionEntitiesPtr &entities = eec->entities;
        for (size_t entity_idx = 0; entity_idx < entities.size(); ++entity_idx)
        {
            ExtrusionEntity *ee = entities[entity_idx];
            if (ee == nullptr)
                continue;

            // A run of extra overhang rings: smooth the island's first following loop early so
            // the seam placer chooses its seam undisturbed, then rotate every ring in the run to
            // start at its vertex nearest that seam. The stack and its perimeter then share one
            // seam position and print without intermediate travels. Entities between the run and
            // the loop (thin walls and similar) keep their order and normal processing.
            if (as_extra_ring(ee) != nullptr)
            {
                size_t run_end = entity_idx;
                while (run_end < entities.size() && as_extra_ring(entities[run_end]) != nullptr)
                    ++run_end;
                size_t loop_idx = run_end;
                while (loop_idx < entities.size() && dynamic_cast<ExtrusionLoop *>(entities[loop_idx]) == nullptr)
                    ++loop_idx;
                if (loop_idx < entities.size())
                {
                    auto *following_loop = static_cast<ExtrusionLoop *>(entities[loop_idx]);
                    const bool loop_is_hole = following_loop->is_clockwise();
                    const bool reverse_loop = print.config().prefer_clockwise_movements ? !loop_is_hole : loop_is_hole;
                    std::optional<InstancePoint> loop_last{get_instance_point(previous_position, offset)};
                    auto [loop_path, loop_wipe_offset]{
                        smooth_path(&layer, &region, ExtrusionEntityReference{*following_loop, reverse_loop},
                                    extruder_id, loop_last)};
                    if (std::optional<Geometry::ArcWelder::Segment> seam = get_first_point(loop_path); seam)
                    {
                        const double fit_resolution = scaled<double>(layer.object()->config().gcode_resolution.value);
                        for (size_t k = entity_idx; k < run_end; ++k)
                        {
                            ExtrusionPath *ring = as_extra_ring(entities[k]);
                            // Rotate a local copy: the stored entity stays untouched, so object
                            // instances, re-export and the address-keyed smooth-path cache need
                            // no reasoning about mutation.
                            Points pts(ring->polyline.points.begin(), std::prev(ring->polyline.points.end()));
                            size_t seam_idx = 0;
                            double min_dist2 = std::numeric_limits<double>::max();
                            for (size_t i = 0; i < pts.size(); ++i)
                                if (double d2 = (pts[i] - seam->point).cast<double>().squaredNorm(); d2 < min_dist2)
                                {
                                    min_dist2 = d2;
                                    seam_idx = i;
                                }
                            std::rotate(pts.begin(), pts.begin() + seam_idx, pts.end());
                            pts.push_back(pts.front());

                            // fit_polyline emits line segments only; it matches the smooth-path
                            // cache because arc output is disabled. If arc output is ever
                            // enabled, rotated rings must gain arc fitting as well.
                            SmoothPath ring_path{
                                SmoothPathElement{ring->attributes(),
                                                  Geometry::ArcWelder::fit_polyline(pts, fit_resolution)}};
                            if (!ring_path.front().path.empty())
                            {
                                previous_position = get_gcode_point(InstancePoint{ring_path.front().path.back().point},
                                                                    offset);
                                result.push_back(Perimeter{std::move(ring_path), false, ring, std::size_t{0}});
                            }
                        }
                        for (size_t k = run_end; k < loop_idx; ++k)
                            if (entities[k] != nullptr)
                                process_entity(entities[k]);
                        previous_position = get_gcode_point(loop_last, offset);
                        if (!loop_path.empty())
                            result.push_back(
                                Perimeter{std::move(loop_path), reverse_loop, following_loop, loop_wipe_offset});
                        entity_idx = loop_idx;
                        continue;
                    }
                }
                // Fallback: the run keeps its slicing-time seams and generic processing.
                dbg_log(DBG_PERIMETERS, layer.print_z, "EXTRAP", "rej reason=%s rings=%zu",
                        loop_idx < entities.size() ? "empty_loop_path" : "no_following_loop", run_end - entity_idx);
                for (size_t k = entity_idx; k < run_end; ++k)
                    if (entities[k] != nullptr)
                        process_entity(entities[k]);
                entity_idx = run_end - 1;
                continue;
            }

            process_entity(ee);
        }
    }

    return result;
}

// Group fills by ExtrusionRole to ensure proper printing order (e.g., interlocking before regular infill)
std::vector<ExtrusionEntityReference> sort_fill_extrusions(const ExtrusionEntitiesPtr &fills, const Point *start_near)
{
    if (fills.empty())
    {
        return {};
    }

    // Group fills by GCodeExtrusionRole for proper ordering
    std::map<GCodeExtrusionRole, ExtrusionEntitiesPtr> fills_by_role;
    for (ExtrusionEntity *fill : fills)
    {
        // A fill of several roles is Mixed, which the role mapping asserts on: it is grouped under None.
        const ExtrusionRole role = fill->role();
        GCodeExtrusionRole gcode_role = role.is_mixed() ? GCodeExtrusionRole::None
                                                        : extrusion_role_to_gcode_extrusion_role(role);
        fills_by_role[gcode_role].push_back(fill);
    }

    // Process each role group in enum order (map automatically sorts by key)
    std::vector<ExtrusionEntityReference> sorted_extrusions;
    const Point *current_position = start_near;
    Point last_point;

    for (auto &[role, role_fills] : fills_by_role)
    {
        // Chain extrusions within this role group for travel optimization
        for (const ExtrusionEntityReference &fill : chain_extrusion_references(role_fills, current_position))
        {
            if (auto *eec = dynamic_cast<const ExtrusionEntityCollection *>(&fill.extrusion_entity()); eec)
            {
                for (const ExtrusionEntityReference &ee :
                     chain_extrusion_references(*eec, current_position, fill.flipped()))
                {
                    sorted_extrusions.push_back(ee);
                    // Update position to end of this extrusion for next chain
                    last_point = ee.extrusion_entity().last_point();
                    current_position = &last_point;
                }
            }
            else
            {
                sorted_extrusions.push_back(fill);
                // Update position to end of this extrusion for next chain
                last_point = fill.extrusion_entity().last_point();
                current_position = &last_point;
            }
        }
    }
    return sorted_extrusions;
}

std::vector<InfillRange> extract_infill_ranges(const Print &print, const Layer &layer, const LayerIsland &island,
                                               const Point &offset, std::optional<Point> &previous_position,
                                               const ExtractEntityPredicate &should_pick_extrusion,
                                               const PathSmoothingFunction &smooth_path, const unsigned extruder_id)
{
    std::vector<InfillRange> result;
    for (auto it = island.fills.begin(); it != island.fills.end();)
    {
        // Gather range of fill ranges with the same region.
        auto it_end = it;
        for (++it_end; it_end != island.fills.end() && it->region() == it_end->region(); ++it_end)
            ;
        const LayerRegion &layerm = *layer.get_region(it->region());
        // PrintObjects own the PrintRegions, thus the pointer to PrintRegion would be unique to a PrintObject, they would not
        // identify the content of PrintRegion accross the whole print uniquely. Translate to a Print specific PrintRegion.
        const PrintRegion &region = print.get_print_region(layerm.region().print_region_id());

        ExtrusionEntitiesPtr extrusions{
            extract_infill_extrusions(region, layerm.fills(), it, it_end, should_pick_extrusion)};

        const std::optional<InstancePoint> previous_instance_point{get_instance_point(previous_position, offset)};
        const Point *start_near{previous_instance_point ? &(previous_instance_point->local_point) : nullptr};
        const ExtrusionEntityReferences sorted_extrusions{sort_fill_extrusions(extrusions, start_near)};

        std::vector<SmoothPath> paths;
        for (const ExtrusionEntityReference &extrusion_reference : sorted_extrusions)
        {
            std::optional<InstancePoint> last_position{get_instance_point(previous_position, offset)};
            auto [path, _]{smooth_path(&layer, &region, extrusion_reference, extruder_id, last_position)};
            if (!path.empty())
            {
                paths.push_back(std::move(path));
            }
            previous_position = get_gcode_point(last_position, offset);
        }
        if (!paths.empty())
        {
            result.push_back({std::move(paths), &region});
        }
        it = it_end;
    }
    return result;
}

// Returns LayerIslands ordered by the shortest distance.
std::vector<std::reference_wrapper<const LayerIsland>> get_ordered_islands(
    const LayerSlice &lslice, const std::optional<Point> &previous_position)
{
    std::vector<std::reference_wrapper<const LayerIsland>> islands_to_order;
    for (const LayerIsland &island : lslice.islands)
    {
        islands_to_order.emplace_back(island);
    }

    chain_and_reorder_layer_islands(islands_to_order,
                                    previous_position.has_value() ? std::addressof(*previous_position) : nullptr);
    return islands_to_order;
}

std::vector<IslandExtrusions> extract_island_extrusions(const LayerSlice &lslice, const Print &print,
                                                        const Layer &layer,
                                                        const ExtractEntityPredicate &should_pick_extrusion,
                                                        const PathSmoothingFunction &smooth_path, const Point &offset,
                                                        const unsigned extruder_id,
                                                        std::optional<Point> &previous_position)
{
    const auto should_pick_infill =
        [&should_pick_extrusion](const ExtrusionEntityCollection &eec, const PrintRegion &region)
    {
        return should_pick_extrusion(eec, region) && eec.role() != ExtrusionRole::Ironing;
    };

    // Transform to local coords for island ordering (island boundaries are in object-local coords)
    std::optional<Point> local_prev;
    if (previous_position.has_value())
        local_prev = *previous_position - offset;
    std::vector<std::reference_wrapper<const LayerIsland>> ordered_islands = get_ordered_islands(lslice, local_prev);

    std::vector<IslandExtrusions> result;
    for (const LayerIsland &island : ordered_islands)
    {
        const LayerRegion &layerm = *layer.get_region(island.perimeters.region());
        // PrintObjects own the PrintRegions, thus the pointer to PrintRegion would be
        // unique to a PrintObject, they would not identify the content of PrintRegion
        // accross the whole print uniquely. Translate to a Print specific PrintRegion.
        const PrintRegion &region = print.get_print_region(layerm.region().print_region_id());

        result.push_back(IslandExtrusions{&region});
        IslandExtrusions &island_extrusions{result.back()};
        island_extrusions.infill_first = layer.object()->config().infill_first;
        island_extrusions.island_area_mm2 = static_cast<float>(std::abs(island.boundary.area()) * SCALING_FACTOR *
                                                               SCALING_FACTOR);

        if (island_extrusions.infill_first)
        {
            island_extrusions.infill_ranges = extract_infill_ranges(print, layer, island, offset, previous_position,
                                                                    should_pick_infill, smooth_path, extruder_id);

            island_extrusions.perimeters = extract_perimeter_extrusions(print, layer, island, should_pick_extrusion,
                                                                        extruder_id, offset, previous_position,
                                                                        smooth_path);
        }
        else
        {
            island_extrusions.perimeters = extract_perimeter_extrusions(print, layer, island, should_pick_extrusion,
                                                                        extruder_id, offset, previous_position,
                                                                        smooth_path);

            island_extrusions.infill_ranges = extract_infill_ranges(print, layer, island, offset, previous_position,
                                                                    should_pick_infill, smooth_path, extruder_id);
        }
    }
    return result;
}

std::vector<InfillRange> extract_ironing_extrusions(const LayerSlice &lslice, const Print &print, const Layer &layer,
                                                    const ExtractEntityPredicate &should_pick_extrusion,
                                                    const PathSmoothingFunction &smooth_path, const Point &offset,
                                                    const unsigned extruder_id, std::optional<Point> &previous_position)
{
    const auto should_pick_ironing = [&should_pick_extrusion](const auto &eec, const auto &region)
    {
        return should_pick_extrusion(eec, region) && eec.role() == ExtrusionRole::Ironing;
    };

    // Transform to local coords for island ordering (island boundaries are in object-local coords)
    std::optional<Point> local_prev;
    if (previous_position.has_value())
        local_prev = *previous_position - offset;
    std::vector<std::reference_wrapper<const LayerIsland>> ordered_islands = get_ordered_islands(lslice, local_prev);

    std::vector<InfillRange> result;
    for (const LayerIsland &island : ordered_islands)
    {
        const std::vector<InfillRange> ironing_ranges{extract_infill_ranges(print, layer, island, offset,
                                                                            previous_position, should_pick_ironing,
                                                                            smooth_path, extruder_id)};
        result.insert(result.end(), ironing_ranges.begin(), ironing_ranges.end());
    }
    return result;
}

std::vector<SliceExtrusions> get_slices_extrusions(const Print &print, const Layer &layer,
                                                   const ExtractEntityPredicate &should_pick_extrusion,
                                                   const PathSmoothingFunction &smooth_path, const Point &offset,
                                                   const unsigned extruder_id, std::optional<Point> &previous_position)
{
    // Ironing runs as a second pass over the islands: it changes the extrusion rate sharply and a
    // single ironing run may cover several regions, which costs some travel but keeps the order
    // predictable.

    std::vector<SliceExtrusions> result;

    // Re-chain lslices by nearest-neighbor from current nozzle position.
    // The pre-computed order doesn't account for where the nozzle is after brim/skirt.
    // previous_position is in global bed coords; lslice geometry is in object-local coords.
    Points lslice_points;
    lslice_points.reserve(layer.lslices.size());
    for (const ExPolygon &ep : layer.lslices)
        lslice_points.push_back(ep.contour.centroid());
    const Point *start_near = nullptr;
    Point local_start;
    if (previous_position.has_value())
    {
        local_start = *previous_position - offset;
        start_near = &local_start;
    }
    std::vector<size_t> lslice_order = chain_points(lslice_points, start_near);

    for (size_t idx : lslice_order)
    {
        const LayerSlice &lslice = layer.lslices_ex[idx];
        std::vector<IslandExtrusions> island_extrusions{
            extract_island_extrusions(lslice, print, layer, should_pick_extrusion, smooth_path, offset, extruder_id,
                                      previous_position)};
        std::vector<InfillRange> ironing_extrusions{extract_ironing_extrusions(lslice, print, layer,
                                                                               should_pick_extrusion, smooth_path,
                                                                               offset, extruder_id, previous_position)};
        if (!island_extrusions.empty() || !ironing_extrusions.empty())
        {
            result.emplace_back(SliceExtrusions{std::move(island_extrusions), std::move(ironing_extrusions)});
        }
    }
    return result;
}

unsigned translate_support_extruder(const int configured_extruder, const LayerTools &layer_tools,
                                    const ConfigOptionBools &is_soluable)
{
    if (configured_extruder <= 0)
    {
        // Some support will be printed with "don't care" material, preferably non-soluble.
        // Is the current extruder assigned a soluble filament?
        auto it_nonsoluble = std::find_if(layer_tools.extruders.begin(), layer_tools.extruders.end(),
                                          [&is_soluable](unsigned int extruder_id)
                                          { return !is_soluable.get_at(extruder_id); });
        // There should be a non-soluble extruder available.
        assert(it_nonsoluble != layer_tools.extruders.end());
        return it_nonsoluble == layer_tools.extruders.end() ? layer_tools.extruders.front() : *it_nonsoluble;
    }
    else
    {
        return configured_extruder - 1;
    }
}

std::vector<SupportPath> get_support_extrusions(const unsigned int extruder_id,
                                                const GCode::ObjectLayerToPrint &layer_to_print,
                                                unsigned int support_extruder, unsigned int interface_extruder,
                                                const PathSmoothingFunction &smooth_path,
                                                std::optional<Point> &previous_position)
{
    if (const SupportLayer &support_layer = *layer_to_print.support_layer;
        !support_layer.support_fills.entities.empty())
    {
        ExtrusionRole role = support_layer.support_fills.role();
        bool has_support = role.is_mixed() || role.is_support_base();
        bool has_interface = role.is_mixed() || role.is_support_interface();

        bool extrude_support = has_support && support_extruder == extruder_id;
        bool extrude_interface = has_interface && interface_extruder == extruder_id;

        if (extrude_support || extrude_interface)
        {
            ExtrusionEntitiesPtr entities_cache;
            const ExtrusionEntitiesPtr &entities = extrude_support && extrude_interface
                                                       ? support_layer.support_fills.entities
                                                       : entities_cache;
            if (!extrude_support || !extrude_interface)
            {
                auto role = extrude_support ? ExtrusionRole::SupportMaterial : ExtrusionRole::SupportMaterialInterface;
                entities_cache.reserve(support_layer.support_fills.entities.size());
                for (ExtrusionEntity *ee : support_layer.support_fills.entities)
                    if (ee->role() == role)
                        entities_cache.emplace_back(ee);
            }
            std::vector<SupportPath> paths;
            const Point *support_start = previous_position.has_value() ? &*previous_position : nullptr;
            for (const ExtrusionEntityReference &entity_reference : chain_extrusion_references(entities, support_start))
            {
                auto collection{dynamic_cast<const ExtrusionEntityCollection *>(&entity_reference.extrusion_entity())};
                const bool is_interface{entity_reference.extrusion_entity().role() != ExtrusionRole::SupportMaterial};
                if (collection != nullptr)
                {
                    for (const ExtrusionEntity *sub_entity : *collection)
                    {
                        std::optional<InstancePoint> last_position{get_instance_point(previous_position, {0, 0})};
                        auto [path, _]{smooth_path(nullptr, nullptr, {*sub_entity, entity_reference.flipped()},
                                                   extruder_id, last_position)};
                        if (!path.empty())
                        {
                            paths.push_back({std::move(path), is_interface});
                        }
                        previous_position = get_gcode_point(last_position, {0, 0});
                    }
                }
                else
                {
                    std::optional<InstancePoint> last_position{get_instance_point(previous_position, {0, 0})};
                    auto [path, _]{smooth_path(nullptr, nullptr, entity_reference, extruder_id, last_position)};
                    if (!path.empty())
                    {
                        paths.push_back({std::move(path), is_interface});
                    }
                    previous_position = get_gcode_point(last_position, {0, 0});
                }
            }
            return paths;
        }
    }
    return {};
}

std::vector<OverridenExtrusions> get_overriden_extrusions(const Print &print, const GCode::ObjectsLayerToPrint &layers,
                                                          const LayerTools &layer_tools,
                                                          const std::vector<InstanceToPrint> &instances_to_print,
                                                          const unsigned int extruder_id,
                                                          const PathSmoothingFunction &smooth_path,
                                                          std::optional<Point> &previous_position)
{
    std::vector<OverridenExtrusions> result;

    for (const InstanceToPrint &instance : instances_to_print)
    {
        if (const Layer *layer = layers[instance.object_layer_to_print_id].object_layer; layer)
        {
            const auto should_pick_extrusion =
                [&layer_tools, &instance, &extruder_id](const ExtrusionEntityCollection &entity_collection,
                                                        const PrintRegion &region)
            {
                if (!is_overriden(entity_collection, layer_tools, instance.instance_id))
                {
                    return false;
                }

                if (get_extruder_id(entity_collection, layer_tools, region, instance.instance_id) !=
                    static_cast<int>(extruder_id))
                {
                    return false;
                }
                return true;
            };

            const PrintObject &print_object{instance.print_object};
            const Point &offset{print_object.instances()[instance.instance_id].shift};

            std::vector<SliceExtrusions> slices_extrusions{get_slices_extrusions(print, *layer, should_pick_extrusion,
                                                                                 smooth_path, offset, extruder_id,
                                                                                 previous_position)};
            result.push_back({offset, std::move(slices_extrusions)});
        }
    }
    return result;
}

std::vector<NormalExtrusions> get_normal_extrusions(const Print &print, const GCode::ObjectsLayerToPrint &layers,
                                                    const LayerTools &layer_tools,
                                                    const std::vector<InstanceToPrint> &instances_to_print,
                                                    const unsigned int extruder_id,
                                                    const PathSmoothingFunction &smooth_path,
                                                    std::optional<Point> &previous_position)
{
    std::vector<NormalExtrusions> result;

    for (std::size_t i{0}; i < instances_to_print.size(); ++i)
    {
        const InstanceToPrint &instance{instances_to_print[i]};
        const PrintObject &print_object = instance.print_object;
        const Point &offset = print_object.instances()[instance.instance_id].shift;

        result.emplace_back();
        result.back().instance_offset = offset;

        if (layers[instance.object_layer_to_print_id].support_layer != nullptr)
        {
            result.back().support_extrusions = get_support_extrusions(
                extruder_id, layers[instance.object_layer_to_print_id],
                translate_support_extruder(instance.print_object.config().support_material_extruder.value, layer_tools,
                                           print.config().filament_soluble),
                translate_support_extruder(instance.print_object.config().support_material_interface_extruder.value,
                                           layer_tools, print.config().filament_soluble),
                smooth_path, previous_position);
        }

        if (const Layer *layer = layers[instance.object_layer_to_print_id].object_layer; layer)
        {
            const auto should_pick_extrusion{
                [&layer_tools, &instance, &extruder_id](const ExtrusionEntityCollection &entity_collection,
                                                        const PrintRegion &region)
                {
                    if (is_overriden(entity_collection, layer_tools, instance.instance_id))
                    {
                        return false;
                    }

                    if (get_extruder_id(entity_collection, layer_tools, region, instance.instance_id) !=
                        static_cast<int>(extruder_id))
                    {
                        return false;
                    }
                    return true;
                }};

            result.back().slices_extrusions = get_slices_extrusions(print, *layer, should_pick_extrusion, smooth_path,
                                                                    offset, extruder_id, previous_position);
        }
    }
    return result;
}

bool is_empty(const std::vector<SliceExtrusions> &extrusions)
{
    for (const SliceExtrusions &slice_extrusions : extrusions)
    {
        for (const IslandExtrusions &island_extrusions : slice_extrusions.common_extrusions)
        {
            if (!island_extrusions.perimeters.empty() || !island_extrusions.infill_ranges.empty())
            {
                return false;
            }
        }
        if (!slice_extrusions.ironing_extrusions.empty())
        {
            return false;
        }
    }
    return true;
}

bool is_empty(const ExtruderExtrusions &extruder_extrusions)
{
    for (const OverridenExtrusions &overriden_extrusions : extruder_extrusions.overriden_extrusions)
    {
        if (!is_empty(overriden_extrusions.slices_extrusions))
        {
            return false;
        }
    }
    for (const NormalExtrusions &normal_extrusions : extruder_extrusions.normal_extrusions)
    {
        if (!normal_extrusions.support_extrusions.empty())
        {
            return false;
        }
        if (!is_empty(normal_extrusions.slices_extrusions))
        {
            return false;
        }
    }
    return true;
}

std::vector<ExtruderExtrusions> get_extrusions(
    const Print &print, const GCode::WipeTowerIntegration *wipe_tower, const GCode::ObjectsLayerToPrint &layers,
    const bool is_first_layer, const LayerTools &layer_tools, const std::vector<InstanceToPrint> &instances_to_print,
    const std::map<unsigned int, std::pair<size_t, size_t>> &skirt_loops_per_extruder, unsigned current_extruder_id,
    const PathSmoothingFunction &smooth_path, bool get_brim, std::optional<Point> previous_position)
{
    unsigned toolchange_number{0};

    std::vector<ExtruderExtrusions> extrusions;
    for (const unsigned int extruder_id : layer_tools.extruders)
    {
        ExtruderExtrusions extruder_extrusions{extruder_id};

        if (layer_tools.has_wipe_tower && wipe_tower != nullptr)
        {
            const bool finish_wipe_tower{extruder_id == layer_tools.extruders.back()};
            if (finish_wipe_tower ||
                is_toolchange_required(is_first_layer, layer_tools.extruders.back(), extruder_id, current_extruder_id))
            {
                const bool ignore_sparse{print.config().wipe_tower_no_sparse_layers.value};
                if (const auto tool_change{wipe_tower->get_toolchange(toolchange_number, ignore_sparse)})
                {
                    toolchange_number++;
                    previous_position = Point::new_scale(wipe_tower->transform_wt_pt(tool_change->end_pos));
                    current_extruder_id = tool_change->new_tool;
                    extruder_extrusions.wipe_tower_start = Point::new_scale(
                        wipe_tower->transform_wt_pt(tool_change->start_pos));
                }
            }
        }

        if (auto loops_it = skirt_loops_per_extruder.find(extruder_id); loops_it != skirt_loops_per_extruder.end())
        {
            const std::pair<size_t, size_t> loops = loops_it->second;
            for (std::size_t i = loops.first; i < loops.second; ++i)
            {
                bool reverse{false};
                if (auto loop = dynamic_cast<const ExtrusionLoop *>(print.skirt().entities[i]))
                {
                    const bool is_hole = loop->is_clockwise();
                    reverse = print.config().prefer_clockwise_movements ? !is_hole : is_hole;
                }
                const ExtrusionEntityReference entity{*print.skirt().entities[i], reverse};
                std::optional<InstancePoint> last_position{get_instance_point(previous_position, {0, 0})};
                auto [path, _]{smooth_path(nullptr, nullptr, entity, extruder_id, last_position)};
                previous_position = get_gcode_point(last_position, {0, 0});
                extruder_extrusions.skirt.emplace_back(i, std::move(path));
            }
        }

        // Extrude brim in the order produced by make_brim/make_inner_brim.
        // Brim loops must print in concentric order (each loop sticks to the previous one).
        // Re-chaining by nearest-neighbor would scramble this order, causing loops to print
        // out of sequence with nothing to adhere to.
        if (get_brim)
        {
            for (size_t entity_idx = 0; entity_idx < print.brim().entities.size(); ++entity_idx)
            {
                const ExtrusionEntity *entity = print.brim().entities[entity_idx];
                bool reverse{false};
                bool is_loop{false};
                if (auto loop = dynamic_cast<const ExtrusionLoop *>(entity))
                {
                    const bool is_hole = loop->is_clockwise();
                    is_loop = true;
                    reverse = print.config().prefer_clockwise_movements ? !is_hole : is_hole;
                }
                const ExtrusionEntityReference entity_reference{*entity, reverse};

                std::optional<InstancePoint> last_position{get_instance_point(previous_position, {0, 0})};
                auto [path, _]{smooth_path(nullptr, nullptr, entity_reference, extruder_id, last_position)};
                previous_position = get_gcode_point(last_position, {0, 0});
                extruder_extrusions.brim.push_back({std::move(path), is_loop});
            }
            get_brim = false;
        }

        using GCode::ExtrusionOrder::get_overriden_extrusions;
        bool is_anything_overridden = layer_tools.wiping_extrusions().is_anything_overridden();
        if (is_anything_overridden)
        {
            extruder_extrusions.overriden_extrusions = get_overriden_extrusions(print, layers, layer_tools,
                                                                                instances_to_print, extruder_id,
                                                                                smooth_path, previous_position);
        }

        using GCode::ExtrusionOrder::get_normal_extrusions;
        extruder_extrusions.normal_extrusions = get_normal_extrusions(print, layers, layer_tools, instances_to_print,
                                                                      extruder_id, smooth_path, previous_position);

        extrusions.push_back(std::move(extruder_extrusions));
    }
    return extrusions;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const SmoothPath &path)
{
    for (const SmoothPathElement &element : path)
    {
        if (!element.path.empty())
        {
            return element.path.front();
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<SmoothPath> &smooth_paths)
{
    for (const SmoothPath &path : smooth_paths)
    {
        if (auto result = get_first_point(path))
        {
            return result;
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<InfillRange> &infill_ranges)
{
    for (const InfillRange &infill_range : infill_ranges)
    {
        if (auto result = get_first_point(infill_range.items))
        {
            return result;
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<Perimeter> &perimeters)
{
    for (const Perimeter &perimeter : perimeters)
    {
        if (auto result = get_first_point(perimeter.smooth_path))
        {
            return result;
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<IslandExtrusions> &extrusions)
{
    for (const IslandExtrusions &island : extrusions)
    {
        if (island.infill_first)
        {
            if (auto result = get_first_point(island.infill_ranges))
            {
                return result;
            }
            if (auto result = get_first_point(island.perimeters))
            {
                return result;
            }
        }
        else
        {
            if (auto result = get_first_point(island.perimeters))
            {
                return result;
            }
            if (auto result = get_first_point(island.infill_ranges))
            {
                return result;
            }
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<SliceExtrusions> &extrusions)
{
    for (const SliceExtrusions &slice : extrusions)
    {
        if (auto result = get_first_point(slice.common_extrusions))
        {
            return result;
        }
    }
    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const ExtruderExtrusions &extrusions)
{
    for (const auto &[_, path] : extrusions.skirt)
    {
        if (auto result = get_first_point(path))
        {
            return result;
        };
    }
    for (const BrimPath &brim_path : extrusions.brim)
    {
        if (auto result = get_first_point(brim_path.path))
        {
            return result;
        };
    }
    for (const OverridenExtrusions &overriden_extrusions : extrusions.overriden_extrusions)
    {
        if (auto result = get_first_point(overriden_extrusions.slices_extrusions))
        {
            result->point += overriden_extrusions.instance_offset;
            return result;
        }
    }

    for (const NormalExtrusions &normal_extrusions : extrusions.normal_extrusions)
    {
        for (const SupportPath &support_path : normal_extrusions.support_extrusions)
        {
            if (auto result = get_first_point(support_path.path))
            {
                result->point += normal_extrusions.instance_offset;
                return result;
            }
        }
        if (auto result = get_first_point(normal_extrusions.slices_extrusions))
        {
            result->point += normal_extrusions.instance_offset;
            return result;
        }
    }

    return std::nullopt;
}

std::optional<Geometry::ArcWelder::Segment> get_first_point(const std::vector<ExtruderExtrusions> &extrusions)
{
    if (extrusions.empty())
    {
        return std::nullopt;
    }

    if (extrusions.front().wipe_tower_start)
    {
        return {{*(extrusions.front().wipe_tower_start)}};
    }

    for (const ExtruderExtrusions &extruder_extrusions : extrusions)
    {
        if (auto result = get_first_point(extruder_extrusions))
        {
            return result;
        }
    }

    return std::nullopt;
}

const PrintInstance *get_first_instance(const std::vector<ExtruderExtrusions> &extrusions,
                                        const std::vector<InstanceToPrint> &instances_to_print)
{
    if (instances_to_print.empty())
    {
        return nullptr;
    }

    for (const ExtruderExtrusions &extruder_extrusions : extrusions)
    {
        if (!extruder_extrusions.overriden_extrusions.empty())
        {
            for (std::size_t i{0}; i < instances_to_print.size(); ++i)
            {
                const OverridenExtrusions &overriden_extrusions{extruder_extrusions.overriden_extrusions[i]};
                if (!is_empty(overriden_extrusions.slices_extrusions))
                {
                    const InstanceToPrint &instance{instances_to_print[i]};
                    return &instance.print_object.instances()[instance.instance_id];
                }
            }
        }
        for (std::size_t i{0}; i < instances_to_print.size(); ++i)
        {
            const InstanceToPrint &instance{instances_to_print[i]};
            const std::vector<SupportPath> &support_extrusions{
                extruder_extrusions.normal_extrusions[i].support_extrusions};
            const std::vector<SliceExtrusions> &slices_extrusions{
                extruder_extrusions.normal_extrusions[i].slices_extrusions};

            if (!support_extrusions.empty() || !is_empty(slices_extrusions))
            {
                return &instance.print_object.instances()[instance.instance_id];
            }
        }
    }
    const InstanceToPrint &instance{instances_to_print.front()};
    return &instance.print_object.instances()[instance.instance_id];
}

} // namespace Luminary::GCode::ExtrusionOrder

namespace Luminary
{

std::vector<size_t> chain_layer_islands(const std::vector<std::reference_wrapper<const LayerIsland>> &islands,
                                        const Point *start_near)
{
    Points ordering_points;
    ordering_points.reserve(islands.size());
    for (const LayerIsland &island : islands)
    {
        ordering_points.push_back(island.boundary.contour.centroid());
    }

    return chain_points(ordering_points, start_near);
}

void reorder_layer_islands(std::vector<std::reference_wrapper<const LayerIsland>> &islands,
                           const std::vector<size_t> &chain)
{
    assert(islands.size() == chain.size());
    std::vector<std::reference_wrapper<const LayerIsland>> islands_out;
    islands_out.reserve(islands.size());

    for (size_t island_idx : chain)
    {
        islands_out.emplace_back(islands[island_idx]);
    }

    islands.swap(islands_out);
}

void chain_and_reorder_layer_islands(std::vector<std::reference_wrapper<const LayerIsland>> &islands,
                                     const Point *start_near)
{
    reorder_layer_islands(islands, chain_layer_islands(islands, start_near));
}

} // namespace Luminary
