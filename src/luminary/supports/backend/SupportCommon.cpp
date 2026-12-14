///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2023 Vojtěch Bubník @bubnikv, Pavel Mikuš @Godrak
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <boost/container/static_vector.hpp>
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <boost/log/trivial.hpp>
#include <cmath>
#include <initializer_list>
#include <algorithm>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <unordered_map>
#include <cstdlib>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/geometry/clipper/ClipperZUtils.hpp" // IWYU pragma: keep
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/fill/contract/FillBase.hpp"
#include "luminary/geometry/mutable_polygon/MutablePolygon.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "SupportCommon.hpp"
#include "luminary/supports/backend/SupportYield.hpp"
#include "luminary/supports/model/SupportLayer.hpp"
#include "luminary/supports/model/SupportParameters.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/toolpath/extrusion/ExtrusionRole.hpp"
#include "luminary/toolpath/flow/Flow.hpp"
#include "luminary/layer/region/LayerRegion.hpp"
#include "luminary/slice/mm_segmentation/MultiMaterialSegmentation.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/fill/lightning/Generator.hpp"
#include "luminary/fill/lightning/Layer.hpp"
#include "luminary/toolpath/ordering/ShortestPath.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/geometry/diagnostics/DebugGeom.hpp"
#include "luminary/supports/baobab/BaobabSupport.hpp"
#include "luminary/geometry/surface/Surface.hpp"
#include "luminary/core/containers/Indices.hpp"
#include "luminary/core/containers/Sizing.hpp"
#include "luminary/core/Prelude.hpp"
// #define PREFLIGHT_DEBUG

// Make assert active if PREFLIGHT_DEBUG
#ifdef PREFLIGHT_DEBUG
#define DEBUG
#define _DEBUG
#undef NDEBUG
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/geometry/diagnostics/SVG.hpp"
#endif

#include <cassert>

namespace Luminary::FFFSupport
{

// how much we extend support around the actual contact area
#define SUPPORT_MATERIAL_MARGIN 1.5

//#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Miter, 3.
//#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Miter, 1.5
#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Square, 0.

// Debug census for --debug baobab. A hole in these polygons prints as a wall around a void, so
// per-stage censuses pin which stage holes enter at. Serial and layer-ordered: deterministic.
static void layer_census(const uint32_t dbg_cat, const char *tag, const char *cat,
                         const SupportGeneratorLayersPtr &layers, const PrintObject *print_object)
{
    if (!debug_enabled(dbg_cat))
        return;
    constexpr size_t max_detail_lines = 50;
    size_t n = 0, holed = 0, holes = 0, detail = 0;
    double z_lo = std::numeric_limits<double>::max(), z_hi = -1.;
    for (const SupportGeneratorLayer *l : layers)
        if (l != nullptr && !l->polygons.empty())
            ++n;
    // Small categories (the interface stack) get one line per layer with z bookkeeping, area
    // and geometry, so a stray or misplaced layer at the top of the stack is visible directly.
    // Sloped faces turn the stack into a staircase of many narrow bands, hence the high cap.
    if (n > 0 && n <= 128)
    {
        for (const SupportGeneratorLayer *l : layers)
        {
            if (l == nullptr || l->polygons.empty())
                continue;
            dbg_log(dbg_cat, l->print_z, tag, "%s z=%.3f bottom=%.3f h=%.3f polys=%zu holes=%zu area=%.1f %s", cat,
                    l->print_z, l->bottom_z, l->height, l->polygons.size(), baobab_count_holes(l->polygons),
                    area(l->polygons) * SCALING_FACTOR * SCALING_FACTOR, baobab_wkt(union_ex(l->polygons)).c_str());
        }
    }
    else if (n > 128)
    {
        // Tall stacks keep a per-layer line without geometry: count, area and extents are enough
        // to follow where a column goes, and the WKT would be megabytes.
        for (const SupportGeneratorLayer *l : layers)
        {
            if (l == nullptr || l->polygons.empty())
                continue;
            const BoundingBox bb = get_extents(l->polygons);
            dbg_log(dbg_cat, l->print_z, tag, "%s z=%.3f polys=%zu area=%.1f bbox=[%.1f,%.1f,%.1f,%.1f]", cat,
                    l->print_z, l->polygons.size(), area(l->polygons) * SCALING_FACTOR * SCALING_FACTOR,
                    unscaled<double>(bb.min.x()), unscaled<double>(bb.min.y()), unscaled<double>(bb.max.x()),
                    unscaled<double>(bb.max.y()));
        }
    }
    n = 0;
    for (const SupportGeneratorLayer *l : layers)
    {
        if (l == nullptr || l->polygons.empty())
            continue;
        ++n;
        const size_t h = baobab_count_holes(l->polygons);
        if (h == 0)
            continue;
        ++holed;
        holes += h;
        z_lo = std::min(z_lo, l->print_z);
        z_hi = std::max(z_hi, l->print_z);
        if (++detail > max_detail_lines)
            continue;
        // The first two holes' centroid and area locate the voids in XY.
        double hx[2] = {0., 0.}, hy[2] = {0., 0.}, ha[2] = {0., 0.};
        size_t found = 0;
        for (const Polygon &p : l->polygons)
            if (p.is_clockwise())
            {
                const Point c = p.centroid();
                hx[found] = unscaled<double>(c.x());
                hy[found] = unscaled<double>(c.y());
                ha[found] = std::abs(p.area()) * SCALING_FACTOR * SCALING_FACTOR;
                if (++found == 2)
                    break;
            }
        // Small object islands at the same z: a feature protruding into the support zone
        // registers here. -1 means the object has no layer at this z.
        long long obj_small = -1;
        if (print_object != nullptr)
            for (const Layer *object_layer : print_object->layers())
                if (std::abs(object_layer->print_z - l->print_z) < 0.05)
                {
                    obj_small = 0;
                    for (const ExPolygon &ex : object_layer->lslices)
                    {
                        const BoundingBox bb = get_extents(ex.contour);
                        if (bb.size().x() < scaled<coord_t>(12.) && bb.size().y() < scaled<coord_t>(12.))
                            ++obj_small;
                    }
                    break;
                }
        dbg_log(dbg_cat, l->print_z, tag,
                "%s z=%.2f polys=%zu holes=%zu h1=(%.2f,%.2f,%.1fmm2) h2=(%.2f,%.2f,%.1fmm2) obj_small=%lld", cat,
                l->print_z, l->polygons.size(), h, hx[0], hy[0], ha[0], hx[1], hy[1], ha[1], obj_small);
    }
    if (detail > max_detail_lines)
        dbg_log(dbg_cat, 0., tag, "%s detail truncated: %zu holed layers, %zu shown", cat, detail, max_detail_lines);
    if (holed == 0)
        z_lo = -1.;
    double area_total = 0.;
    for (const SupportGeneratorLayer *l : layers)
        if (l != nullptr && !l->polygons.empty())
            area_total += area(l->polygons) * SCALING_FACTOR * SCALING_FACTOR;
    dbg_log(dbg_cat, 0., tag, "%s layers=%zu holed_layers=%zu holes=%zu holed_z=[%.2f..%.2f] area_total=%.1f", cat, n,
            holed, holes, z_lo, z_hi, area_total);
}

void baobab_debug_layer_census(const char *tag, const char *cat, const SupportGeneratorLayersPtr &layers,
                               const PrintObject *print_object)
{
    layer_census(DBG_BAOBAB, tag, cat, layers, print_object);
}

void support_debug_layer_census(const char *tag, const char *cat, const SupportGeneratorLayersPtr &layers,
                                const PrintObject *print_object)
{
    layer_census(DBG_SUPPORT, tag, cat, layers, print_object);
}

void remove_bridges_from_contacts(const PrintConfig &print_config, const Layer &lower_layer, const LayerRegion &layerm,
                                  float fw, Polygons &contact_polygons)
{
    // compute the area of bridging perimeters
    Polygons bridges;
    {
        // Surface supporting this layer, expanded by 0.5 * nozzle_diameter, as we consider this kind of overhang to be sufficiently supported.
        Polygons lower_grown_slices = expand(lower_layer.lslices,
                                             0.5f * float(scale_(print_config.nozzle_diameter.get_at(
                                                        layerm.region().config().perimeter_extruder - 1))),
                                             SUPPORT_SURFACES_OFFSET_PARAMETERS);
        // Collect perimeters of this layer.
        // A loop is turned into a polyline at its start point, so a bridge crossing that point is
        // seen as two spans with one unsupported end each.
        Polylines overhang_perimeters = diff_pl(layerm.perimeters().as_polylines(), lower_grown_slices);

        // only consider straight overhangs
        // only consider overhangs having endpoints inside layer's slices
        // convert bridging polylines into polygons by inflating them with their thickness
        // since we're dealing with bridges, we can't assume width is larger than spacing,
        // so we take the largest value and also apply safety offset to be ensure no gaps
        // are left in between
        Flow perimeter_bridge_flow = layerm.bridging_flow(frPerimeter);
        // Perimeter centerlines come from the non-bridging flow, so expanding by the bridging flow
        // may stop short of the island edge.
        const float w = float(0.5 *
                              std::max(perimeter_bridge_flow.scaled_width(), perimeter_bridge_flow.scaled_spacing())) +
                        scaled<float>(0.001);
        for (Polyline &polyline : overhang_perimeters)
            if (polyline.is_straight())
            {
                // This is a bridge
                polyline.extend_start(fw);
                polyline.extend_end(fw);
                // Is the straight perimeter segment supported at both sides?
                Point pts[2] = {polyline.first_point(), polyline.last_point()};
                bool supported[2] = {false, false};
                for (size_t i = 0; i < lower_layer.lslices.size() && !(supported[0] && supported[1]); ++i)
                    for (int j = 0; j < 2; ++j)
                        if (!supported[j] && lower_layer.lslices_ex[i].bbox.contains(pts[j]) &&
                            lower_layer.lslices[i].contains(pts[j]))
                            supported[j] = true;
                if (supported[0] && supported[1])
                    // Offset a polyline into a thick line.
                    polygons_append(bridges, offset(polyline, w));
            }
        bridges = union_(bridges);
    }
    // remove the entire bridges and only support the unsupported edges
    for (const Surface &surface : layerm.fill_surfaces())
        if (surface.surface_type == stBottomBridge && surface.bridge_angle >= 0.0)
            polygons_append(bridges, surface.expolygon);
    // Remove the unsupported ends of the bridges from the bridged areas.
    bridges = diff(bridges,
                   // Offset unsupported edges into polygons.
                   offset(layerm.unsupported_bridge_edges(), scale_(SUPPORT_MATERIAL_MARGIN),
                          SUPPORT_SURFACES_OFFSET_PARAMETERS));
    // Remove bridged areas from the supported areas.
    contact_polygons = diff(contact_polygons, bridges, ApplySafetyOffset::Yes);

#ifdef PREFLIGHT_DEBUG
    static int iRun = 0;
    SVG::export_expolygons(debug_out_path("support-top-contacts-remove-bridges-run%d.svg", iRun++),
                           {{{union_ex(offset(layerm.unsupported_bridge_edges(), scale_(SUPPORT_MATERIAL_MARGIN),
                                              SUPPORT_SURFACES_OFFSET_PARAMETERS))},
                             {"unsupported_bridge_edges", "orange", 0.5f}},
                            {{union_ex(contact_polygons)}, {"contact_polygons", "blue", 0.5f}},
                            {{union_ex(bridges)}, {"bridges", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */
}

// Convert some of the intermediate layers into top/bottom interface layers as well as base interface layers.
std::pair<SupportGeneratorLayersPtr, SupportGeneratorLayersPtr> generate_interface_layers(
    const PrintObjectConfig &config, const SupportParameters &support_params,
    const SupportGeneratorLayersPtr &bottom_contacts, const SupportGeneratorLayersPtr &top_contacts,
    // Input / output, will be merged with output. Only provided for Organic supports.
    SupportGeneratorLayersPtr &top_interface_layers, SupportGeneratorLayersPtr &top_base_interface_layers,
    // Input, will be trimmed with the newly created interface layers.
    SupportGeneratorLayersPtr &intermediate_layers, SupportGeneratorLayerStorage &layer_storage)
{
    std::pair<SupportGeneratorLayersPtr, SupportGeneratorLayersPtr> base_and_interface_layers;

    if (!intermediate_layers.empty() && support_params.has_interfaces())
    {
        // For all intermediate layers, collect top contact surfaces, which are not further than support_material_interface_layers.
        BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::generate_interface_layers() in parallel - start";
        const bool snug_supports = config.support_material_style.value == smsSnug;
        const bool smooth_supports = config.support_material_style.value != smsGrid;
        SupportGeneratorLayersPtr &interface_layers = base_and_interface_layers.first;
        SupportGeneratorLayersPtr &base_interface_layers = base_and_interface_layers.second;
        interface_layers.assign(intermediate_layers.size(), nullptr);
        if (support_params.has_base_interfaces())
            base_interface_layers.assign(intermediate_layers.size(), nullptr);
        const auto smoothing_distance = support_params.support_material_interface_flow.scaled_spacing() * 1.5;
        const auto minimum_island_radius = support_params.support_material_interface_flow.scaled_spacing() /
                                           support_params.interface_density;
        const auto closing_distance = smoothing_distance;
        const auto organic_closing_radius = scaled<float>(config.support_material_closing_radius.value);
        // Maximum hole area to remove: close circular holes with radius up to closing_radius
        // Area of circle = pi * r^2
        const double max_hole_area_to_remove = M_PI * sqr(organic_closing_radius);
        // Insert a new layer into base_interface_layers, if intersection with base exists.
        auto insert_layer = [&layer_storage, smooth_supports, closing_distance, smoothing_distance,
                             minimum_island_radius, organic_closing_radius,
                             max_hole_area_to_remove](SupportGeneratorLayer &intermediate_layer, Polygons &bottom,
                                                      Polygons &&top, SupportGeneratorLayer *top_interface_layer,
                                                      const Polygons *subtract,
                                                      SupporLayerType type) -> SupportGeneratorLayer *
        {
            bool has_top_interface = top_interface_layer && !top_interface_layer->polygons.empty();
            assert(!bottom.empty() || !top.empty() || has_top_interface);
            // Merge top into bottom, unite them with a safety offset.
            append(bottom, std::move(top));
            // Merge top / bottom interfaces. For snug supports, merge using closing distance and regularize (close concave corners).
            bottom = intersection(smooth_supports
                                      ? smooth_outward(closing(std::move(bottom),
                                                               closing_distance + minimum_island_radius,
                                                               closing_distance, SUPPORT_SURFACES_OFFSET_PARAMETERS),
                                                       smoothing_distance)
                                      : union_safety_offset(std::move(bottom)),
                                  intermediate_layer.polygons);
            if (has_top_interface)
            {
                // Don't trim the precomputed Organic supports top interface with base layer
                // as the precomputed top interface likely expands over multiple tree tips.
                bottom = union_(std::move(top_interface_layer->polygons), bottom);
                top_interface_layer->polygons.clear();
            }
            if (!bottom.empty())
            {
                if (organic_closing_radius > 0)
                {
                    ExPolygons expolys = union_ex(bottom);
                    for (ExPolygon &expoly : expolys)
                    {
                        expoly.holes.erase(std::remove_if(expoly.holes.begin(), expoly.holes.end(),
                                                          [max_hole_area_to_remove](const Polygon &hole)
                                                          { return std::abs(hole.area()) < max_hole_area_to_remove; }),
                                           expoly.holes.end());
                    }
                    bottom = to_polygons(expolys);
                }
                if (!bottom.empty())
                {
                    SupportGeneratorLayer &layer_new = top_interface_layer ? *top_interface_layer
                                                                           : layer_storage.allocate(type);
                    layer_new.polygons = std::move(bottom);
                    // If top_interface_layer is not null, it came from InterfacePlacer (organic supports)
                    // with precise Z values calculated for gap control. Preserve those values.
                    // For Snug/Grid supports, top_interface_layer is null so we use intermediate_layer values.
                    if (!top_interface_layer)
                    {
                        layer_new.print_z = intermediate_layer.print_z;
                        layer_new.bottom_z = intermediate_layer.bottom_z;
                        layer_new.height = intermediate_layer.height;
                    }
                    // Subtract the interface from the base regions.
                    intermediate_layer.polygons = diff(intermediate_layer.polygons, layer_new.polygons);
                    if (subtract)
                        // Trim the base interface layer with the interface layer.
                        layer_new.polygons = diff(std::move(layer_new.polygons), *subtract);
                    return &layer_new;
                }
            }
            return nullptr;
        };
        tbb::parallel_for(
            tbb::blocked_range<int>(0, int(intermediate_layers.size())),
            [&bottom_contacts, &top_contacts, &top_interface_layers, &top_base_interface_layers, &intermediate_layers,
             &insert_layer, &support_params, snug_supports, &interface_layers,
             &base_interface_layers](const tbb::blocked_range<int> &range)
            {
                // Gather the top / bottom contact layers intersecting with num_interface_layers resp. num_interface_layers_only intermediate layers above / below
                // this intermediate layer.
                // Index of the first top contact layer intersecting the current intermediate layer.
                auto idx_top_contact_first = -1;
                // Index of the first bottom contact layer intersecting the current intermediate layer.
                auto idx_bottom_contact_first = -1;
                // Index of the first top interface layer intersecting the current intermediate layer.
                auto idx_top_interface_first = -1;
                // Index of the first top contact interface layer intersecting the current intermediate layer.
                auto idx_top_base_interface_first = -1;
                // Index of the first top contact whose z span may hold the current intermediate layer's top.
                auto idx_top_contact_span_first = -1;
                auto num_intermediate = int(intermediate_layers.size());
                for (int idx_intermediate_layer = range.begin(); idx_intermediate_layer < range.end();
                     ++idx_intermediate_layer)
                {
                    SupportGeneratorLayer &intermediate_layer = *intermediate_layers[idx_intermediate_layer];
                    Polygons polygons_top_contact_projected_interface;
                    Polygons polygons_top_contact_projected_base;
                    Polygons polygons_bottom_contact_projected_interface;
                    Polygons polygons_bottom_contact_projected_base;
                    if (support_params.num_top_interface_layers > 0)
                    {
                        // Top Z coordinate of a slab, over which we are collecting the top / bottom contact surfaces
                        coordf_t top_z =
                            intermediate_layers[std::min(num_intermediate - 1,
                                                         idx_intermediate_layer +
                                                             int(support_params.num_top_interface_layers) - 1)]
                                ->print_z;
                        coordf_t top_inteface_z = std::numeric_limits<coordf_t>::max();
                        if (support_params.num_top_base_interface_layers > 0)
                            // Some top base interface layers will be generated.
                            top_inteface_z =
                                support_params.num_top_interface_layers_only() == 0
                                    ?
                                    // Only base interface layers to generate.
                                    -std::numeric_limits<coordf_t>::max()
                                    : intermediate_layers
                                          [std::min(num_intermediate - 1,
                                                    idx_intermediate_layer +
                                                        int(support_params.num_top_interface_layers_only()) - 1)]
                                              ->print_z;
                        // The tree pipeline's intermediate stack is compacted, so a window counted
                        // in entries can span far more than the interface height where no branch
                        // runs; bound both windows by z. On a dense stack both agree.
                        if (!top_interface_layers.empty())
                        {
                            top_z = std::min(top_z, intermediate_layer.print_z +
                                                        double(support_params.num_top_interface_layers - 1) *
                                                            intermediate_layer.height +
                                                        EPSILON);
                            if (support_params.num_top_interface_layers_only() > 0)
                                top_inteface_z = std::min(top_inteface_z,
                                                          intermediate_layer.print_z +
                                                              double(support_params.num_top_interface_layers_only() -
                                                                     1) *
                                                                  intermediate_layer.height +
                                                              EPSILON);
                        }
                        // Move idx_top_contact_first up until above the current print_z.
                        idx_top_contact_first =
                            idx_higher_or_equal(top_contacts, idx_top_contact_first,
                                                [&intermediate_layer](const SupportGeneratorLayer *layer)
                                                { return layer->print_z >= intermediate_layer.print_z; }); //  - EPSILON
                        // Collect the top contact areas above this intermediate layer, below top_z.
                        for (int idx_top_contact = idx_top_contact_first; idx_top_contact < int(top_contacts.size());
                             ++idx_top_contact)
                        {
                            const SupportGeneratorLayer &top_contact_layer = *top_contacts[idx_top_contact];
                            if (top_contact_layer.bottom_z - EPSILON > top_z)
                                break;
                            // In mixed mode (Snug/Grid + Organic paint), snug_supports may be true but tree support
                            // layers don't have overhang_polygons populated. Fall back to polygons if null.
                            polygons_append(
                                top_contact_layer.bottom_z - EPSILON > top_inteface_z
                                    ? polygons_top_contact_projected_base
                                    : polygons_top_contact_projected_interface,
                                // For snug supports, project the overhang polygons covering the whole overhang, so that they will merge without a gap with support polygons of the other layers.
                                // For grid supports, merging of support regions will be performed by the projection into grid.
                                (snug_supports && top_contact_layer.overhang_polygons)
                                    ? *top_contact_layer.overhang_polygons
                                    : top_contact_layer.polygons);
                        }
                    }
                    if (support_params.num_bottom_interface_layers > 0)
                    {
                        // Bottom Z coordinate of a slab, over which we are collecting the top / bottom contact surfaces
                        coordf_t bottom_z =
                            intermediate_layers[std::max(0, idx_intermediate_layer -
                                                                int(support_params.num_bottom_interface_layers) + 1)]
                                ->bottom_z;
                        coordf_t bottom_interface_z = -std::numeric_limits<coordf_t>::max();
                        if (support_params.num_bottom_base_interface_layers > 0)
                            // Some bottom base interface layers will be generated.
                            bottom_interface_z =
                                support_params.num_bottom_interface_layers_only() == 0
                                    ?
                                    // Only base interface layers to generate.
                                    std::numeric_limits<coordf_t>::max()
                                    : intermediate_layers[std::max(0, idx_intermediate_layer -
                                                                          int(support_params
                                                                                  .num_bottom_interface_layers_only()))]
                                          ->bottom_z;
                        // Move idx_bottom_contact_first up until touching bottom_z.
                        idx_bottom_contact_first = idx_higher_or_equal(bottom_contacts, idx_bottom_contact_first,
                                                                       [bottom_z](const SupportGeneratorLayer *layer)
                                                                       {
                                                                           return layer->print_z >= bottom_z - EPSILON;
                                                                       });
                        // Collect the top contact areas above this intermediate layer, below top_z.
                        for (int idx_bottom_contact = idx_bottom_contact_first;
                             idx_bottom_contact < int(bottom_contacts.size()); ++idx_bottom_contact)
                        {
                            const SupportGeneratorLayer &bottom_contact_layer = *bottom_contacts[idx_bottom_contact];
                            if (bottom_contact_layer.print_z - EPSILON > intermediate_layer.bottom_z)
                                break;
                            polygons_append(bottom_contact_layer.print_z - EPSILON > bottom_interface_z
                                                ? polygons_bottom_contact_projected_interface
                                                : polygons_bottom_contact_projected_base,
                                            bottom_contact_layer.polygons);
                        }
                    }
                    // Match the precomputed layer whose z span holds this intermediate layer's top.
                    // A stack anchored to the object surface sits off the support grid, so equality
                    // of print_z would miss it. A span longer than the grid pitch holds two tops;
                    // only the topmost intermediate inside the span claims the layer, because
                    // insert_layer rewrites the claimed layer and the intermediates run in
                    // parallel. The lower one is cut by the span pass below. A stack on the grid
                    // matches exactly as before. next_print_z is the top of the next intermediate
                    // layer; pass max() to test span containment alone.
                    auto resolve_same_layer = [](const SupportGeneratorLayersPtr &layers, int &idx, coordf_t print_z,
                                                 coordf_t next_print_z) -> SupportGeneratorLayer *
                    {
                        if (!layers.empty())
                        {
                            idx = idx_higher_or_equal(layers, idx, [print_z](const SupportGeneratorLayer *layer)
                                                      { return layer->print_z > print_z - EPSILON; });
                            if (idx < int(layers.size()) && layers[idx]->bottom_z < print_z - EPSILON &&
                                next_print_z > layers[idx]->print_z + EPSILON)
                                return layers[idx];
                        }
                        return nullptr;
                    };
                    const coordf_t next_print_z = idx_intermediate_layer + 1 < num_intermediate
                                                      ? intermediate_layers[idx_intermediate_layer + 1]->print_z
                                                      : std::numeric_limits<coordf_t>::max();
                    SupportGeneratorLayer *top_interface_layer = resolve_same_layer(top_interface_layers,
                                                                                    idx_top_interface_first,
                                                                                    intermediate_layer.print_z,
                                                                                    next_print_z);
                    SupportGeneratorLayer *top_base_interface_layer = resolve_same_layer(top_base_interface_layers,
                                                                                         idx_top_base_interface_first,
                                                                                         intermediate_layer.print_z,
                                                                                         next_print_z);
                    // Layer type is decided by the projection before any of it is dropped below.
                    const SupporLayerType interface_type = polygons_top_contact_projected_interface.empty()
                                                               ? SupporLayerType::BottomInterface
                                                               : SupporLayerType::TopInterface;
                    // With a precomputed stack (tree pipeline), the stack is the interface. The
                    // contact projection is the contact dilated by the interface closing, cut to
                    // the base; where a precomputed interface or the contact itself already holds
                    // this layer's z it adds nothing under the overhang and turns a crescent of any
                    // branch passing beside it into interface, cutting that branch back for the
                    // height of the stack. Drop it there.
                    if (!top_interface_layers.empty() &&
                        ((top_interface_layer != nullptr && !top_interface_layer->polygons.empty()) ||
                         resolve_same_layer(top_contacts, idx_top_contact_span_first, intermediate_layer.print_z,
                                            std::numeric_limits<coordf_t>::max()) != nullptr))
                    {
                        polygons_top_contact_projected_interface.clear();
                        polygons_top_contact_projected_base.clear();
                    }
                    SupportGeneratorLayer *interface_layer = nullptr;
                    if (!polygons_bottom_contact_projected_interface.empty() ||
                        !polygons_top_contact_projected_interface.empty() ||
                        (top_interface_layer && !top_interface_layer->polygons.empty()))
                    {
                        interface_layer = insert_layer(intermediate_layer, polygons_bottom_contact_projected_interface,
                                                       std::move(polygons_top_contact_projected_interface),
                                                       top_interface_layer, nullptr, interface_type);
                        interface_layers[idx_intermediate_layer] = interface_layer;
                    }
                    if (!polygons_bottom_contact_projected_base.empty() ||
                        !polygons_top_contact_projected_base.empty() ||
                        (top_base_interface_layer && !top_base_interface_layer->polygons.empty()))
                        base_interface_layers[idx_intermediate_layer] =
                            insert_layer(intermediate_layer, polygons_bottom_contact_projected_base,
                                         std::move(polygons_top_contact_projected_base), top_base_interface_layer,
                                         interface_layer ? &interface_layer->polygons : nullptr, SupporLayerType::Base);
                }
            });

        // Precomputed interface stacks anchored to the object surface sit off the support grid:
        // their spans straddle the intermediate layers instead of sharing a print_z with one, so
        // the same-print_z match above leaves them unmerged and the base under them uncut, and a
        // branch passing under an overhang then prints through its interface. Subtract every such
        // layer, and every top contact, from each intermediate layer whose z span it overlaps;
        // where the match above already cut, this is a no-op.
        if (!top_interface_layers.empty())
        {
            // Precomputed layers the match above did not claim (none of the intermediate tops
            // lies in their span) are appended unmerged by the merge below; the span pass still
            // cuts the base under them.
            if (debug_enabled(DBG_SUPPORT))
            {
                size_t precomputed = 0, unmatched = 0;
                for (const SupportGeneratorLayer *layer : top_interface_layers)
                    if (layer != nullptr && !layer->polygons.empty())
                    {
                        ++precomputed;
                        if (std::find(interface_layers.begin(), interface_layers.end(), layer) ==
                            interface_layers.end())
                            ++unmatched;
                    }
                dbg_log(DBG_SUPPORT, 0., "SUPPORT-IFACE-MERGE", "precomputed=%zu unmatched=%zu", precomputed,
                        unmatched);
            }

            // Counted in thousandths of a mm2 so the accumulators cannot wrap.
            std::atomic<size_t> dbg_iface_layers{0}, dbg_contact_layers{0};
            std::atomic<int64_t> dbg_iface_mmm2{0}, dbg_contact_mmm2{0};
            const bool dbg = debug_enabled(DBG_SUPPORT);
            // A stack layer cuts a base layer when its z span covers at least a quarter of the
            // base layer's height. A smaller overlap is a stack layer's bottom straddling into the
            // base layer below the one it stands over, which its own stack layer cuts.
            auto covers = [](const SupportGeneratorLayer &stack, const SupportGeneratorLayer &base)
            {
                const coordf_t overlap = std::min(stack.print_z, base.print_z) -
                                         std::max(stack.bottom_z, base.bottom_z);
                return overlap > 0.25 * base.height;
            };
            // Stack extents, so a contact elsewhere on the plate costs a box test, not a diff.
            auto extents_of = [](const SupportGeneratorLayersPtr &layers)
            {
                std::vector<BoundingBox> out(layers.size());
                for (size_t k = 0; k < layers.size(); ++k)
                    if (layers[k] != nullptr)
                        out[k] = get_extents(layers[k]->polygons);
                return out;
            };
            const std::vector<BoundingBox> iface_bboxes = extents_of(top_interface_layers);
            const std::vector<BoundingBox> contact_bboxes = extents_of(top_contacts);
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, intermediate_layers.size()),
                [&intermediate_layers, &top_interface_layers, &top_contacts, &iface_bboxes, &contact_bboxes, &covers,
                 dbg, &dbg_iface_layers, &dbg_contact_layers, &dbg_iface_mmm2,
                 &dbg_contact_mmm2](const tbb::blocked_range<size_t> &range)
                {
                    for (size_t i = range.begin(); i < range.end(); ++i)
                    {
                        SupportGeneratorLayer &base = *intermediate_layers[i];
                        if (base.polygons.empty())
                            continue;
                        const BoundingBox base_bbox = get_extents(base.polygons);
                        auto gather = [&base, &base_bbox, &covers](const SupportGeneratorLayersPtr &layers,
                                                                   const std::vector<BoundingBox> &bboxes)
                        {
                            Polygons out;
                            for (size_t k = 0; k < layers.size(); ++k)
                                if (const SupportGeneratorLayer *layer = layers[k];
                                    layer != nullptr && !layer->polygons.empty() && covers(*layer, base) &&
                                    bboxes[k].overlap(base_bbox))
                                    append(out, layer->polygons);
                            return out;
                        };
                        auto cut_by =
                            [&base, dbg](const Polygons &stack, std::atomic<size_t> &layers, std::atomic<int64_t> &mmm2)
                        {
                            if (stack.empty())
                                return;
                            const double area_before = dbg ? area(base.polygons) : 0.;
                            base.polygons = diff(base.polygons, stack);
                            if (dbg)
                                if (const double cut = (area_before - area(base.polygons)) * SCALING_FACTOR *
                                                       SCALING_FACTOR;
                                    cut > 0.)
                                {
                                    layers.fetch_add(1, std::memory_order_relaxed);
                                    mmm2.fetch_add(int64_t(cut * 1000.), std::memory_order_relaxed);
                                }
                        };
                        cut_by(gather(top_interface_layers, iface_bboxes), dbg_iface_layers, dbg_iface_mmm2);
                        cut_by(gather(top_contacts, contact_bboxes), dbg_contact_layers, dbg_contact_mmm2);
                    }
                });
            // Base area removed under the stack by z span: iface = under interface layers the
            // match above did not cut (the lower of two intermediates in one span, or an unmatched
            // layer), contact = under top contacts. Off-grid stacks make both nonzero by
            // construction; zero on an off-grid print means the pass did not run.
            if (dbg)
                dbg_log(DBG_SUPPORT, 0., "SUPPORT-IFACE-CUT",
                        "iface_layers=%zu iface_area=%.1f contact_layers=%zu contact_area=%.1f",
                        dbg_iface_layers.load(), double(dbg_iface_mmm2.load()) / 1000., dbg_contact_layers.load(),
                        double(dbg_contact_mmm2.load()) / 1000.);
        }

        // Compress contact_out, remove the nullptr items.
        // The parallel_for above may not have merged all the interface and base_interface layers
        // generated by the Organic supports code, do it here.
        auto merge_remove_empty = [](SupportGeneratorLayersPtr &in1, SupportGeneratorLayersPtr &in2)
        {
            auto remove_empty = [](SupportGeneratorLayersPtr &vec)
            {
                vec.erase(std::remove_if(vec.begin(), vec.end(), [](const SupportGeneratorLayer *ptr)
                                         { return ptr == nullptr || ptr->polygons.empty(); }),
                          vec.end());
            };
            remove_empty(in1);
            remove_empty(in2);
            if (in2.empty())
                return std::move(in1);
            else if (in1.empty())
                return std::move(in2);
            else
            {
                // A precomputed layer that insert_layer merged is already in in1; keep it once.
                in2.erase(std::remove_if(in2.begin(), in2.end(), [&in1](const SupportGeneratorLayer *layer)
                                         { return std::find(in1.begin(), in1.end(), layer) != in1.end(); }),
                          in2.end());
                if (in2.empty())
                    return std::move(in1);
                SupportGeneratorLayersPtr out(in1.size() + in2.size(), nullptr);
                std::merge(in1.begin(), in1.end(), in2.begin(), in2.end(), out.begin(),
                           [](auto *l, auto *r) { return l->print_z < r->print_z; });
                return out;
            }
        };
        interface_layers = merge_remove_empty(interface_layers, top_interface_layers);
        base_interface_layers = merge_remove_empty(base_interface_layers, top_base_interface_layers);
        BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::generate_interface_layers() in parallel - end";
    }

    return base_and_interface_layers;
}

SupportGeneratorLayersPtr generate_raft_base(const PrintObject &object, const SupportParameters &support_params,
                                             const SlicingParameters &slicing_params,
                                             const SupportGeneratorLayersPtr &top_contacts,
                                             const SupportGeneratorLayersPtr &interface_layers,
                                             const SupportGeneratorLayersPtr &base_interface_layers,
                                             const SupportGeneratorLayersPtr &base_layers,
                                             SupportGeneratorLayerStorage &layer_storage)
{
    // If there is brim to be generated, calculate the trimming regions.
    Polygons brim;
    if (object.has_brim())
    {
        // The object does not have a raft.
        // Calculate the area covered by the brim.
        const BrimType brim_type = object.config().brim_type;
        const bool brim_outer = brim_type == btOuterOnly || brim_type == btOuterAndInner;
        const bool brim_inner = brim_type == btInnerOnly || brim_type == btOuterAndInner;
        const auto brim_separation = scaled<float>(object.config().brim_separation.value +
                                                   object.config().brim_width.value);
        for (const ExPolygon &ex : object.layers().front()->lslices)
        {
            if (brim_outer && brim_inner)
                polygons_append(brim, offset(ex, brim_separation));
            else
            {
                if (brim_outer)
                    polygons_append(brim, offset(ex.contour, brim_separation, JoinType::Round, float(scale_(0.1))));
                else
                    brim.emplace_back(ex.contour);
                if (brim_inner)
                {
                    Polygons holes = ex.holes;
                    polygons_reverse(holes);
                    holes = shrink(holes, brim_separation, JoinType::Round, float(scale_(0.1)));
                    polygons_reverse(holes);
                    polygons_append(brim, std::move(holes));
                }
                else
                    polygons_append(brim, ex.holes);
            }
        }
        brim = union_(brim);
    }

    // How much to inflate the support columns to be stable. This also applies to the 1st layer, if no raft layers are to be printed.
    const float inflate_factor_fine = float(scale_((slicing_params.raft_layers() > 1) ? 0.5 : EPSILON));
    const float inflate_factor_1st_layer = std::max(0.f, float(scale_(object.config().raft_first_layer_expansion)) -
                                                             inflate_factor_fine);
    SupportGeneratorLayer *contacts = top_contacts.empty() ? nullptr : top_contacts.front();
    SupportGeneratorLayer *interfaces = interface_layers.empty() ? nullptr : interface_layers.front();
    SupportGeneratorLayer *base_interfaces = base_interface_layers.empty() ? nullptr : base_interface_layers.front();
    SupportGeneratorLayer *columns_base = base_layers.empty() ? nullptr : base_layers.front();
    if (contacts != nullptr &&
        contacts->print_z >
            std::max(slicing_params.first_print_layer_height, slicing_params.raft_contact_top_z) + EPSILON)
        // This is not the raft contact layer.
        contacts = nullptr;
    if (interfaces != nullptr && interfaces->bottom_print_z() > slicing_params.raft_interface_top_z + EPSILON)
        // This is not the raft column base layer.
        interfaces = nullptr;
    if (base_interfaces != nullptr && base_interfaces->bottom_print_z() > slicing_params.raft_interface_top_z + EPSILON)
        // This is not the raft column base layer.
        base_interfaces = nullptr;
    if (columns_base != nullptr && columns_base->bottom_print_z() > slicing_params.raft_interface_top_z + EPSILON)
        // This is not the raft interface layer.
        columns_base = nullptr;

    Polygons interface_polygons;
    if (contacts != nullptr && !contacts->polygons.empty())
        polygons_append(interface_polygons,
                        expand(contacts->polygons, inflate_factor_fine, SUPPORT_SURFACES_OFFSET_PARAMETERS));
    if (interfaces != nullptr && !interfaces->polygons.empty())
        polygons_append(interface_polygons,
                        expand(interfaces->polygons, inflate_factor_fine, SUPPORT_SURFACES_OFFSET_PARAMETERS));
    if (base_interfaces != nullptr && !base_interfaces->polygons.empty())
        polygons_append(interface_polygons,
                        expand(base_interfaces->polygons, inflate_factor_fine, SUPPORT_SURFACES_OFFSET_PARAMETERS));

    // Output vector.
    SupportGeneratorLayersPtr raft_layers;

    if (slicing_params.raft_layers() > 1)
    {
        Polygons base;
        Polygons columns;
        Polygons first_layer;
        if (columns_base != nullptr)
        {
            if (columns_base->bottom_print_z() > slicing_params.raft_interface_top_z - EPSILON)
            {
                // Classic supports with colums above the raft interface.
                base = columns_base->polygons;
                columns = base;
                if (!interface_polygons.empty())
                    // Trim the 1st layer columns with the inflated interface polygons.
                    columns = diff(columns, interface_polygons);
            }
            else
            {
                // Organic supports with raft on print bed.
                assert(is_approx(columns_base->print_z, slicing_params.first_print_layer_height));
                first_layer = columns_base->polygons;
            }
        }
        if (!interface_polygons.empty())
        {
            // Merge the untrimmed columns base with the expanded raft interface, to be used for the support base and interface.
            base = union_(base, interface_polygons);
        }
        // Do not add the raft contact layer, only add the raft layers below the contact layer.
        // Insert the 1st layer.
        {
            SupportGeneratorLayer &new_layer = layer_storage.allocate_unguarded(
                slicing_params.base_raft_layers > 0 ? SupporLayerType::RaftBase : SupporLayerType::RaftInterface);
            raft_layers.push_back(&new_layer);
            new_layer.print_z = slicing_params.first_print_layer_height;
            new_layer.height = slicing_params.first_print_layer_height;
            new_layer.bottom_z = 0.;
            first_layer = union_(std::move(first_layer), base);
            new_layer.polygons = inflate_factor_1st_layer > 0 ? expand(first_layer, inflate_factor_1st_layer)
                                                              : first_layer;
        }
        // Insert the base layers.
        for (size_t i = 1; i < slicing_params.base_raft_layers; ++i)
        {
            coordf_t print_z = raft_layers.back()->print_z;
            SupportGeneratorLayer &new_layer = layer_storage.allocate_unguarded(SupporLayerType::RaftBase);
            raft_layers.push_back(&new_layer);
            new_layer.print_z = print_z + slicing_params.base_raft_layer_height;
            new_layer.height = slicing_params.base_raft_layer_height;
            new_layer.bottom_z = print_z;
            new_layer.polygons = base;
        }
        // Insert the interface layers.
        for (size_t i = 1; i < slicing_params.interface_raft_layers; ++i)
        {
            coordf_t print_z = raft_layers.back()->print_z;
            SupportGeneratorLayer &new_layer = layer_storage.allocate_unguarded(SupporLayerType::RaftInterface);
            raft_layers.push_back(&new_layer);
            new_layer.print_z = print_z + slicing_params.interface_raft_layer_height;
            new_layer.height = slicing_params.interface_raft_layer_height;
            new_layer.bottom_z = print_z;
            new_layer.polygons = interface_polygons;
            // On raft interface layers contact_polygons carries the support column areas.
            new_layer.contact_polygons = std::make_unique<Polygons>(columns);
        }
    }
    else
    {
        if (columns_base != nullptr)
        {
            // Expand the bases of the support columns in the 1st layer.
            Polygons &raft = columns_base->polygons;
            Polygons trimming = offset(object.layers().front()->lslices, (float) scale_(support_params.gap_xy),
                                       SUPPORT_SURFACES_OFFSET_PARAMETERS);
            if (inflate_factor_1st_layer > SCALED_EPSILON)
            {
                // Inflate in multiple steps to avoid leaking of the support 1st layer through object walls.
                auto nsteps = std::max(5, int(ceil(inflate_factor_1st_layer /
                                                   support_params.first_layer_flow.scaled_width())));
                float step = inflate_factor_1st_layer / nsteps;
                for (int i = 0; i < nsteps; ++i)
                    raft = diff(expand(raft, step), trimming);
            }
            else
                raft = diff(raft, trimming);
            if (!interface_polygons.empty())
                columns_base->polygons = diff(columns_base->polygons, interface_polygons);
        }
        if (!brim.empty())
        {
            if (columns_base)
                columns_base->polygons = diff(columns_base->polygons, brim);
            if (contacts)
                contacts->polygons = diff(contacts->polygons, brim);
            if (interfaces)
                interfaces->polygons = diff(interfaces->polygons, brim);
            if (base_interfaces)
                base_interfaces->polygons = diff(base_interfaces->polygons, brim);
        }
    }

    return raft_layers;
}

// WKT (mm) of open toolpaths, same consumer as baobab_wkt: paste into shapely to inspect.
static std::string support_wkt_lines(const Polylines &polylines)
{
    std::string s = "MULTILINESTRING(";
    for (size_t i = 0; i < polylines.size(); ++i)
    {
        s += i ? ",(" : "(";
        const Points &pts = polylines[i].points;
        for (size_t k = 0; k < pts.size(); ++k)
            s += (k ? "," : "") + std::to_string(unscaled<double>(pts[k].x())) + " " +
                 std::to_string(unscaled<double>(pts[k].y()));
        s += ")";
    }
    return s + ")";
}

static inline void fill_expolygon_generate_paths(ExtrusionEntitiesPtr &dst, ExPolygon &&expolygon, Fill *filler,
                                                 const FillParams &fill_params, float density, ExtrusionRole role,
                                                 const Flow &flow, const double dbg_z, const bool dbg_wkt = false)
{
    Surface surface(stInternal, std::move(expolygon));
    Polylines polylines;
    bool infill_failed = false;
    try
    {
        assert(!fill_params.use_advanced_perimeters);
        polylines = filler->fill_surface(&surface, fill_params);
    }
    catch (InfillFailedException &)
    {
        // The filler bailed out: this island prints with no fill at all.
        DBG_COUNT("SUPPORT_FILL_INFILL_FAILED");
        infill_failed = true;
        dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-FILL-REJ", "reason=infill_exception area=%.1f density=%.2f",
                surface.expolygon.area() * SCALING_FACTOR * SCALING_FACTOR, double(fill_params.density));
    }
    if (debug_enabled(DBG_SUPPORT))
    {
        // Coverage check: total path length vs the length the area and density demand.
        // A shortfall means the filler dropped lines inside a region it was handed intact.
        const double area_mm2 = surface.expolygon.area() * SCALING_FACTOR * SCALING_FACTOR;
        if (!infill_failed && polylines.empty() && fill_params.density > 0.05f && area_mm2 > 1.)
        {
            const Point c = surface.expolygon.contour.centroid();
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-FILL-REJ", "reason=empty_result at=(%.1f,%.1f) area=%.1f density=%.2f",
                    unscaled<double>(c.x()), unscaled<double>(c.y()), area_mm2, double(fill_params.density));
        }
        else if (!polylines.empty())
        {
            double len_mm = 0.;
            for (const Polyline &pl : polylines)
                len_mm += unscaled<double>(pl.length());
            const double expected_mm = filler->spacing > EPSILON
                                           ? area_mm2 * double(fill_params.density) / filler->spacing
                                           : 0.;
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-FILL",
                    "lines=%zu len=%.0f expected=%.0f area=%.1f density=%.2f spacing=%.3f angle=%.1f", polylines.size(),
                    len_mm, expected_mm, area_mm2, double(fill_params.density), filler->spacing,
                    double(filler->angle) * 180. / M_PI);
            if (dbg_wkt)
                dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-FILL-WKT", "%s", support_wkt_lines(polylines).c_str());
        }
    }
    extrusion_entities_append_paths(dst, std::move(polylines), {role, flow});
}

static inline void fill_expolygons_generate_paths(ExtrusionEntitiesPtr &dst, ExPolygons &&expolygons, Fill *filler,
                                                  const FillParams &fill_params, float density, ExtrusionRole role,
                                                  const Flow &flow, const double dbg_z, const bool dbg_wkt = false)
{
    for (ExPolygon &expoly : expolygons)
        fill_expolygon_generate_paths(dst, std::move(expoly), filler, fill_params, density, role, flow, dbg_z, dbg_wkt);
}

static inline void fill_expolygons_generate_paths(ExtrusionEntitiesPtr &dst, ExPolygons &&expolygons, Fill *filler,
                                                  float density, ExtrusionRole role, const Flow &flow,
                                                  const double dbg_z, const bool dbg_wkt = false)
{
    FillParams fill_params;
    fill_params.density = density;
    fill_params.dont_adjust = true;
    fill_expolygons_generate_paths(dst, std::move(expolygons), filler, fill_params, density, role, flow, dbg_z,
                                   dbg_wkt);
}

static Polylines draw_perimeters(const ExPolygon &expoly, double clip_length, const bool prefer_clockwise_movements)
{
    // Draw the perimeters.
    Polylines polylines;
    polylines.reserve(expoly.holes.size() + 1);
    for (size_t i = 0; i <= expoly.holes.size(); ++i)
    {
        Polyline pl(i == 0 ? expoly.contour.points : expoly.holes[i - 1].points);
        pl.points.emplace_back(pl.points.front());

        // When prefer_clockwise_movements is true ensure that all loops are CW oriented (reverse contour),
        // otherwise ensure that all loops are CCW oriented (reverse loops).
        if (const bool loop_reverse = prefer_clockwise_movements ? i == 0 : i > 0; loop_reverse)
            pl.reverse();

        pl.clip_end(clip_length);
        polylines.emplace_back(std::move(pl));
    }
    return polylines;
}

static inline void tree_supports_generate_paths(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Flow &flow,
                                                const SupportParameters &support_params)
{
    // Offset expolygon inside, returns number of expolygons collected (0 or 1).
    // Vertices of output paths are marked with Z = source contour index of the expoly.
    // Vertices at the intersection of source contours are marked with Z = -1.
    auto shrink_expolygon_with_contour_idx = [](const Luminary::ExPolygon &expoly, const float delta, JoinType joinType,
                                                double miterLimit, ClipperZUtils::ZPaths &out) -> int
    {
        assert(delta > 0);
        auto append_paths_with_z = [](Clipper2Lib::Paths64 &src, coord_t contour_idx, ClipperZUtils::ZPaths &dst)
        {
            dst.reserve(next_highest_power_of_2(dst.size() + src.size()));
            for (const Clipper2Lib::Path64 &contour : src)
            {
                ClipperZUtils::ZPath tmp;
                tmp.reserve(contour.size());
                for (const Clipper2Lib::Point64 &p : contour)
                    tmp.emplace_back(p.x, p.y, contour_idx);
                dst.emplace_back(std::move(tmp));
            }
        };

        // 1) Offset the outer contour.
        ClipperZUtils::ZPaths contours;
        {
            Clipper2Lib::ClipperOffset co;
            if (joinType == JoinType::Round)
                co.ArcTolerance(miterLimit);
            else
                co.MiterLimit(miterLimit);
            // Note: ShortestEdgeLength removed in Clipper2
            co.AddPath(Points_to_ClipperPath(expoly.contour.points), joinType, EndType::Polygon);
            Clipper2Lib::Paths64 contours_raw;
            co.Execute(-delta, contours_raw);
            if (contours_raw.empty())
                // No need to try to offset the holes.
                return 0;
            append_paths_with_z(contours_raw, 0, contours);
        }

        if (expoly.holes.empty())
        {
            // No need to subtract holes from the offsetted expolygon, we are done.
            append(out, std::move(contours));
        }
        else
        {
            // 2) Offset the holes one by one, collect the offsetted holes.
            ClipperZUtils::ZPaths holes;
            {
                for (const Polygon &hole : expoly.holes)
                {
                    Clipper2Lib::ClipperOffset co;
                    if (joinType == JoinType::Round)
                        co.ArcTolerance(miterLimit);
                    else
                        co.MiterLimit(miterLimit);
                    // Note: ShortestEdgeLength removed in Clipper2
                    co.AddPath(Points_to_ClipperPath(hole.points), joinType, EndType::Polygon);
                    Clipper2Lib::Paths64 out2;
                    // Execute reorients the contours so that the outer most contour has a positive area. Thus the output
                    // contours will be CCW oriented even though the input paths are CW oriented.
                    // Offset is applied after contour reorientation, thus the signum of the offset value is reversed.
                    co.Execute(delta, out2);
                    append_paths_with_z(out2, 1 + (&hole - expoly.holes.data()), holes);
                }
            }

            // 3) Subtract holes from the contours.
            if (holes.empty())
            {
                // No hole remaining after an offset. Just copy the outer contour.
                append(out, std::move(contours));
            }
            else
            {
                // Negative offset. There is a chance, that the offsetted hole intersects the outer contour.
                // Subtract the offsetted holes from the offsetted contours.
                Clipper2Lib::Clipper64 clipper;
                // Set Z callback to mark intersection points with z=-1
                clipper.SetZCallback(
                    [](const Clipper2Lib::Point64 &e1bot, const Clipper2Lib::Point64 &e1top,
                       const Clipper2Lib::Point64 &e2bot, const Clipper2Lib::Point64 &e2top, Clipper2Lib::Point64 &pt)
                    {
                        // Mark intersection points with z=-1
                        pt.z = -1;
                    });

                // Convert ZPaths to Paths64 with Z preserved
                Clipper2Lib::Paths64 contours_paths = ClipperZUtils::zpaths_to_paths64(contours);
                Clipper2Lib::Paths64 holes_paths = ClipperZUtils::zpaths_to_paths64(holes);

                clipper.AddSubject(contours_paths);
                clipper.AddClip(holes_paths);

                Clipper2Lib::Paths64 output_paths;
                clipper.Execute(Clipper2Lib::ClipType::Difference, Clipper2Lib::FillRule::NonZero, output_paths);

                // Convert back to ZPaths - Z values are preserved from inputs, intersections marked with z=-1
                ClipperZUtils::ZPaths output = ClipperZUtils::paths64_to_zpaths(output_paths);
                if (!output.empty())
                {
                    append(out, std::move(output));
                }
                else
                {
                    // The offsetted holes have eaten up the offsetted outer contour.
                    return 0;
                }
            }
        }

        return 1;
    };

    const double spacing = flow.scaled_spacing();
    // Clip the sheath path to avoid the extruder to get exactly on the first point of the loop.
    const double clip_length = spacing * 0.15;
    const double anchor_length = spacing * 6.;
    ClipperZUtils::ZPaths anchor_candidates;
    for (ExPolygon &expoly :
         closing_ex(polygons, float(SCALED_EPSILON), float(SCALED_EPSILON + 0.5 * flow.scaled_width())))
    {
        std::unique_ptr<ExtrusionEntityCollection> eec;
        if (support_params.tree_branch_diameter_double_wall_area_scaled > 0)
            if (double area = expoly.area(); area > support_params.tree_branch_diameter_double_wall_area_scaled)
            {
                eec = std::make_unique<ExtrusionEntityCollection>();
                // Don't reoder internal / external loops of the same island, always start with the internal loop.
                eec->no_sort = true;
                // Make the tree branch stable by adding another perimeter.
                ExPolygons level2 = offset2_ex({expoly}, -1.5 * flow.scaled_width(), 0.5 * flow.scaled_width());
                if (level2.size() == 1)
                {
                    Polylines polylines;
                    extrusion_entities_append_paths(
                        eec->entities, draw_perimeters(expoly, clip_length, support_params.prefer_clockwise_movements),
                        {ExtrusionRole::SupportMaterial, flow},
                        // Disable reversal of the path, always start with the anchor, always print CCW.
                        false);
                    expoly = level2.front();
                }
            }

        // Try to produce one more perimeter to place the seam anchor.
        // First genrate a 2nd perimeter loop as a source for anchor candidates.
        // The anchor candidate points are annotated with an index of the source contour or with -1 if on intersection.
        anchor_candidates.clear();
        shrink_expolygon_with_contour_idx(expoly, flow.scaled_width(), DefaultJoinType, 1.2, anchor_candidates);

        // Based on the way how loops with anchors are constructed (we reverse orientation at the end),
        // orient all loops CCW when prefer_clockwise_movements is true and orient all loops CW otherwise.
        for (auto &zpath : anchor_candidates)
        {
            // Convert ZPath to Path64 for Area calculation
            Clipper2Lib::Path64 path;
            path.reserve(zpath.size());
            for (const auto &zpt : zpath)
                path.emplace_back(zpt.x, zpt.y);

            const bool is_ccw = Clipper2Lib::Area(path) > 0;
            if (const bool path_reverse = support_params.prefer_clockwise_movements ? !is_ccw : is_ccw; path_reverse)
                std::reverse(zpath.begin(), zpath.end());
        }

        // Draw the perimeters.
        Polylines polylines;
        polylines.reserve(expoly.holes.size() + 1);
        for (int idx_loop = 0; idx_loop < int(expoly.num_contours()); ++idx_loop)
        {
            // Open the loop with a seam.
            const Polygon &loop = expoly.contour_or_hole(idx_loop);
            Polyline pl(loop.points);

            // When prefer_clockwise_movements is true, orient all loops CCW and orient all loops CW otherwise
            // because the anchor will be added to the end of the polyline while we want to start a loop with the anchor.
            if (const bool loop_reverse = support_params.prefer_clockwise_movements ? idx_loop != 0 : idx_loop == 0;
                loop_reverse)
                pl.reverse();

            pl.points.emplace_back(pl.points.front());
            pl.clip_end(clip_length);
            if (pl.size() < 2)
                continue;
            // Find the foot of the seam point on anchor_candidates. Only pick an anchor point that was created by offsetting the source contour.
            ClipperZUtils::ZPath *closest_contour = nullptr;
            Vec2d closest_point;
            int closest_point_idx = -1;
            double closest_point_t = 0.;
            double d2min = std::numeric_limits<double>::max();
            Vec2d seam_pt = pl.back().cast<double>();
            for (ClipperZUtils::ZPath &path : anchor_candidates)
                for (int i = 0; i < int(path.size()); ++i)
                {
                    int j = next_idx_modulo(i, path);
                    if (path[i].z == idx_loop || path[j].z == idx_loop)
                    {
                        Vec2d pi(path[i].x, path[i].y);
                        Vec2d pj(path[j].x, path[j].y);
                        Vec2d v = pj - pi;
                        Vec2d w = seam_pt - pi;
                        auto l2 = v.squaredNorm();
                        auto t = std::clamp((l2 == 0) ? 0 : v.dot(w) / l2, 0., 1.);
                        if ((path[i].z == idx_loop || t > EPSILON) && (path[j].z == idx_loop || t < 1. - EPSILON))
                        {
                            // Closest point.
                            Vec2d fp = pi + v * t;
                            double d2 = (fp - seam_pt).squaredNorm();
                            if (d2 < d2min)
                            {
                                d2min = d2;
                                closest_contour = &path;
                                closest_point = fp;
                                closest_point_idx = i;
                                closest_point_t = t;
                            }
                        }
                    }
                }
            if (d2min < sqr(flow.scaled_width() * 3.))
            {
                // Try to cut an anchor from the closest_contour.
                // Both closest_contour and pl are CW oriented.
                pl.points.emplace_back(closest_point.cast<coord_t>());
                const ClipperZUtils::ZPath &path = *closest_contour;
                double remaining_length = anchor_length - (seam_pt - closest_point).norm();
                int i = closest_point_idx;
                int j = next_idx_modulo(i, *closest_contour);
                Vec2d pi(path[i].x, path[i].y);
                Vec2d pj(path[j].x, path[j].y);
                Vec2d v = pj - pi;
                double l = v.norm();
                if (remaining_length < (1. - closest_point_t) * l)
                {
                    // Just trim the current line.
                    pl.points.emplace_back((closest_point + v * (remaining_length / l)).cast<coord_t>());
                }
                else
                {
                    // Take the rest of the current line, continue with the other lines.
                    pl.points.emplace_back(path[j].x, path[j].y);
                    pi = pj;
                    for (i = j; path[i].z == idx_loop && remaining_length > 0; i = j, pi = pj)
                    {
                        j = next_idx_modulo(i, path);
                        pj = Vec2d(path[j].x, path[j].y);
                        v = pj - pi;
                        l = v.norm();
                        if (i == closest_point_idx)
                        {
                            // Back at the first segment. Most likely this should not happen and we may end the anchor.
                            break;
                        }
                        if (remaining_length <= l)
                        {
                            pl.points.emplace_back((pi + v * (remaining_length / l)).cast<coord_t>());
                            break;
                        }
                        pl.points.emplace_back(path[j].x, path[j].y);
                        remaining_length -= l;
                    }
                }
            }
            // Start with the anchor.
            pl.reverse();
            polylines.emplace_back(std::move(pl));
        }

        ExtrusionEntitiesPtr &out = eec ? eec->entities : dst;
        extrusion_entities_append_paths(out, std::move(polylines), {ExtrusionRole::SupportMaterial, flow},
                                        // Disable reversal of the path, always start with the anchor, always print CCW.
                                        false);
        if (eec && !eec->entities.empty())
        {
            std::reverse(eec->entities.begin(), eec->entities.end());
            dst.emplace_back(eec.release());
        }
    }
}

// Emit `wall_count` concentric loops inset from an outline, each opened at the vertex nearest the
// seam direction so the seam never stacks into a weak vertical column. Unlike the stock organic
// double wall this is unconditional: a wide concave mouth must not lose its second wall because an
// offset probe split the island. An inner loop's stretch with no room for two sides is drawn as one
// line on its centre.
static void baobab_emit_walls(ExtrusionEntitiesPtr &dst, const Polygons &outer, int wall_count, float seam_angle,
                              const Point &centroid, const Flow &flow, const SupportParameters &support_params,
                              const double print_z, const size_t object_idx)
{
    const double spacing = flow.scaled_spacing();
    const double clip_length = spacing * 0.15;
    Polylines polylines;
    const Vec2d seam_dir(cos(double(seam_angle)), sin(double(seam_angle)));
    for (int wall = 0; wall < wall_count; ++wall)
    {
        BaobabWallPaths paths = baobab_wall_paths(outer, wall, flow.scaled_width(), flow.scaled_spacing());
        const size_t loops_from = polylines.size();
        size_t loops_short = 0;
        for (Polygon &loop : paths.loops)
        {
            if (loop.size() < 3)
                continue;
            // A tapering island's last rings shrink below anything printable; a loop shorter than a
            // few extrusion widths would deposit a floating dot.
            if (loop.length() < coord_t(6. * flow.scaled_width()))
            {
                loops_short += paths.changed ? 1 : 0;
                continue;
            }
            size_t seam_idx = 0;
            double best = -std::numeric_limits<double>::max();
            for (size_t i = 0; i < loop.points.size(); ++i)
            {
                Vec2d v = (loop.points[i] - centroid).cast<double>();
                const double norm = v.norm();
                if (norm < EPSILON)
                    continue;
                if (const double dot = v.dot(seam_dir) / norm; dot > best)
                {
                    best = dot;
                    seam_idx = i;
                }
            }
            std::rotate(loop.points.begin(), loop.points.begin() + seam_idx, loop.points.end());
            Polyline pl(loop.points);
            if (support_params.prefer_clockwise_movements == loop.is_counter_clockwise())
                pl.reverse();
            pl.points.emplace_back(pl.points.front());
            pl.clip_end(clip_length);
            if (pl.size() >= 2)
                polylines.emplace_back(std::move(pl));
        }
        if (!paths.changed && paths.axis_empty == 0 && paths.no_line == 0)
            continue;
        // A counter is registered on its first count over 0, so a project with no such island gains no row.
        if (!paths.lines.empty())
            DBG_COUNT_ADD("BAOBAB_WALL_LINE", paths.lines.size());
        if (paths.lines_short > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_LINE_SHORT", paths.lines_short);
        if (paths.lines_shared > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_LINE_SHARED", paths.lines_shared);
        if (paths.lines_trimmed > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_LINE_TRIMMED", paths.lines_trimmed);
        if (loops_short > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_LOOP_SHORT", loops_short);
        if (paths.axis_empty > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_AXIS_EMPTY", paths.axis_empty);
        if (paths.no_line > 0)
            DBG_COUNT_ADD("BAOBAB_WALL_NO_LINE", paths.no_line);
        if (debug_enabled(DBG_BAOBAB))
        {
            double line_mm = 0.;
            for (const Polyline &line : paths.lines)
                line_mm += unscaled<double>(line.length());
            dbg_log(DBG_BAOBAB, print_z, "BAOBAB-WALL",
                    "wall=%d cut=%zu lines=%zu line_mm=%.3f short=%zu shared=%zu trimmed=%zu loop_short=%zu "
                    "axis_empty=%zu no_line=%zu loops=%zu at=(%.2f,%.2f)",
                    wall, paths.cut, paths.lines.size(), line_mm, paths.lines_short, paths.lines_shared,
                    paths.lines_trimmed, loops_short, paths.axis_empty, paths.no_line, polylines.size() - loops_from,
                    unscaled<double>(centroid.x()), unscaled<double>(centroid.y()));
        }
        if (dbg_geom_active(DBG_BAOBAB, print_z))
            dbg_geom(DBG_BAOBAB, print_z, "wall_line", paths.lines,
                     "obj=" + std::to_string(object_idx) + " wall=" + std::to_string(wall));
        // The centre lines go after the wall's loops, between beads already printed, chained by nearest
        // end from where the last loop ended.
        const Point *last = polylines.empty() ? nullptr : &polylines.back().points.back();
        for (Polyline &line : chain_polylines(std::move(paths.lines), last))
            polylines.emplace_back(std::move(line));
    }
    extrusion_entities_append_paths(dst, std::move(polylines), {ExtrusionRole::SupportMaterial, flow}, false);
}

// A Baobab base layer: hollow wall loops, plus the lightning fill that fills the canopy's interior.
// Each island is emitted as one fixed-order unit - its boundary walls first, then the fill
// inside them - so the toolpath finishes an island before travelling to the next, and the fill
// always lands on walls that are already printed.
static void baobab_generate_paths(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Flow &flow,
                                  const SupportParameters &support_params, size_t support_layer_id,
                                  const Polylines &fill, const double print_z, const size_t object_idx)
{
    // Rotate the seam by a golden angle per layer: deterministic, and it never stacks.
    const auto seam_angle = float(double(support_layer_id) * 2.399963229728653);
    for (const ExPolygon &island : union_ex(polygons))
    {
        const int walls = island.area() > support_params.baobab_double_wall_area_scaled ? Baobab::wall_count : 1;
        const Polygons island_polys = to_polygons(island);
        auto unit = std::make_unique<ExtrusionEntityCollection>();
        unit->no_sort = true;
        baobab_emit_walls(unit->entities, island_polys, walls, seam_angle, island.contour.centroid(), flow,
                          support_params, print_z, object_idx);
        if (!fill.empty())
            if (Polylines island_fill = intersection_pl(fill, island_polys); !island_fill.empty())
                extrusion_entities_append_paths(unit->entities, chain_polylines(std::move(island_fill)),
                                                {ExtrusionRole::SupportMaterial, flow});
        if (!unit->entities.empty())
            dst.emplace_back(unit.release());
    }
}

// `filled`, when given, receives the regions the paths are drawn in: the polygons closed and smoothed.
static inline void fill_expolygons_with_sheath_generate_paths(ExtrusionEntitiesPtr &dst, const Polygons &polygons,
                                                              Fill *filler, const float density,
                                                              const ExtrusionRole role, const Flow &flow,
                                                              const bool with_sheath, const bool no_sort,
                                                              const bool prefer_clockwise_movements, const double dbg_z,
                                                              const bool dbg_wkt, ExPolygons *filled = nullptr)
{
    if (polygons.empty())
        return;

    if (debug_enabled(DBG_SUPPORT))
    {
        dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH", "in polys=%zu holes=%zu area=%.1f sheath=%d", polygons.size(),
                baobab_count_holes(polygons), area(polygons) * SCALING_FACTOR * SCALING_FACTOR, int(with_sheath));
        if (dbg_wkt)
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH-WKT", "in %s", baobab_wkt(union_ex(polygons)).c_str());
    }

    if (!with_sheath)
    {
        ExPolygons closed = closing_ex(polygons, float(SCALED_EPSILON));
        closed = smooth_outward(std::move(closed), coord_t(flow.scaled_spacing()));
        if (filled != nullptr)
            append(*filled, closed);
        if (debug_enabled(DBG_SUPPORT))
        {
            double area_mm2 = 0.;
            for (const ExPolygon &e : closed)
                area_mm2 += e.area();
            area_mm2 *= SCALING_FACTOR * SCALING_FACTOR;
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH", "closed expolys=%zu area=%.1f", closed.size(), area_mm2);
            if (dbg_wkt)
                dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH-WKT", "closed %s", baobab_wkt(closed).c_str());
        }
        fill_expolygons_generate_paths(dst, std::move(closed), filler, density, role, flow, dbg_z, dbg_wkt);
        return;
    }

    FillParams fill_params;
    fill_params.density = density;
    fill_params.dont_adjust = true;

    const double spacing = flow.scaled_spacing();
    // Clip the sheath path to avoid the extruder to get exactly on the first point of the loop.
    const double clip_length = spacing * 0.15;

    ExPolygons closed_expolys = closing_ex(polygons, float(SCALED_EPSILON),
                                           float(SCALED_EPSILON + 0.5 * flow.scaled_width()));
    closed_expolys = smooth_outward(std::move(closed_expolys), coord_t(spacing));
    if (filled != nullptr)
        append(*filled, closed_expolys);
    if (debug_enabled(DBG_SUPPORT))
    {
        double area_mm2 = 0.;
        for (const ExPolygon &e : closed_expolys)
            area_mm2 += e.area();
        area_mm2 *= SCALING_FACTOR * SCALING_FACTOR;
        dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH", "closed expolys=%zu area=%.1f", closed_expolys.size(), area_mm2);
        if (dbg_wkt)
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH-WKT", "closed %s", baobab_wkt(closed_expolys).c_str());
    }
    for (ExPolygon &expoly : closed_expolys)
    {
        // Don't reorder the skirt and its infills.
        std::unique_ptr<ExtrusionEntityCollection> eec;
        if (no_sort)
        {
            eec = std::make_unique<ExtrusionEntityCollection>();
            eec->no_sort = true;
        }
        ExtrusionEntitiesPtr &out = no_sort ? eec->entities : dst;
        Polylines rings = draw_perimeters(expoly, clip_length, prefer_clockwise_movements);
        if (debug_enabled(DBG_SUPPORT))
        {
            double len_mm = 0.;
            for (const Polyline &pl : rings)
                len_mm += unscaled<double>(pl.length());
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-RING", "rings=%zu len=%.0f clip=%.2f", rings.size(), len_mm,
                    unscaled<double>(clip_length));
            if (dbg_wkt)
                dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-RING-WKT", "%s", support_wkt_lines(rings).c_str());
        }
        extrusion_entities_append_paths(out, std::move(rings), {ExtrusionRole::SupportMaterial, flow}, false);
        // Fill in the rest.
        ExPolygons fill_region = offset_ex(expoly, float(-0.4 * spacing));
        if (debug_enabled(DBG_SUPPORT))
        {
            double area_mm2 = 0.;
            for (const ExPolygon &e : fill_region)
                area_mm2 += e.area();
            area_mm2 *= SCALING_FACTOR * SCALING_FACTOR;
            const Point c = expoly.contour.centroid();
            dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH",
                    "island at=(%.1f,%.1f) rings=%zu fill_regions=%zu fill_area=%.1f", unscaled<double>(c.x()),
                    unscaled<double>(c.y()), expoly.holes.size() + 1, fill_region.size(), area_mm2);
            // A sheath ring with no fill inside prints as a hollow outline.
            if (fill_region.empty())
                dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH-REJ", "reason=fill_region_empty at=(%.1f,%.1f) area=%.1f",
                        unscaled<double>(c.x()), unscaled<double>(c.y()),
                        expoly.area() * SCALING_FACTOR * SCALING_FACTOR);
            if (dbg_wkt && !fill_region.empty())
                dbg_log(DBG_SUPPORT, dbg_z, "SUPPORT-SHEATH-WKT", "fill %s", baobab_wkt(fill_region).c_str());
        }
        fill_expolygons_generate_paths(out, std::move(fill_region), filler, fill_params, density, role, flow, dbg_z,
                                       dbg_wkt);
        if (no_sort && !eec->empty())
            dst.emplace_back(eec.release());
    }
}

// Support layers, partially processed.
struct SupportGeneratorLayerExtruded
{
    SupportGeneratorLayerExtruded &operator=(SupportGeneratorLayerExtruded &&rhs)
    {
        this->layer = rhs.layer;
        this->extrusions = std::move(rhs.extrusions);
        m_polygons_to_extrude = std::move(rhs.m_polygons_to_extrude);
        rhs.layer = nullptr;
        return *this;
    }

    bool empty() const { return layer == nullptr || layer->polygons.empty(); }

    void set_polygons_to_extrude(Polygons &&polygons)
    {
        if (m_polygons_to_extrude == nullptr)
            m_polygons_to_extrude = std::make_unique<Polygons>(std::move(polygons));
        else
            *m_polygons_to_extrude = std::move(polygons);
    }
    Polygons &polygons_to_extrude()
    {
        return (m_polygons_to_extrude == nullptr) ? layer->polygons : *m_polygons_to_extrude;
    }
    const Polygons &polygons_to_extrude() const
    {
        return (m_polygons_to_extrude == nullptr) ? layer->polygons : *m_polygons_to_extrude;
    }

    bool could_merge(const SupportGeneratorLayerExtruded &other) const
    {
        return !this->empty() && !other.empty() && std::abs(this->layer->height - other.layer->height) < EPSILON;
    }

    // Merge regions, perform boolean union over the merged polygons.
    void merge(SupportGeneratorLayerExtruded &&other)
    {
        assert(this->could_merge(other));
        // 1) Merge the rest polygons to extrude, if there are any.
        if (other.m_polygons_to_extrude != nullptr)
        {
            if (m_polygons_to_extrude == nullptr)
            {
                // This layer has no extrusions generated yet, if it has no m_polygons_to_extrude (its area to extrude was not reduced yet).
                assert(this->extrusions.empty());
                m_polygons_to_extrude = std::make_unique<Polygons>(this->layer->polygons);
            }
            Luminary::polygons_append(*m_polygons_to_extrude, std::move(*other.m_polygons_to_extrude));
            *m_polygons_to_extrude = union_safety_offset(*m_polygons_to_extrude);
            other.m_polygons_to_extrude.reset();
        }
        else if (m_polygons_to_extrude != nullptr)
        {
            assert(other.m_polygons_to_extrude == nullptr);
            // The other layer has no extrusions generated yet, if it has no m_polygons_to_extrude (its area to extrude was not reduced yet).
            assert(other.extrusions.empty());
            Luminary::polygons_append(*m_polygons_to_extrude, other.layer->polygons);
            *m_polygons_to_extrude = union_safety_offset(*m_polygons_to_extrude);
        }
        // 2) Merge the extrusions.
        this->extrusions.insert(this->extrusions.end(), other.extrusions.begin(), other.extrusions.end());
        other.extrusions.clear();
        // 3) Merge the infill polygons.
        Luminary::polygons_append(this->layer->polygons, std::move(other.layer->polygons));
        this->layer->polygons = union_safety_offset(this->layer->polygons);
        other.layer->polygons.clear();
    }

    void polygons_append(Polygons &dst) const
    {
        if (layer != NULL && !layer->polygons.empty())
            Luminary::polygons_append(dst, layer->polygons);
    }

    // The source layer. It carries the height.
    SupportGeneratorLayer *layer{nullptr};
    // Collect extrusions. They will be exported sorted by the bottom height.
    ExtrusionEntitiesPtr extrusions;

private:
    // In case the extrusions are non-empty, m_polygons_to_extrude may contain the rest areas yet to be filled by additional support.
    // This is useful mainly for the loop interfaces, which are generated before the zig-zag infills.
    std::unique_ptr<Polygons> m_polygons_to_extrude;
};

typedef std::vector<SupportGeneratorLayerExtruded *> SupportGeneratorLayerExtrudedPtrs;

struct LoopInterfaceProcessor
{
    LoopInterfaceProcessor(coordf_t circle_r)
        : n_contact_loops(0), circle_radius(circle_r), circle_distance(circle_r * 3.)
    {
        // Shape of the top contact area.
        circle.points.reserve(6);
        for (size_t i = 0; i < 6; ++i)
        {
            double angle = double(i) * M_PI / 3.;
            circle.points.push_back(Point(circle_radius * cos(angle), circle_radius * sin(angle)));
        }
    }

    // Generate loop contacts at the top_contact_layer,
    // trim the top_contact_layer->polygons with the areas covered by the loops.
    void generate(SupportGeneratorLayerExtruded &top_contact_layer, const Flow &interface_flow_src) const;

    int n_contact_loops;
    coordf_t circle_radius;
    coordf_t circle_distance;
    Polygon circle;
};

void LoopInterfaceProcessor::generate(SupportGeneratorLayerExtruded &top_contact_layer,
                                      const Flow &interface_flow_src) const
{
    if (n_contact_loops == 0 || top_contact_layer.empty())
        return;

    Flow flow = interface_flow_src.with_height(top_contact_layer.layer->height);

    Polygons overhang_polygons;
    if (top_contact_layer.layer->overhang_polygons != nullptr)
        overhang_polygons = std::move(*top_contact_layer.layer->overhang_polygons);

    // Generate the outermost loop.
    // Find centerline of the external loop (or any other kind of extrusions should the loop be skipped)
    ExPolygons top_contact_expolygons = offset_ex(union_ex(top_contact_layer.layer->polygons),
                                                  -0.5f * flow.scaled_width());

    // Grid size and bit shifts for quick and exact to/from grid coordinates manipulation.
    coord_t circle_grid_resolution = 1;
    {
        // epsilon to account for rounding errors
        coord_t circle_grid_resolution_non_powerof2 = coord_t(2. * circle_distance + 3.);
        while (circle_grid_resolution < circle_grid_resolution_non_powerof2)
        {
            circle_grid_resolution <<= 1;
        }
    }

    struct PointAccessor
    {
        const Point *operator()(const Point &pt) const { return &pt; }
    };
    typedef ClosestPointInRadiusLookup<Point, PointAccessor> ClosestPointLookupType;

    Polygons loops0;
    {
        // find centerline of the external loop of the contours
        // Only consider the loops facing the overhang.
        Polygons external_loops;
        // Holes in the external loops.
        Polygons circles;
        Polygons overhang_with_margin = offset(union_ex(overhang_polygons), 0.5f * flow.scaled_width());
        for (ExPolygons::iterator it_contact_expoly = top_contact_expolygons.begin();
             it_contact_expoly != top_contact_expolygons.end(); ++it_contact_expoly)
        {
            // Store the circle centers placed for an expolygon into a regular grid, hashed by the circle centers.
            ClosestPointLookupType circle_centers_lookup(coord_t(circle_distance - SCALED_EPSILON));
            Points circle_centers;
            Point center_last;
            // For each contour of the expolygon, start with the outer contour, continue with the holes.
            for (size_t i_contour = 0; i_contour <= it_contact_expoly->holes.size(); ++i_contour)
            {
                Polygon &contour = (i_contour == 0) ? it_contact_expoly->contour
                                                    : it_contact_expoly->holes[i_contour - 1];
                const Point *seg_current_pt = nullptr;
                coordf_t seg_current_t = 0.;
                if (!intersection_pl(contour.split_at_first_point(), overhang_with_margin).empty())
                {
                    // The contour is below the overhang at least to some extent.
                    // A contour qualifies as a whole, so circles are placed all the way round it,
                    // not only under the overhang.
                    // Walk around the contour and place circles so their centers are not closer than circle_distance from each other.
                    if (circle_centers.empty())
                    {
                        // Place the first circle.
                        seg_current_pt = &contour.points.front();
                        seg_current_t = 0.;
                        center_last = *seg_current_pt;
                        circle_centers_lookup.insert(center_last);
                        circle_centers.push_back(center_last);
                    }
                    for (Points::const_iterator it = contour.points.begin() + 1; it != contour.points.end(); ++it)
                    {
                        // Is it possible to place a circle on this segment? Is it not too close to any of the circles already placed on this contour?
                        const Point &p1 = *(it - 1);
                        const Point &p2 = *it;
                        // Intersection of a ray (p1, p2) with a circle placed at center_last, with radius of circle_distance.
                        const Vec2d v_seg(coordf_t(p2(0)) - coordf_t(p1(0)), coordf_t(p2(1)) - coordf_t(p1(1)));
                        const Vec2d v_cntr(coordf_t(p1(0) - center_last(0)), coordf_t(p1(1) - center_last(1)));
                        coordf_t a = v_seg.squaredNorm();
                        coordf_t b = 2. * v_seg.dot(v_cntr);
                        coordf_t c = v_cntr.squaredNorm() - circle_distance * circle_distance;
                        coordf_t disc = b * b - 4. * a * c;
                        if (disc > 0.)
                        {
                            // The circle intersects a ray. Avoid the parts of the segment inside the circle.
                            coordf_t t1 = (-b - sqrt(disc)) / (2. * a);
                            coordf_t t2 = (-b + sqrt(disc)) / (2. * a);
                            coordf_t t0 = (seg_current_pt == &p1) ? seg_current_t : 0.;
                            // Take the lowest t in <t0, 1.>, excluding <t1, t2>.
                            coordf_t t;
                            if (t0 <= t1)
                                t = t0;
                            else if (t2 <= 1.)
                                t = t2;
                            else
                            {
                                // Try the following segment.
                                seg_current_pt = nullptr;
                                continue;
                            }
                            seg_current_pt = &p1;
                            seg_current_t = t;
                            center_last = Point(p1(0) + coord_t(v_seg(0) * t), p1(1) + coord_t(v_seg(1) * t));
                            // It has been verified that the new point is far enough from center_last.
                            // Ensure, that it is far enough from all the centers.
                            std::pair<const Point *, coordf_t> circle_closest = circle_centers_lookup.find(center_last);
                            if (circle_closest.first != nullptr)
                            {
                                --it;
                                continue;
                            }
                        }
                        else
                        {
                            // All of the segment is outside the circle. Take the first point.
                            seg_current_pt = &p1;
                            seg_current_t = 0.;
                            center_last = p1;
                        }
                        // Place the first circle.
                        circle_centers_lookup.insert(center_last);
                        circle_centers.push_back(center_last);
                    }
                    external_loops.push_back(std::move(contour));
                    for (const Point &center : circle_centers)
                    {
                        circles.push_back(circle);
                        circles.back().translate(center);
                    }
                }
            }
        }
        // Apply a pattern to the external loops.
        loops0 = diff(external_loops, circles);
    }

    Polylines loop_lines;
    {
        // make more loops
        Polygons loop_polygons = loops0;
        for (int i = 1; i < n_contact_loops; ++i)
            polygons_append(loop_polygons, opening(loops0, i * flow.scaled_spacing() + 0.5f * flow.scaled_spacing(),
                                                   0.5f * flow.scaled_spacing()));
        // Clip such loops to the side oriented towards the object.
        // Collect split points, so they will be recognized after the clipping.
        // At the split points the clipped pieces will be stitched back together.
        loop_lines.reserve(loop_polygons.size());
        std::unordered_map<Point, int, PointHash> map_split_points;
        for (Polygons::const_iterator it = loop_polygons.begin(); it != loop_polygons.end(); ++it)
        {
            assert(map_split_points.find(it->first_point()) == map_split_points.end());
            map_split_points[it->first_point()] = -1;
            loop_lines.push_back(it->split_at_first_point());
        }
        loop_lines = intersection_pl(loop_lines, expand(overhang_polygons, scale_(SUPPORT_MATERIAL_MARGIN)));
        // Because a closed loop has been split to a line, loop_lines may contain continuous segments split to 2 pieces.
        // Try to connect them.
        for (int i_line = 0; i_line < int(loop_lines.size()); ++i_line)
        {
            Polyline &polyline = loop_lines[i_line];
            auto it = map_split_points.find(polyline.first_point());
            if (it != map_split_points.end())
            {
                // This is a stitching point.
                // If this assert triggers, multiple source polygons likely intersected at this point.
                assert(it->second != -2);
                if (it->second < 0)
                {
                    // First occurence.
                    it->second = i_line;
                }
                else
                {
                    // Second occurence. Join the lines.
                    Polyline &polyline_1st = loop_lines[it->second];
                    assert(polyline_1st.first_point() == it->first || polyline_1st.last_point() == it->first);
                    if (polyline_1st.first_point() == it->first)
                        polyline_1st.reverse();
                    polyline_1st.append(std::move(polyline));
                    it->second = -2;
                }
                continue;
            }
            it = map_split_points.find(polyline.last_point());
            if (it != map_split_points.end())
            {
                // This is a stitching point.
                // If this assert triggers, multiple source polygons likely intersected at this point.
                assert(it->second != -2);
                if (it->second < 0)
                {
                    // First occurence.
                    it->second = i_line;
                }
                else
                {
                    // Second occurence. Join the lines.
                    Polyline &polyline_1st = loop_lines[it->second];
                    assert(polyline_1st.first_point() == it->first || polyline_1st.last_point() == it->first);
                    if (polyline_1st.first_point() == it->first)
                        polyline_1st.reverse();
                    polyline.reverse();
                    polyline_1st.append(std::move(polyline));
                    it->second = -2;
                }
            }
        }
        // Remove empty lines.
        remove_degenerate(loop_lines);
    }

    // add the contact infill area to the interface area
    // note that growing loops by $circle_radius ensures no tiny
    // extrusions are left inside the circles; however it creates
    // a very large gap between loops and contact_infill_polygons, so maybe another
    // solution should be found to achieve both goals
    // Store the trimmed polygons into a separate polygon set, so the original infill area remains intact for
    // "modulate by layer thickness".
    top_contact_layer.set_polygons_to_extrude(
        diff(top_contact_layer.layer->polygons, offset(loop_lines, float(circle_radius * 1.1))));

    // Transform loops into ExtrusionPath objects.
    extrusion_entities_append_paths(top_contact_layer.extrusions, std::move(loop_lines),
                                    {ExtrusionRole::SupportMaterialInterface, flow});
}

#ifdef PREFLIGHT_DEBUG
static std::string dbg_index_to_color(int idx)
{
    if (idx < 0)
        return "yellow";
    idx = idx % 3;
    switch (idx)
    {
    case 0:
        return "red";
    case 1:
        return "green";
    default:
        return "blue";
    }
}
#endif /* PREFLIGHT_DEBUG */

// When extruding a bottom interface layer over an object, the bottom interface layer is extruded in thin air.
// Tiny extrusions are better avoided and it is always better to anchor the thread to an existing support structure if possible.
// Therefore the bottom interface spots are expanded a bit. The expanded regions may overlap with another bottom interface layers,
// leading to over extrusion, where they overlap. The over extrusion is better avoided as it often makes the interface layers
// to stick too firmly to the object.
//
// Modulate thickness (increase bottom_z) of extrusions_in_out generated for this_layer
// if they overlap with overlapping_layers, whose print_z is above this_layer.bottom_z() and below this_layer.print_z.
static void modulate_extrusion_by_overlapping_layers(
    // Extrusions generated for this_layer.
    ExtrusionEntitiesPtr &extrusions_in_out, const SupportGeneratorLayer &this_layer,
    // Multiple layers overlapping with this_layer, sorted bottom up.
    const SupportGeneratorLayersPtr &overlapping_layers)
{
    size_t n_overlapping_layers = overlapping_layers.size();
    if (n_overlapping_layers == 0 || extrusions_in_out.empty())
        // The extrusions do not overlap with any other extrusion.
        return;

    // Get the initial extrusion parameters.
    // The first entity may be ExtrusionPath or ExtrusionMultiPath - handle both.
    ExtrusionPath *extrusion_path_template = dynamic_cast<ExtrusionPath *>(extrusions_in_out.front());
    if (extrusion_path_template == nullptr)
    {
        // Try ExtrusionMultiPath - organic support may generate these
        if (ExtrusionMultiPath *multipath = dynamic_cast<ExtrusionMultiPath *>(extrusions_in_out.front()))
        {
            if (!multipath->paths.empty())
                extrusion_path_template = &multipath->paths.front();
        }
    }
    if (extrusion_path_template == nullptr)
        // Cannot get extrusion template, skip modulation for this layer
        return;
    ExtrusionRole extrusion_role = extrusion_path_template->role();
    float extrusion_width = extrusion_path_template->width();

    struct ExtrusionPathFragment
    {
        ExtrusionFlow flow;
        Polylines polylines;
    };

    // Split the extrusions by the overlapping layers, reduce their extrusion rate.
    // The last path_fragment is from this_layer.
    std::vector<ExtrusionPathFragment> path_fragments(n_overlapping_layers + 1,
                                                      ExtrusionPathFragment{extrusion_path_template->attributes()});
    // Don't use it, it will be released.
    extrusion_path_template = nullptr;

#ifdef PREFLIGHT_DEBUG
    static int iRun = 0;
    ++iRun;
    BoundingBox bbox;
    for (size_t i_overlapping_layer = 0; i_overlapping_layer < n_overlapping_layers; ++i_overlapping_layer)
    {
        const SupportGeneratorLayer &overlapping_layer = *overlapping_layers[i_overlapping_layer];
        bbox.merge(get_extents(overlapping_layer.polygons));
    }
    for (ExtrusionEntitiesPtr::const_iterator it = extrusions_in_out.begin(); it != extrusions_in_out.end(); ++it)
    {
        ExtrusionPath *path = dynamic_cast<ExtrusionPath *>(*it);
        assert(path != nullptr);
        bbox.merge(get_extents(path->polyline));
    }
    SVG svg(debug_out_path("support-fragments-%d-%lf.svg", iRun, this_layer.print_z).c_str(), bbox);
    const float transparency = 0.5f;
    // Filled polygons for the overlapping regions.
    svg.draw(union_ex(this_layer.polygons), dbg_index_to_color(-1), transparency);
    for (size_t i_overlapping_layer = 0; i_overlapping_layer < n_overlapping_layers; ++i_overlapping_layer)
    {
        const SupportGeneratorLayer &overlapping_layer = *overlapping_layers[i_overlapping_layer];
        svg.draw(union_ex(overlapping_layer.polygons), dbg_index_to_color(int(i_overlapping_layer)), transparency);
    }
    // Contours of the overlapping regions.
    svg.draw(to_polylines(this_layer.polygons), dbg_index_to_color(-1), scale_(0.2));
    for (size_t i_overlapping_layer = 0; i_overlapping_layer < n_overlapping_layers; ++i_overlapping_layer)
    {
        const SupportGeneratorLayer &overlapping_layer = *overlapping_layers[i_overlapping_layer];
        svg.draw(to_polylines(overlapping_layer.polygons), dbg_index_to_color(int(i_overlapping_layer)), scale_(0.1));
    }
    // Fill extrusion, the source.
    for (ExtrusionEntitiesPtr::const_iterator it = extrusions_in_out.begin(); it != extrusions_in_out.end(); ++it)
    {
        ExtrusionPath *path = dynamic_cast<ExtrusionPath *>(*it);
        std::string color_name;
        switch ((it - extrusions_in_out.begin()) % 9)
        {
        case 0:
            color_name = "magenta";
            break;
        case 1:
            color_name = "deepskyblue";
            break;
        case 2:
            color_name = "coral";
            break;
        case 3:
            color_name = "goldenrod";
            break;
        case 4:
            color_name = "orange";
            break;
        case 5:
            color_name = "olivedrab";
            break;
        case 6:
            color_name = "blueviolet";
            break;
        case 7:
            color_name = "brown";
            break;
        default:
            color_name = "orchid";
            break;
        }
        svg.draw(path->polyline, color_name, scale_(0.2));
    }
#endif /* PREFLIGHT_DEBUG */

    // End points of the original paths.
    std::vector<std::pair<Point, Point>> path_ends;
    // Collect the paths of this_layer.
    {
        Polylines &polylines = path_fragments.back().polylines;
        for (ExtrusionEntity *ee : extrusions_in_out)
        {
            for (Polyline &pl : ee->as_polylines())
            {
                path_ends.emplace_back(std::pair<Point, Point>(pl.points.front(), pl.points.back()));
                polylines.emplace_back(std::move(pl));
            }
            delete ee;
        }
    }
    // Destroy the original extrusion paths, their polylines were moved to path_fragments already.
    // This will be the destination for the new paths.
    extrusions_in_out.clear();

    // Fragment the path segments by overlapping layers. The overlapping layers are sorted by an increasing print_z.
    // Trim by the highest overlapping layer first.
    for (int i_overlapping_layer = int(n_overlapping_layers) - 1; i_overlapping_layer >= 0; --i_overlapping_layer)
    {
        const SupportGeneratorLayer &overlapping_layer = *overlapping_layers[i_overlapping_layer];
        ExtrusionPathFragment &frag = path_fragments[i_overlapping_layer];
        Polygons polygons_trimming = offset(union_ex(overlapping_layer.polygons), float(scale_(0.5 * extrusion_width)));
        frag.polylines = intersection_pl(path_fragments.back().polylines, polygons_trimming);
        path_fragments.back().polylines = diff_pl(path_fragments.back().polylines, polygons_trimming);
        // Adjust the extrusion parameters for a reduced layer height and a non-bridging flow (nozzle_dmr = -1, does not matter).
        assert(this_layer.print_z > overlapping_layer.print_z);
        frag.flow.height = float(this_layer.print_z - overlapping_layer.print_z);
        frag.flow.mm3_per_mm = Flow(frag.flow.width, frag.flow.height, -1.f).mm3_per_mm();
#ifdef PREFLIGHT_DEBUG
        svg.draw(frag.polylines, dbg_index_to_color(i_overlapping_layer), scale_(0.1));
#endif /* PREFLIGHT_DEBUG */
    }

#ifdef PREFLIGHT_DEBUG
    svg.draw(path_fragments.back().polylines, dbg_index_to_color(-1), scale_(0.1));
    svg.Close();
#endif /* PREFLIGHT_DEBUG */

    // Now chain the split segments using hashing and a nearly exact match, maintaining the order of segments.
    // Create a single ExtrusionPath or ExtrusionEntityCollection per source ExtrusionPath.
    // Map of fragment start/end points to a pair of <i_overlapping_layer, i_polyline_in_layer>
    // Because a non-exact matching is used for the end points, a multi-map is used.
    // As the clipper library may reverse the order of some clipped paths, store both ends into the map.
    struct ExtrusionPathFragmentEnd
    {
        ExtrusionPathFragmentEnd(size_t alayer_idx, size_t apolyline_idx, bool ais_start)
            : layer_idx(alayer_idx), polyline_idx(apolyline_idx), is_start(ais_start)
        {
        }
        size_t layer_idx;
        size_t polyline_idx;
        bool is_start;
    };
    class ExtrusionPathFragmentEndPointAccessor
    {
    public:
        ExtrusionPathFragmentEndPointAccessor(const std::vector<ExtrusionPathFragment> &path_fragments)
            : m_path_fragments(path_fragments)
        {
        }
        // Return an end point of a fragment, or nullptr if the fragment has been consumed already.
        const Point *operator()(const ExtrusionPathFragmentEnd &fragment_end) const
        {
            const Polyline &polyline = m_path_fragments[fragment_end.layer_idx].polylines[fragment_end.polyline_idx];
            return polyline.points.empty()
                       ? nullptr
                       : (fragment_end.is_start ? &polyline.points.front() : &polyline.points.back());
        }

    private:
        ExtrusionPathFragmentEndPointAccessor &operator=(const ExtrusionPathFragmentEndPointAccessor &)
        {
            return *this;
        }

        const std::vector<ExtrusionPathFragment> &m_path_fragments;
    };
    const coord_t search_radius = 7;
    ClosestPointInRadiusLookup<ExtrusionPathFragmentEnd, ExtrusionPathFragmentEndPointAccessor> map_fragment_starts(
        search_radius, ExtrusionPathFragmentEndPointAccessor(path_fragments));
    for (size_t i_overlapping_layer = 0; i_overlapping_layer <= n_overlapping_layers; ++i_overlapping_layer)
    {
        const Polylines &polylines = path_fragments[i_overlapping_layer].polylines;
        for (size_t i_polyline = 0; i_polyline < polylines.size(); ++i_polyline)
        {
            // Map a starting point of a polyline to a pair of <layer, polyline>
            if (polylines[i_polyline].points.size() >= 2)
            {
                map_fragment_starts.insert(ExtrusionPathFragmentEnd(i_overlapping_layer, i_polyline, true));
                map_fragment_starts.insert(ExtrusionPathFragmentEnd(i_overlapping_layer, i_polyline, false));
            }
        }
    }

    // For each source path:
    for (size_t i_path = 0; i_path < path_ends.size(); ++i_path)
    {
        const Point &pt_start = path_ends[i_path].first;
        const Point &pt_end = path_ends[i_path].second;
        Point pt_current = pt_start;
        // Find a chain of fragments with the original / reduced print height.
        ExtrusionMultiPath multipath;
        for (;;)
        {
            // Find a closest end point to pt_current.
            std::pair<const ExtrusionPathFragmentEnd *, coordf_t> end_and_dist2 = map_fragment_starts.find(pt_current);
            // There may be a bug in Clipper flipping the order of two last points in a fragment?
            // assert(end_and_dist2.first != nullptr);
            assert(end_and_dist2.first == nullptr || end_and_dist2.second < search_radius * search_radius);
            if (end_and_dist2.first == nullptr)
            {
                // New fragment connecting to pt_current was not found.
                // Verify that the last point found is close to the original end point of the unfragmented path.
                //const double d2 = (pt_end - pt_current).cast<double>.squaredNorm();
                //assert(d2 < coordf_t(search_radius * search_radius));
                // End of the path.
                break;
            }
            const ExtrusionPathFragmentEnd &fragment_end_min = *end_and_dist2.first;
            // Fragment to consume.
            ExtrusionPathFragment &frag = path_fragments[fragment_end_min.layer_idx];
            Polyline &frag_polyline = frag.polylines[fragment_end_min.polyline_idx];
            // Path to append the fragment to.
            ExtrusionPath *path = multipath.paths.empty() ? nullptr : &multipath.paths.back();
            if (path != nullptr)
            {
                // Verify whether the path is compatible with the current fragment.
                assert(this_layer.layer_type == SupporLayerType::BottomContact || path->height() != frag.flow.height ||
                       path->mm3_per_mm() != frag.flow.mm3_per_mm);
                if (path->height() != frag.flow.height || path->mm3_per_mm() != frag.flow.mm3_per_mm)
                    path = nullptr;
                // Merging with the previous path. This can only happen if the current layer was reduced by a base layer, which was split into a base and interface layer.
            }
            if (path == nullptr)
            {
                // Allocate a new path.
                multipath.paths.emplace_back(ExtrusionAttributes{extrusion_role, frag.flow});
                path = &multipath.paths.back();
            }
            // The Clipper library may flip the order of the clipped polylines arbitrarily.
            // Reverse the source polyline, if connecting to the end.
            if (!fragment_end_min.is_start)
                frag_polyline.reverse();
            // Enforce exact overlap of the end points of successive fragments.
            assert(frag_polyline.points.front() == pt_current);
            frag_polyline.points.front() = pt_current;
            // Don't repeat the first point.
            if (!path->polyline.points.empty())
                path->polyline.points.pop_back();
            // Consume the fragment's polyline, remove it from the input fragments, so it will be ignored the next time.
            path->polyline.append(std::move(frag_polyline));
            frag_polyline.points.clear();
            pt_current = path->polyline.points.back();
            if (pt_current == pt_end)
            {
                // End of the path.
                break;
            }
        }
        if (!multipath.paths.empty())
        {
            if (multipath.paths.size() == 1)
            {
                // This path was not fragmented.
                extrusions_in_out.push_back(new ExtrusionPath(std::move(multipath.paths.front())));
            }
            else
            {
                // This path was fragmented. Copy the collection as a whole object, so the order inside the collection will not be changed
                // during the chaining of extrusions_in_out.
                extrusions_in_out.push_back(new ExtrusionMultiPath(std::move(multipath)));
            }
        }
    }
    // If there are any non-consumed fragments, add them separately.
    // Fragments the chaining above could not reconnect are emitted as separate paths.
    for (ExtrusionPathFragment &fragment : path_fragments)
        extrusion_entities_append_paths(extrusions_in_out, std::move(fragment.polylines),
                                        {extrusion_role, fragment.flow});
}

void clip_extrusion_entities(ExtrusionEntitiesPtr &entities, const ExPolygons &clip_regions)
{
    if (clip_regions.empty())
        return;

    // Forward declaration for recursion
    std::function<void(ExtrusionEntitiesPtr &)> clip_recursive;
    clip_recursive = [&clip_regions, &clip_recursive](ExtrusionEntitiesPtr &entities)
    {
        ExtrusionEntitiesPtr new_entities;
        new_entities.reserve(entities.size());

        for (ExtrusionEntity *entity : entities)
        {
            if (ExtrusionPath *path = dynamic_cast<ExtrusionPath *>(entity))
            {
                // Clip this path - subtract_expolygons returns parts OUTSIDE the clip region
                ExtrusionEntityCollection clipped;
                path->subtract_expolygons(clip_regions, &clipped);

                if (!clipped.empty())
                {
                    for (ExtrusionEntity *clipped_entity : clipped.entities)
                    {
                        new_entities.push_back(clipped_entity);
                    }
                    clipped.entities.clear();
                }
                delete path;
            }
            else if (ExtrusionMultiPath *multipath = dynamic_cast<ExtrusionMultiPath *>(entity))
            {
                ExtrusionPaths clipped_paths;
                for (ExtrusionPath &subpath : multipath->paths)
                {
                    ExtrusionEntityCollection clipped;
                    subpath.subtract_expolygons(clip_regions, &clipped);
                    for (ExtrusionEntity *clipped_entity : clipped.entities)
                    {
                        if (ExtrusionPath *clipped_path = dynamic_cast<ExtrusionPath *>(clipped_entity))
                        {
                            clipped_paths.push_back(std::move(*clipped_path));
                            delete clipped_path;
                        }
                        else
                        {
                            new_entities.push_back(clipped_entity);
                        }
                    }
                    clipped.entities.clear();
                }
                if (!clipped_paths.empty())
                {
                    new_entities.push_back(new ExtrusionMultiPath(std::move(clipped_paths)));
                }
                delete multipath;
            }
            else if (ExtrusionEntityCollection *collection = dynamic_cast<ExtrusionEntityCollection *>(entity))
            {
                clip_recursive(collection->entities);
                if (!collection->empty())
                {
                    new_entities.push_back(collection);
                }
                else
                {
                    delete collection;
                }
            }
            else if (ExtrusionLoop *loop = dynamic_cast<ExtrusionLoop *>(entity))
            {
                ExtrusionPaths clipped_paths;
                for (ExtrusionPath &subpath : loop->paths)
                {
                    ExtrusionEntityCollection clipped;
                    subpath.subtract_expolygons(clip_regions, &clipped);
                    for (ExtrusionEntity *clipped_entity : clipped.entities)
                    {
                        if (ExtrusionPath *clipped_path = dynamic_cast<ExtrusionPath *>(clipped_entity))
                        {
                            clipped_paths.push_back(std::move(*clipped_path));
                            delete clipped_path;
                        }
                        else
                        {
                            new_entities.push_back(clipped_entity);
                        }
                    }
                    clipped.entities.clear();
                }
                if (!clipped_paths.empty())
                {
                    if (clipped_paths.size() == 1)
                    {
                        new_entities.push_back(new ExtrusionPath(std::move(clipped_paths.front())));
                    }
                    else
                    {
                        new_entities.push_back(new ExtrusionMultiPath(std::move(clipped_paths)));
                    }
                }
                delete loop;
            }
            else
            {
                new_entities.push_back(entity);
            }
        }

        entities = std::move(new_entities);
    };

    clip_recursive(entities);
}

void weld_extrusion_entities(ExtrusionEntitiesPtr &entities, const ExPolygons &region, const Polylines &lines,
                             const ExPolygons &guard, const coord_t reach, BlockWeldTotals &totals,
                             std::vector<WeldPiece> *loop_pieces)
{
    if (region.empty() && guard.empty())
        return;

    const BoundingBox region_bbox = get_extents(region);
    const BoundingBox guard_bbox = get_extents(guard);

    // Counts a path of another role that has more than its width inside the guard.
    auto count_in_guard = [&guard, &guard_bbox, &totals](const ExtrusionPath &path)
    {
        if (guard.empty() || path.polyline.size() < 2 || !guard_bbox.overlap(get_extents(path.polyline)))
            return;
        double inside = 0.;
        for (const Polyline &pl : intersection_pl(path.polyline, guard))
            inside += pl.length();
        if (inside > scaled<double>(double(path.width())))
            ++totals.interface_in_block;
    };

    // Welds one base path. Returns false when the path stands as it is: the weld does not touch
    // it, or it removes nothing of it (a path that only runs through a part of the region that
    // holds no line). Otherwise `kept` holds the polylines that stay of it, in the order and
    // direction of the path; none when the path is removed.
    // `whole_entity` tells that the path is an entity of its own and not a sub-path. Such a path
    // may be a wall loop: one opened by a seam gap, its ends closer than its width, or one that
    // starts with an anchor hook. An anchored loop the weld removes something of is welded once
    // more from the first vertex of its loop on, which is a loop opened by a seam gap, and that
    // result is the one used and counted: what is kept of it are arcs with no hook. `cut_loop` is
    // set when `kept` holds the pieces of a wall loop. A cut path that is not a wall loop is
    // counted.
    auto weld_base_path = [&region, &region_bbox, &lines, reach,
                           &totals](const ExtrusionPath &path, const bool whole_entity, Polylines &kept, bool &cut_loop)
    {
        kept.clear();
        cut_loop = false;
        // A path whose bounding box misses the region's does not enter it.
        if (region.empty() || path.polyline.size() < 2 || !region_bbox.overlap(get_extents(path.polyline)))
            return false;
        // The shortest piece worth printing is as long as the path is wide, and a path whose ends
        // are closer than that is a loop opened at its seam.
        const coord_t min_length = scaled<coord_t>(double(path.width()));
        BlockWeld weld = weld_path_to_block(path.polyline, region, lines, reach, min_length);
        // The path comes back whole, point for point.
        const bool whole = !weld.dropped && weld.slivers == 0 && weld.kept.size() == 1 &&
                           weld.kept.front() == path.polyline;
        if (whole)
        {
            // Nothing of the path is removed: its entity stays, an anchor hook included. It is not
            // a cut path; only `through` counts it, by the runs it kept whole.
            totals.through += weld.through;
            return false;
        }

        bool loop = false;
        if (whole_entity)
        {
            // The anchor hook is 6 spacings long.
            const size_t loop_start = anchored_loop_start(path.polyline, min_length, 7 * min_length);
            if (loop_start != 0 && loop_start + 1 < path.polyline.size())
            {
                loop = true;
                Polyline loop_only;
                loop_only.points.assign(path.polyline.points.begin() + std::ptrdiff_t(loop_start),
                                        path.polyline.points.end());
                weld = weld_path_to_block(loop_only, region, lines, reach, min_length);
            }
            else
            {
                loop = (path.polyline.points.back() - path.polyline.points.front()).cast<double>().norm() <
                       double(min_length);
            }
        }

        totals.cut_ends += weld.cut_ends;
        totals.joined += weld.joined;
        totals.through += weld.through;
        totals.no_line += weld.no_line;
        totals.slivers += weld.slivers;
        totals.length_before_mm += unscaled<double>(path.polyline.length());
        if (weld.dropped)
        {
            ++totals.paths_dropped;
        }
        else
        {
            ++totals.paths_cut;
            if (!loop)
                ++totals.open_cut;
        }
        cut_loop = loop;
        for (Polyline &pl : weld.kept)
        {
            // A piece without two points cannot be extruded; it counts as a sliver.
            if (!pl.is_valid())
            {
                ++totals.slivers;
                continue;
            }
            totals.length_after_mm += unscaled<double>(pl.length());
            kept.emplace_back(std::move(pl));
        }
        return true;
    };

    // Welds the sub-paths of a multi-path or a loop one by one, so a joint between two sub-paths
    // is an end of each. Returns false when every sub-path stands as it is. Otherwise `pieces`
    // holds what stays, in order: the sub-paths left alone and the kept pieces of the others.
    auto weld_sub_paths = [&count_in_guard, &weld_base_path](const ExtrusionPaths &paths, ExtrusionPaths &pieces)
    {
        pieces.clear();
        bool changed = false;
        bool cut_loop = false;
        Polylines kept;
        for (size_t i = 0; i < paths.size(); ++i)
        {
            const ExtrusionPath &sub = paths[i];
            const bool base = sub.role() == ExtrusionRole::SupportMaterial;
            if (!base)
                count_in_guard(sub);
            if (base && weld_base_path(sub, false, kept, cut_loop))
            {
                if (!changed)
                {
                    // The sub-paths before this one stand as they are.
                    pieces.assign(paths.begin(), paths.begin() + std::ptrdiff_t(i));
                    changed = true;
                }
                for (Polyline &pl : kept)
                    pieces.emplace_back(std::move(pl), sub.attributes());
            }
            else if (changed)
                pieces.emplace_back(sub);
        }
        return changed;
    };

    // Appends what stays of a welded multi-path or loop. Consecutive pieces where one starts at the
    // end of the other go together into one multi-path; every other piece is a path of its own.
    auto append_runs = [](ExtrusionEntitiesPtr &dst, ExtrusionPaths &pieces)
    {
        for (size_t begin = 0; begin < pieces.size();)
        {
            if (pieces[begin].empty())
            {
                ++begin;
                continue;
            }
            size_t end = begin + 1;
            while (end < pieces.size() && !pieces[end].empty() &&
                   pieces[end - 1].last_point() == pieces[end].first_point())
                ++end;
            if (end - begin == 1)
                dst.push_back(new ExtrusionPath(std::move(pieces[begin])));
            else
            {
                ExtrusionMultiPath *run = new ExtrusionMultiPath();
                run->paths.assign(std::make_move_iterator(pieces.begin() + std::ptrdiff_t(begin)),
                                  std::make_move_iterator(pieces.begin() + std::ptrdiff_t(end)));
                dst.push_back(run);
            }
            begin = end;
        }
    };

    // Forward declaration for recursion
    std::function<void(ExtrusionEntitiesPtr &)> weld_recursive;
    weld_recursive = [&count_in_guard, &weld_base_path, &weld_sub_paths, &append_runs, &weld_recursive,
                      loop_pieces](ExtrusionEntitiesPtr &nested)
    {
        ExtrusionEntitiesPtr new_entities;
        new_entities.reserve(nested.size());
        Polylines kept;
        ExtrusionPaths pieces;
        bool cut_loop = false;

        for (ExtrusionEntity *entity : nested)
        {
            if (ExtrusionPath *path = dynamic_cast<ExtrusionPath *>(entity))
            {
                if (path->role() != ExtrusionRole::SupportMaterial)
                {
                    count_in_guard(*path);
                    new_entities.push_back(path);
                }
                else if (weld_base_path(*path, true, kept, cut_loop))
                {
                    for (Polyline &pl : kept)
                    {
                        // A copy of the source path, so its type, attributes and direction stand.
                        ExtrusionPath *piece = static_cast<ExtrusionPath *>(path->clone());
                        piece->polyline = std::move(pl);
                        new_entities.push_back(piece);
                        // The piece of a cut wall loop is reported with the list it sits in:
                        // `nested`, which takes these entities over below. That list is a member
                        // of the layer or of a collection, and a collection is deleted here only
                        // when it holds nothing, so the address holds as long as the piece does.
                        if (cut_loop && loop_pieces != nullptr)
                            loop_pieces->push_back({&nested, piece});
                    }
                    delete path;
                }
                else
                {
                    new_entities.push_back(path);
                }
            }
            else if (ExtrusionMultiPath *multipath = dynamic_cast<ExtrusionMultiPath *>(entity))
            {
                if (weld_sub_paths(multipath->paths, pieces))
                {
                    append_runs(new_entities, pieces);
                    delete multipath;
                }
                else
                {
                    new_entities.push_back(multipath);
                }
            }
            else if (ExtrusionEntityCollection *collection = dynamic_cast<ExtrusionEntityCollection *>(entity))
            {
                weld_recursive(collection->entities);
                if (!collection->empty())
                {
                    new_entities.push_back(collection);
                }
                else
                {
                    delete collection;
                }
            }
            else if (ExtrusionLoop *loop = dynamic_cast<ExtrusionLoop *>(entity))
            {
                // What stays of a cut loop is open, so it becomes paths.
                if (weld_sub_paths(loop->paths, pieces))
                {
                    append_runs(new_entities, pieces);
                    delete loop;
                }
                else
                {
                    new_entities.push_back(loop);
                }
            }
            else
            {
                new_entities.push_back(entity);
            }
        }

        nested = std::move(new_entities);
    };

    weld_recursive(entities);
}

// Whether the polyline has two points that differ, so it can be extruded.
static bool has_two_distinct_points(const Polyline &polyline)
{
    for (size_t i = 1; i < polyline.points.size(); ++i)
        if (polyline.points[i] != polyline.points.front())
            return true;
    return false;
}

void splice_extrusion_entities(ExtrusionEntitiesPtr &block_entities, ExtrusionEntitiesPtr &later_entities,
                               std::vector<WeldPiece> &pieces, const ExPolygons &sparse_base_filled,
                               const ExPolygons &keep_out, const coord_t fuse, BlockSpliceTotals &totals)
{
    const size_t num_pieces = pieces.size();
    totals.pieces += num_pieces;
    if (pieces.empty())
        return;

    // The pieces offered to the splice, as indices into `pieces`. A piece that enters keep_out is
    // not offered: the layer merge clips the later layer there. Neither is a piece that is not in
    // the list it was reported with, which could not be taken out of the later layer afterwards.
    // That is tested first: a piece is read only when its list still holds it.
    std::vector<size_t> offered;
    Polylines piece_lines;
    for (size_t i = 0; i < pieces.size(); ++i)
    {
        const WeldPiece &piece = pieces[i];
        if (piece.container == nullptr || piece.path == nullptr ||
            std::find(piece.container->begin(), piece.container->end(), piece.path) == piece.container->end() ||
            !has_two_distinct_points(piece.path->polyline))
            continue;
        if (!keep_out.empty() && !intersection_pl(piece.path->polyline, keep_out).empty())
            continue;
        offered.emplace_back(i);
        piece_lines.emplace_back(piece.path->polyline);
    }

    // A path lies in the block when every one of its points is inside the region the sparse base
    // was drawn in or on its outline. The region is grown by the fuse distance, so a point that
    // was computed on the outline counts.
    const ExPolygons block_region = offset_ex(sparse_base_filled, float(fuse));
    const std::vector<BoundingBox> block_bboxes = get_extents_vector(block_region);
    auto lies_in_block = [&block_region, &block_bboxes](const Polyline &polyline)
    {
        // The island the point before was found in is tried first.
        size_t last = 0;
        for (const Point &point : polyline.points)
        {
            bool inside = false;
            for (size_t k = 0; k < block_region.size() && !inside; ++k)
            {
                const size_t i = (last + k) % block_region.size();
                if (block_bboxes[i].contains(point) && block_region[i].contains(point))
                {
                    inside = true;
                    last = i;
                }
            }
            if (!inside)
                return false;
        }
        return !polyline.points.empty();
    };

    // The strokes of the block, in the order the entities are met, nested collections included.
    // A path of the base role that lies in the block is a stroke of one part. A multi-path is a
    // stroke of its paths when they are of the base role, each starts exactly where the one before
    // ends, and at least one of them lies in the block: a stroke built by an earlier splice
    // carries pieces, which lie outside it. Other multi-paths, and loops, are not spliced into.
    struct BlockStroke
    {
        ExtrusionEntity *entity = nullptr;
        std::vector<const ExtrusionPath *> parts;
    };
    std::vector<BlockStroke> strokes;
    std::function<void(const ExtrusionEntitiesPtr &)> collect_strokes;
    collect_strokes = [&strokes, &lies_in_block, &collect_strokes](const ExtrusionEntitiesPtr &nested)
    {
        for (ExtrusionEntity *entity : nested)
        {
            if (entity->is_collection())
            {
                collect_strokes(static_cast<const ExtrusionEntityCollection *>(entity)->entities);
            }
            else if (const ExtrusionPath *path = dynamic_cast<const ExtrusionPath *>(entity))
            {
                if (path->role() == ExtrusionRole::SupportMaterial && has_two_distinct_points(path->polyline) &&
                    lies_in_block(path->polyline))
                    strokes.push_back({entity, {path}});
            }
            else if (const ExtrusionMultiPath *multipath = dynamic_cast<const ExtrusionMultiPath *>(entity))
            {
                BlockStroke stroke;
                stroke.entity = entity;
                bool meets = !multipath->paths.empty();
                bool in_block = false;
                for (size_t i = 0; i < multipath->paths.size() && meets; ++i)
                {
                    const ExtrusionPath &part = multipath->paths[i];
                    meets = part.role() == ExtrusionRole::SupportMaterial && has_two_distinct_points(part.polyline) &&
                            (i == 0 || multipath->paths[i - 1].last_point() == part.first_point());
                    in_block = in_block || (meets && lies_in_block(part.polyline));
                    stroke.parts.emplace_back(&part);
                }
                if (meets && in_block)
                    strokes.emplace_back(std::move(stroke));
            }
        }
    };
    if (!offered.empty())
        collect_strokes(block_entities);

    // What becomes of every block stroke, and the entities that take its place: none when all of
    // its parts moved into the strokes built for other block strokes.
    enum class Fate
    {
        Keep,   // the entity stays as it is
        Replace // the entity gives way to the strokes built for it
    };
    std::vector<Fate> fate(strokes.size(), Fate::Keep);
    std::vector<ExtrusionEntitiesPtr> replacement(strokes.size());
    // Per offered piece: it sits in a stroke that was built.
    std::vector<char> spliced(offered.size(), 0);
    size_t num_moved = 0;
    bool any_replaced = false;

    if (!offered.empty() && !strokes.empty())
    {
        std::vector<Polylines> block(strokes.size());
        for (size_t b = 0; b < strokes.size(); ++b)
            for (const ExtrusionPath *part : strokes[b].parts)
                block[b].emplace_back(part->polyline);

        // A piece end is joined to a stroke within half the piece's width, so the two extrusions
        // touch. An inner wall is nested in an outer one when its joints lie within 4 widths of
        // the outer wall's. Where a piece joined at one end, or a piece that joins two paths, can
        // be spliced two ways, the way that leaves fewer extrusions under 10 mm is taken. A run
        // of block path that a piece replaces is printed when it is longer than those 10 mm.
        const coord_t width = scaled<coord_t>(double(pieces[offered.front()].path->width()));
        BlockSplice splice = splice_into_block(block, piece_lines, width / 2 + fuse, 4 * width, scaled<coord_t>(10.));
        totals.spliced += splice.spliced;
        totals.nested += splice.nested;
        totals.bridged += splice.bridged;
        totals.tailed += splice.tailed;
        totals.kept_apart += splice.kept_apart;
        totals.edge_dropped_mm += unscaled<double>(splice.edge_dropped);

        const size_t num_strokes = std::min(splice.strokes.size(), splice.stroke_of_block.size());
        // The block stroke a result stroke takes the place of, or npos when it names none.
        static constexpr size_t npos = size_t(-1);
        auto home_of = [&splice, &strokes](const size_t s)
        {
            return splice.stroke_of_block[s] < strokes.size() ? splice.stroke_of_block[s] : npos;
        };
        // The source path of a part, or nullptr when the part names none.
        auto source_of = [&strokes, &pieces, &offered](const SplicePart &part) -> const ExtrusionPath *
        {
            if (!part.from_block)
                return part.index < offered.size() ? pieces[offered[part.index]].path : nullptr;
            return part.index < strokes.size() && part.sub < strokes[part.index].parts.size()
                       ? strokes[part.index].parts[part.sub]
                       : nullptr;
        };

        // A stroke may carry parts of block strokes other than the one it takes the place of: a
        // piece that joins two block paths makes one stroke of both. Block strokes tied together
        // this way are built together or not at all, so no part of the block is lost or doubled.
        std::vector<size_t> group(strokes.size());
        for (size_t b = 0; b < group.size(); ++b)
            group[b] = b;
        auto group_of = [&group](size_t b)
        {
            while (group[b] != b)
                b = group[b] = group[group[b]];
            return b;
        };
        // Whether parts of the block stroke sit in a stroke that takes the place of another one.
        std::vector<char> moved_away(strokes.size(), 0);
        for (size_t s = 0; s < num_strokes; ++s)
        {
            size_t tie = home_of(s);
            for (const SplicePart &part : splice.strokes[s])
                if (part.from_block && part.index < strokes.size())
                {
                    if (tie == npos)
                        tie = part.index;
                    else
                        group[group_of(part.index)] = group_of(tie);
                    if (part.index != home_of(s))
                        moved_away[part.index] = 1;
                }
        }

        // A stroke can be built when it takes the place of a block stroke, every part of it names
        // its source and has two distinct points, and every part starts exactly where the part
        // before it ends. When one stroke cannot be built, none of its group is: those block
        // strokes keep their entities and the pieces in them stay in the later layer.
        std::vector<char> group_broken(strokes.size(), 0);
        if (splice.strokes.size() != splice.stroke_of_block.size())
        {
            // Some stroke has no block stroke to take the place of: nothing is built.
            ++totals.broken;
            std::fill(group_broken.begin(), group_broken.end(), char(1));
        }
        for (size_t s = 0; s < num_strokes; ++s)
        {
            const std::vector<SplicePart> &parts = splice.strokes[s];
            bool sound = home_of(s) != npos && !parts.empty();
            for (size_t k = 0; k < parts.size() && sound; ++k)
                sound = source_of(parts[k]) != nullptr && has_two_distinct_points(parts[k].polyline) &&
                        (k == 0 || parts[k - 1].polyline.points.back() == parts[k].polyline.points.front());
            if (sound)
                continue;
            ++totals.broken;
            if (home_of(s) != npos)
                group_broken[group_of(home_of(s))] = 1;
            for (const SplicePart &part : parts)
                if (part.from_block && part.index < strokes.size())
                    group_broken[group_of(part.index)] = 1;
        }

        // The result strokes of every block stroke, in the order they came back.
        std::vector<std::vector<size_t>> strokes_of(strokes.size());
        for (size_t s = 0; s < num_strokes; ++s)
            if (home_of(s) != npos)
                strokes_of[home_of(s)].emplace_back(s);

        for (size_t b = 0; b < strokes.size(); ++b)
        {
            if (group_broken[group_of(b)])
                continue;
            if (strokes_of[b].empty())
            {
                // All of it sits in the strokes of other block strokes, or nothing came back for
                // it and it stays.
                if (moved_away[b])
                    fate[b] = Fate::Replace;
                continue;
            }
            // A stroke that came back as it went in, part for part and point for point, keeps its
            // entity.
            if (strokes_of[b].size() == 1 && splice.strokes[strokes_of[b].front()].size() == strokes[b].parts.size())
            {
                const std::vector<SplicePart> &parts = splice.strokes[strokes_of[b].front()];
                bool same = true;
                for (size_t k = 0; k < parts.size() && same; ++k)
                    same = parts[k].from_block && parts[k].index == b && parts[k].sub == k &&
                           parts[k].polyline == strokes[b].parts[k]->polyline;
                if (same)
                    continue;
            }
            // Every other stroke is a multi-path of plain paths, one per part, each with the
            // attributes of the path it came from, so every part keeps its own flow.
            fate[b] = Fate::Replace;
            for (const size_t s : strokes_of[b])
            {
                ExtrusionMultiPath *stroke = new ExtrusionMultiPath();
                stroke->paths.reserve(splice.strokes[s].size());
                for (SplicePart &part : splice.strokes[s])
                {
                    const ExtrusionPath *source = source_of(part);
                    if (!part.from_block)
                        spliced[part.index] = 1;
                    stroke->paths.emplace_back(std::move(part.polyline), source->attributes());
                }
                replacement[b].emplace_back(stroke);
            }
        }
        for (size_t b = 0; b < strokes.size(); ++b)
            any_replaced = any_replaced || fate[b] == Fate::Replace;
    }

    if (any_replaced)
    {
        // The block's lists are walked in the order the strokes were collected in, so the next
        // stroke met is the next one collected. The new strokes go where the block stroke was, in
        // its own list and never in a collection of their own, and the entity they replace is
        // deleted. A collection left empty is deleted.
        size_t next = 0;
        std::function<void(ExtrusionEntitiesPtr &)> rebuild;
        rebuild = [&strokes, &fate, &replacement, &next, &rebuild](ExtrusionEntitiesPtr &nested)
        {
            ExtrusionEntitiesPtr new_entities;
            new_entities.reserve(nested.size());
            for (ExtrusionEntity *entity : nested)
            {
                if (entity->is_collection())
                {
                    ExtrusionEntityCollection *collection = static_cast<ExtrusionEntityCollection *>(entity);
                    rebuild(collection->entities);
                    if (!collection->empty())
                        new_entities.push_back(collection);
                    else
                        delete collection;
                }
                else if (next < strokes.size() && strokes[next].entity == entity)
                {
                    const size_t b = next++;
                    if (fate[b] == Fate::Keep)
                    {
                        new_entities.push_back(entity);
                    }
                    else
                    {
                        new_entities.insert(new_entities.end(), replacement[b].begin(), replacement[b].end());
                        delete entity;
                    }
                }
                else
                {
                    new_entities.push_back(entity);
                }
            }
            nested = std::move(new_entities);
        };
        rebuild(block_entities);

        // A spliced piece prints with the block: it leaves the later layer. The lists the pieces
        // were reported with are all still there, a collection is deleted only after the last
        // piece is taken out.
        for (size_t k = 0; k < offered.size(); ++k)
            if (spliced[k])
            {
                WeldPiece &piece = pieces[offered[k]];
                const auto it = std::find(piece.container->begin(), piece.container->end(), piece.path);
                if (it == piece.container->end())
                    continue;
                piece.container->erase(it);
                delete piece.path;
                piece.path = nullptr;
                ++num_moved;
            }
        std::function<void(ExtrusionEntitiesPtr &)> drop_empty;
        drop_empty = [&drop_empty](ExtrusionEntitiesPtr &nested)
        {
            ExtrusionEntitiesPtr new_entities;
            new_entities.reserve(nested.size());
            for (ExtrusionEntity *entity : nested)
            {
                ExtrusionEntityCollection *collection = entity->is_collection()
                                                            ? static_cast<ExtrusionEntityCollection *>(entity)
                                                            : nullptr;
                if (collection != nullptr)
                    drop_empty(collection->entities);
                if (collection != nullptr && collection->empty())
                    delete collection;
                else
                    new_entities.push_back(entity);
            }
            nested = std::move(new_entities);
        };
        drop_empty(later_entities);
        // `pieces` goes back holding the pieces that were left.
        pieces.erase(std::remove_if(pieces.begin(), pieces.end(),
                                    [](const WeldPiece &piece) { return piece.path == nullptr; }),
                     pieces.end());
    }

    // What is left prints as an extrusion of its own.
    totals.left += num_pieces - num_moved;
}

double extrusion_entities_length_mm(const ExtrusionEntitiesPtr &entities)
{
    double length = 0.;
    for (const ExtrusionEntity *entity : entities)
        if (entity->is_collection())
            length += extrusion_entities_length_mm(static_cast<const ExtrusionEntityCollection *>(entity)->entities);
        else
            length += unscaled<double>(entity->length());
    return length;
}

std::vector<size_t> support_layer_merge_order(const std::vector<coordf_t> &print_zs)
{
    // A layer is "below" another when its print z is more than EPSILON lower, the test the merge
    // pairs layers by. Grouping from the lowest layer of each group keeps the order a strict weak
    // ordering for any print z, and on layers where that test is transitive the groups are the
    // layers it calls equal.
    const auto below = [&print_zs](size_t a, size_t b)
    {
        return print_zs[a] < print_zs[b] - EPSILON;
    };
    std::vector<size_t> by_z(print_zs.size());
    std::iota(by_z.begin(), by_z.end(), size_t(0));
    std::sort(by_z.begin(), by_z.end(), [&print_zs](size_t a, size_t b)
              { return print_zs[a] < print_zs[b] || (print_zs[a] == print_zs[b] && a < b); });
    std::vector<size_t> group(print_zs.size(), 0);
    size_t group_lowest = by_z.empty() ? 0 : by_z.front();
    size_t num_group = 0;
    for (const size_t idx : by_z)
    {
        if (below(group_lowest, idx))
        {
            ++num_group;
            group_lowest = idx;
        }
        group[idx] = num_group;
    }
    std::vector<size_t> order(print_zs.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::sort(order.begin(), order.end(),
              [&group](size_t a, size_t b) { return group[a] < group[b] || (group[a] == group[b] && a < b); });
    return order;
}

namespace
{
// The own support settings of every object whose support step is running.
std::mutex own_settings_mutex;
std::unordered_map<const PrintObject *, SupportOwnSettings> own_settings_by_object;
} // namespace

SupportOwnSettingsScope::SupportOwnSettingsScope(const PrintObject &object) : m_object(object)
{
    std::scoped_lock<std::mutex> lock(own_settings_mutex);
    own_settings_by_object[&object] = SupportOwnSettings{object.config().support_material_auto.value,
                                                         object.config().support_material_style.value};
}

SupportOwnSettingsScope::~SupportOwnSettingsScope()
{
    std::scoped_lock<std::mutex> lock(own_settings_mutex);
    own_settings_by_object.erase(&m_object);
}

t_config_option_keys support_config_diff(const PrintObjectConfig &config, const PrintObjectConfig &new_config,
                                         const SupportOwnSettings *own)
{
    if (own == nullptr)
        return config.diff(new_config);
    t_config_option_keys diff;
    for (const t_config_option_key &key : config.keys())
    {
        bool differs = false;
        if (key == "support_material_auto")
            differs = own->support_material_auto != new_config.support_material_auto.value;
        else if (key == "support_material_style")
            differs = own->support_material_style != new_config.support_material_style.value;
        else
        {
            const ConfigOption *option = config.option(key);
            const ConfigOption *new_option = new_config.option(key);
            differs = option != nullptr && new_option != nullptr && *option != *new_option;
        }
        if (differs)
            diff.emplace_back(key);
    }
    return diff;
}

t_config_option_keys object_config_diff(const PrintObject &object, const PrintObjectConfig &new_config)
{
    // Held while the object's config is read. The scope around the step's writes cannot begin or end
    // meanwhile, and while it lives the two settings are taken from it, never from the config.
    std::scoped_lock<std::mutex> lock(own_settings_mutex);
    const auto it = own_settings_by_object.find(&object);
    const SupportOwnSettings *own = it == own_settings_by_object.end() ? nullptr : &it->second;
    // An edit compared while the object's support step was running. Counted outside a slice.
    if (own != nullptr)
        DBG_COUNT_LOAD("SUPPORT_OWN_SETTINGS_COMPARED");
    return support_config_diff(object.config(), new_config, own);
}

SupportMaterialStyle object_support_style(const PrintObject &object)
{
    // The step cannot begin or end while the lock is held, so the config is read only when no pass has written
    // over it
    std::scoped_lock<std::mutex> lock(own_settings_mutex);
    const auto it = own_settings_by_object.find(&object);
    return it == own_settings_by_object.end() ? object.config().support_material_style.value
                                              : it->second.support_material_style;
}

// Support layer that is covered by some form of dense interface.
static constexpr const std::initializer_list<SupporLayerType> support_types_interface{SupporLayerType::RaftInterface,
                                                                                      SupporLayerType::BottomContact,
                                                                                      SupporLayerType::BottomInterface,
                                                                                      SupporLayerType::TopContact,
                                                                                      SupporLayerType::TopInterface};

SupportGeneratorLayersPtr generate_support_layers(PrintObject &object, const SupportGeneratorLayersPtr &raft_layers,
                                                  const SupportGeneratorLayersPtr &bottom_contacts,
                                                  const SupportGeneratorLayersPtr &top_contacts,
                                                  const SupportGeneratorLayersPtr &intermediate_layers,
                                                  const SupportGeneratorLayersPtr &interface_layers,
                                                  const SupportGeneratorLayersPtr &base_interface_layers)
{
    // Install support layers into the object.
    // A support layer installed on a PrintObject has a unique print_z.
    SupportGeneratorLayersPtr layers_sorted;
    layers_sorted.reserve(raft_layers.size() + bottom_contacts.size() + top_contacts.size() +
                          intermediate_layers.size() + interface_layers.size() + base_interface_layers.size());
    append(layers_sorted, raft_layers);
    append(layers_sorted, bottom_contacts);
    append(layers_sorted, top_contacts);
    append(layers_sorted, intermediate_layers);
    append(layers_sorted, interface_layers);
    append(layers_sorted, base_interface_layers);
    // Sort the layers lexicographically by a raising print_z and a decreasing height.
    std::sort(layers_sorted.begin(), layers_sorted.end(), [](auto *l1, auto *l2) { return *l1 < *l2; });
    int layer_id = 0;
    int layer_id_interface = 0;
    // The object may already hold the support layers of an earlier pass. This call appends its
    // own after them and looks only among its own for the layer under a contact.
    const size_t num_prior_support_layers = object.support_layers().size();
    for (size_t i = 0; i < layers_sorted.size();)
    {
        // Find the last layer with roughly the same print_z, find the minimum layer height of all.
        // Due to the floating point inaccuracies, the print_z may not be the same even if in theory they should.
        size_t j = i + 1;
        coordf_t zmax = layers_sorted[i]->print_z + EPSILON;
        for (; j < layers_sorted.size() && layers_sorted[j]->print_z <= zmax; ++j)
            ;
        // Assign an average print_z to the set of layers with nearly equal print_z.
        coordf_t zavg = 0.5 * (layers_sorted[i]->print_z + layers_sorted[j - 1]->print_z);
        coordf_t height_min = layers_sorted[i]->height;
        bool empty = true;
        // For snug supports, layers where the direction of the support interface shall change are accounted for.
        size_t num_interfaces = 0;
        size_t num_top_contacts = 0;
        double top_contact_bottom_z = 0;
        for (size_t u = i; u < j; ++u)
        {
            SupportGeneratorLayer &layer = *layers_sorted[u];
            if (!layer.polygons.empty())
            {
                empty = false;
                num_interfaces += one_of(layer.layer_type, support_types_interface);
                if (layer.layer_type == SupporLayerType::TopContact)
                {
                    ++num_top_contacts;
                    assert(num_top_contacts <= 1);
                    // All top contact layers sharing this print_z shall also share bottom_z.
                    //assert(num_top_contacts == 1 || (top_contact_bottom_z - layer.bottom_z) < EPSILON);
                    top_contact_bottom_z = layer.bottom_z;
                }
            }
            layer.print_z = zavg;
            height_min = std::min(height_min, layer.height);
        }
        if (!empty)
        {
            // Here the upper_layer and lower_layer pointers are left to null at the support layers,
            // as they are never used. These pointers are candidates for removal.
            bool this_layer_contacts_only = num_top_contacts > 0 && num_top_contacts == num_interfaces;
            size_t this_layer_id_interface = layer_id_interface;
            if (this_layer_contacts_only)
            {
                // Find a supporting layer for its interface ID.
                const SupportLayerPtrs &installed = object.support_layers();
                for (size_t k = installed.size(); k > num_prior_support_layers; --k)
                    if (const SupportLayer &other_layer = *installed[k - 1];
                        std::abs(other_layer.print_z - top_contact_bottom_z) < EPSILON)
                    {
                        // other_layer supports this top contact layer. Assign a different support interface direction to this layer
                        // from the layer that supports it.
                        this_layer_id_interface = other_layer.interface_id() + 1;
                    }
            }
            object.add_support_layer(layer_id++, this_layer_id_interface, height_min, zavg);
            if (num_interfaces && !this_layer_contacts_only)
                ++layer_id_interface;
        }
        i = j;
    }
    return layers_sorted;
}
void generate_support_toolpaths(SupportLayerPtrs &support_layers, const PrintObjectConfig &config,
                                const SupportParameters &support_params, const SlicingParameters &slicing_params,
                                const SupportGeneratorLayersPtr &raft_layers,
                                const SupportGeneratorLayersPtr &bottom_contacts,
                                const SupportGeneratorLayersPtr &top_contacts,
                                const SupportGeneratorLayersPtr &intermediate_layers,
                                const SupportGeneratorLayersPtr &interface_layers,
                                const SupportGeneratorLayersPtr &base_interface_layers, const bool baobab,
                                const BaobabCanopyFootprints *baobab_canopy_footprints, const bool record_regions)
{
    if (baobab && debug_enabled(DBG_BAOBAB))
    {
        // Hole census of what will PRINT, per layer category: a hole here becomes a wall
        // around a void in the print. The canopy must agree with these polygons and with
        // nothing upstream of them.
        baobab_debug_layer_census("BAOBAB-PRINT", "contacts", top_contacts);
        baobab_debug_layer_census("BAOBAB-PRINT", "interfaces", interface_layers);
        baobab_debug_layer_census("BAOBAB-PRINT", "base_interfaces", base_interface_layers);
        baobab_debug_layer_census("BAOBAB-PRINT", "base", intermediate_layers);
        baobab_debug_layer_census("BAOBAB-PRINT", "bottom_contacts", bottom_contacts);
    }
    else
    {
        // The same census for every other generator, under the generic support category.
        support_debug_layer_census("SUPPORT-PRINT", "contacts", top_contacts);
        support_debug_layer_census("SUPPORT-PRINT", "interfaces", interface_layers);
        support_debug_layer_census("SUPPORT-PRINT", "base_interfaces", base_interface_layers);
        support_debug_layer_census("SUPPORT-PRINT", "base", intermediate_layers);
        support_debug_layer_census("SUPPORT-PRINT", "bottom_contacts", bottom_contacts);
    }

    // Baobab fill. A lightning tree grown inside the hollow canopies: the interface sheet lands on
    // it instead of bridging the whole mouth. Seeded only where a layer's interior has nothing
    // above it - the canopy rims - so the slender trunks stay empty. Built once, read per layer.
    std::unique_ptr<FillLightning::Generator> baobab_fill;
    std::vector<Polygons> baobab_interiors;
    std::unordered_map<const SupportGeneratorLayer *, size_t> baobab_layer_of;
    size_t baobab_fill_layers = 0;
    if (baobab)
    {
        const Flow &base_flow = support_params.support_material_flow;
        // The fill region reaches half a spacing back into the wall band, so tree roots
        // grounded on its boundary fuse with the innermost wall loop instead of stopping a
        // half bead short of it.
        const auto wall_band = coord_t(0.5 * base_flow.scaled_width() +
                                       (double(Baobab::wall_count) - 0.5) * base_flow.scaled_spacing());
        baobab_interiors.resize(intermediate_layers.size());
        // Interiors before the canopy restriction: the next layer's wall loops may run over them.
        std::vector<Polygons> baobab_raw_interiors(intermediate_layers.size());
        size_t fill_layers_nonempty = 0, fill_layers_in_canopy = 0;
        for (size_t i = 0; i < intermediate_layers.size(); ++i)
            if (const SupportGeneratorLayer *layer = intermediate_layers[i]; layer != nullptr)
            {
                baobab_layer_of[layer] = i;
                baobab_interiors[i] = offset(union_(layer->polygons), -float(wall_band));
                baobab_raw_interiors[i] = baobab_interiors[i];
                // A canopy gets a fill; a trunk bore stays empty. The canopy footprints are the
                // authority on which is which.
                if (baobab_canopy_footprints != nullptr && !baobab_interiors[i].empty())
                {
                    ++fill_layers_nonempty;
                    const auto it = baobab_canopy_footprints->find(int64_t(std::llround(layer->print_z * 1000.)));
                    if (it == baobab_canopy_footprints->end())
                        baobab_interiors[i].clear();
                    else
                    {
                        baobab_interiors[i] = intersection(baobab_interiors[i], it->second);
                        fill_layers_in_canopy += !baobab_interiors[i].empty();
                    }
                }
            }
        if (baobab_canopy_footprints != nullptr)
            dbg_log(DBG_BAOBAB, 0., "BAOBAB-FILL", "stack_layers=%zu in_canopy=%zu trunk_only=%zu",
                    fill_layers_nonempty, fill_layers_in_canopy, fill_layers_nonempty - fill_layers_in_canopy);
        const auto wall_supporting_radius = scaled<coord_t>(slicing_params.layer_height);
        // Wall loops of the next layer that run over this layer's interior outside the canopy: a
        // trunk that merged into a canopy on this layer and separates again above has its loops
        // over a bore the canopy restriction emptied. Those strips get fill too, seeded as tips
        // so the tree grounds them. Only islands that also hold canopy interior qualify, so a
        // merge of two bare trunks adds nothing. Loops within a layer height, or within one
        // layer of lean, of this layer's own wall are held by that wall and excluded, so a
        // leaning or stepping tube adds nothing either.
        const auto wall_hold = scaled<coord_t>(
            std::max(slicing_params.layer_height,
                     std::tan(Geometry::deg2rad(config.support_baobab_angle.value)) * slicing_params.layer_height));
        std::vector<Polygons> under_wall(intermediate_layers.size());
        // Where tips may be seeded: the canopy interiors plus the strips. The fill outline
        // (baobab_interiors) additionally opens the bore of any island that carries a strip: a
        // tip grounds on the nearest outline edge unless a tree node is nearer, so a strip that
        // is an island of its own would ground on its own edge and print a stub. With the bore
        // open, the tip grounds on the canopy's tree or the island's wall and the branch crosses
        // the bore to reach it. No tips are seeded in the bore, so nothing else grows there.
        std::vector<Polygons> baobab_seed(baobab_interiors);
        size_t dbg_under_wall_layers = 0, dbg_islands_opened = 0;
        double dbg_under_wall_area = 0.;
        for (size_t i = 0; i + 1 < intermediate_layers.size(); ++i)
        {
            const SupportGeneratorLayer *layer = intermediate_layers[i];
            const SupportGeneratorLayer *above = intermediate_layers[i + 1];
            // The layer above must be the next printed layer; the stack is compacted, so test z.
            if (layer == nullptr || above == nullptr || above->polygons.empty() || baobab_raw_interiors[i].empty() ||
                baobab_interiors[i].empty() || std::abs(above->bottom_z - layer->print_z) > EPSILON)
                continue;
            const Polygons walls_above = diff(union_(above->polygons), baobab_raw_interiors[i + 1]);
            // Loops over the canopy interior already stand on fill; only loops over the bore count.
            const Polygons strip = diff(intersection(offset(baobab_raw_interiors[i], -float(wall_hold)), walls_above),
                                        baobab_interiors[i]);
            if (strip.empty())
                continue;
            Polygons kept, opened;
            for (ExPolygon &island : union_ex(baobab_raw_interiors[i]))
            {
                Polygons island_polys = to_polygons(std::move(island));
                if (intersection(island_polys, baobab_interiors[i]).empty())
                    continue;
                Polygons on_island = intersection(strip, island_polys);
                // A loop sliver under 2 mm2 bridges its void on its own; do not open a bore for it.
                if (on_island.empty() || area(on_island) < 2. * sqr(scaled<double>(1.)))
                    continue;
                append(kept, std::move(on_island));
                append(opened, std::move(island_polys));
                ++dbg_islands_opened;
            }
            if (kept.empty())
                continue;
            baobab_seed[i] = union_(baobab_seed[i], kept);
            baobab_interiors[i] = union_(baobab_interiors[i], opened);
            dbg_under_wall_area += area(kept) * SCALING_FACTOR * SCALING_FACTOR;
            under_wall[i] = std::move(kept);
            ++dbg_under_wall_layers;
        }
        // Fill seeded under loops that the canopy restriction alone would have left over a void,
        // and the bores opened to reach them.
        dbg_log(DBG_SUPPORT | DBG_BAOBAB, 0., "BAOBAB-FILL-UNDERWALL", "layers=%zu islands=%zu area=%.1f",
                dbg_under_wall_layers, dbg_islands_opened, dbg_under_wall_area);
        // The tree build reads the top layer's extents, so it must not be empty.
        baobab_fill_layers = baobab_interiors.size();
        while (baobab_fill_layers > 0 && baobab_interiors[baobab_fill_layers - 1].empty())
            --baobab_fill_layers;

        if (baobab_fill_layers > 1)
        {
            std::vector<Polygons> outlines(baobab_interiors.begin(), baobab_interiors.begin() + baobab_fill_layers);
            std::vector<Polygons> overhang(baobab_fill_layers);
            const Polygons nothing_above;
            // Tips go where the seed region is not covered by the seed region above; an opened
            // bore is neither seeded nor counted as cover.
            for (size_t i = 0; i < baobab_fill_layers; ++i)
            {
                const Polygons &above = i + 1 < baobab_fill_layers ? baobab_seed[i + 1] : nothing_above;
                overhang[i] = opening(diff(offset(baobab_seed[i], -float(wall_supporting_radius)), above),
                                      float(SCALED_EPSILON), float(SCALED_EPSILON));
                if (!under_wall[i].empty())
                    overhang[i] = union_(overhang[i], under_wall[i]);
            }
            const auto width = float(base_flow.scaled_width());
            baobab_fill = std::make_unique<FillLightning::Generator>(
                std::move(outlines), std::move(overhang), width,
                coord_t(double(width) * 100. / support_params.baobab_canopy_density_percent), wall_supporting_radius,
                wall_supporting_radius, wall_supporting_radius, []() {});
        }
    }

    // loop_interface_processor with a given circle radius.
    LoopInterfaceProcessor loop_interface_processor(1.5 *
                                                    support_params.support_material_interface_flow.scaled_width());
    loop_interface_processor.n_contact_loops = config.support_material_interface_contact_loops ? 1 : 0;

    std::vector<float> angles{support_params.base_angle};
    if (config.support_material_pattern == smpRectilinearGrid)
        angles.push_back(support_params.interface_angle);

    BoundingBox bbox_object(Point(-scale_(1.), -scale_(1.0)), Point(scale_(1.), scale_(1.)));

    //    const coordf_t link_max_length_factor = 3.;
    const coordf_t link_max_length_factor = 0.;

    // A pass that runs after another pass of the object is given its own layers only, so the
    // object holds more support layers than this call draws on.
    const bool after_another_pass = !support_layers.empty() && support_layers.front()->object() != nullptr &&
                                    support_layers.front()->object()->support_layers().size() > support_layers.size();
    // The support layers of the passes that ran before this one. The object adds each pass's layers
    // after those of the passes before it.
    const SupportLayerPtrs *earlier_layers = after_another_pass ? &support_layers.front()->object()->support_layers()
                                                                : nullptr;
    const size_t num_earlier_layers = after_another_pass ? earlier_layers->size() - support_layers.size() : 0;

    // Insert the raft base layers.
    auto n_raft_layers = std::min<size_t>(support_layers.size(), std::max(0, int(slicing_params.raft_layers()) - 1));

    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, n_raft_layers),
        [&support_layers, &raft_layers, &intermediate_layers, &config, &support_params, &slicing_params, &bbox_object,
         link_max_length_factor, earlier_layers, num_earlier_layers,
         record_regions](const tbb::blocked_range<size_t> &range)
        {
            for (size_t support_layer_id = range.begin(); support_layer_id < range.end(); ++support_layer_id)
            {
                assert(support_layer_id < raft_layers.size());
                SupportLayer &support_layer = *support_layers[support_layer_id];
                assert(support_layer.support_fills.entities.empty());
                SupportGeneratorLayer &raft_layer = *raft_layers[support_layer_id];

                std::unique_ptr<Fill> filler_interface = std::unique_ptr<Fill>(
                    Fill::new_from_type(support_params.raft_interface_fill_pattern));
                std::unique_ptr<Fill> filler_support = std::unique_ptr<Fill>(
                    Fill::new_from_type(support_params.base_fill_pattern));
                filler_interface->set_bounding_box(bbox_object);
                filler_support->set_bounding_box(bbox_object);

                // Print the tree supports cutting through the raft with the exception of the 1st layer, where a full support layer will be printed below
                // both the raft and the trees.
                // Trim the raft layers with the tree polygons.
                const Polygons &tree_polygons = support_layer_id > 0 && support_layer_id < intermediate_layers.size() &&
                                                        is_approx(intermediate_layers[support_layer_id]->print_z,
                                                                  support_layer.print_z)
                                                    ? intermediate_layers[support_layer_id]->polygons
                                                    : Polygons();

                // An object has one raft, drawn by the first pass that reaches each place. A pass that
                // runs after another fills only the part of its raft that the rafts of the earlier passes
                // do not already fill at this height. Its own trees through the raft are drawn whole.
                Polygons earlier_raft;
                for (size_t i = 0; i < num_earlier_layers; ++i)
                    if (const SupportLayer *earlier = (*earlier_layers)[i];
                        earlier != nullptr && !earlier->raft_filled.empty() &&
                        std::abs(earlier->print_z - support_layer.print_z) < EPSILON)
                        polygons_append(earlier_raft, to_polygons(earlier->raft_filled));
                // On a raft interface layer, contact_polygons are the areas of the support columns.
                const Polygons no_columns;
                const Polygons &columns_own = raft_layer.contact_polygons == nullptr ? no_columns
                                                                                     : *raft_layer.contact_polygons;
                const bool fills_columns = support_layer_id > 0 && support_layer_id >= slicing_params.base_raft_layers;
                Polygons raft_trimmed, columns_trimmed;
                if (!earlier_raft.empty())
                {
                    raft_trimmed = diff(raft_layer.polygons, earlier_raft);
                    double removed = area(intersection(raft_layer.polygons, earlier_raft));
                    if (fills_columns && !columns_own.empty())
                    {
                        columns_trimmed = diff(columns_own, earlier_raft);
                        removed += area(intersection(columns_own, earlier_raft));
                    }
                    removed *= SCALING_FACTOR * SCALING_FACTOR;
                    // A sliver under 0.01 mm2 is not counted.
                    if (removed > 0.01)
                    {
                        DBG_COUNT("SUPPORT_RAFT_TRIMMED_EARLIER_PASS");
                        dbg_log(DBG_SUPPORT, support_layer.print_z, "SUPPORT-RAFT",
                                "trimmed earlier_pass raft_layer=%zu removed=%.1f", support_layer_id, removed);
                    }
                }
                const Polygons &raft_polygons = earlier_raft.empty() ? raft_layer.polygons : raft_trimmed;
                const Polygons &columns = earlier_raft.empty() ? columns_own : columns_trimmed;
                const Polygons &to_infill_polygons = (support_layer_id < slicing_params.base_raft_layers)
                                                         ? raft_polygons
                                                         : columns;
                // Records where this layer's raft is drawn, for the passes that run after this one.
                if (record_regions)
                {
                    Polygons filled = raft_polygons;
                    if (support_layer_id > 0)
                    {
                        polygons_append(filled, to_infill_polygons);
                        polygons_append(filled, tree_polygons);
                    }
                    support_layer.raft_filled = union_ex(filled);
                }

                // Print the support base below the support columns, or the support base for the support columns plus the contacts.
                if (support_layer_id > 0)
                {
                    // Trees may cut through the raft layers down to a print bed.
                    Flow flow(float(support_params.support_material_flow.width()), float(raft_layer.height),
                              support_params.support_material_flow.nozzle_diameter());
                    if (!to_infill_polygons.empty())
                    {
                        Fill *filler = filler_support.get();
                        filler->angle = support_params.raft_angle_base;
                        filler->spacing = support_params.support_material_flow.spacing();
                        // Without this, bounding_width=0 causes positive offset which breaks rectilinear fill
                        filler->bounding_width = filler->spacing;
                        filler->link_max_length = coord_t(
                            scale_(filler->spacing * link_max_length_factor / support_params.support_density));
                        fill_expolygons_with_sheath_generate_paths(
                            // Destination
                            support_layer.support_fills.entities,
                            // Regions to fill
                            tree_polygons.empty() ? to_infill_polygons : diff(to_infill_polygons, tree_polygons),
                            // Filler and its parameters
                            filler, float(support_params.support_density),
                            // Extrusion parameters
                            ExtrusionRole::SupportMaterial, flow, support_params.with_sheath, false,
                            support_params.prefer_clockwise_movements, support_layer.print_z, false);
                    }
                    if (!tree_polygons.empty())
                        tree_supports_generate_paths(support_layer.support_fills.entities, tree_polygons, flow,
                                                     support_params);
                }

                Fill *filler = filler_interface.get();
                Flow flow = support_params.first_layer_flow;
                float density = 0.f;
                if (support_layer_id == 0)
                {
                    // Base flange.
                    filler->angle = support_params.raft_angle_1st_layer;
                    filler->spacing = support_params.first_layer_flow.spacing();
                    filler->bounding_width = filler->spacing;
                    density = float(config.raft_first_layer_density.value * 0.01);
                }
                else if (support_layer_id >= slicing_params.base_raft_layers)
                {
                    filler->angle = support_params.raft_interface_angle(support_layer.interface_id());
                    // We don't use $base_flow->spacing because we need a constant spacing
                    // value that guarantees that all layers are correctly aligned.
                    filler->spacing = support_params.support_material_flow.spacing();
                    filler->bounding_width = filler->spacing;
                    flow = Flow(float(support_params.raft_interface_flow.width()), float(raft_layer.height),
                                support_params.raft_interface_flow.nozzle_diameter());
                    density = float(support_params.raft_interface_density);
                }
                else
                    continue;
                filler->link_max_length = coord_t(scale_(filler->spacing * link_max_length_factor / density));
                fill_expolygons_with_sheath_generate_paths(
                    // Destination
                    support_layer.support_fills.entities,
                    // Regions to fill
                    tree_polygons.empty() ? raft_polygons : diff(raft_polygons, tree_polygons),
                    // Filler and its parameters
                    filler, density,
                    // Extrusion parameters
                    (support_layer_id < slicing_params.base_raft_layers) ? ExtrusionRole::SupportMaterial
                                                                         : ExtrusionRole::SupportMaterialInterface,
                    flow,
                    // sheath at first layer
                    support_layer_id == 0, support_layer_id == 0, support_params.prefer_clockwise_movements,
                    support_layer.print_z, support_layer_id == 0);
            }
        });

    struct LayerCacheItem
    {
        LayerCacheItem(SupportGeneratorLayerExtruded *layer_extruded = nullptr) : layer_extruded(layer_extruded) {}
        SupportGeneratorLayerExtruded *layer_extruded;
        std::vector<SupportGeneratorLayer *> overlapping;
    };
    struct LayerCache
    {
        SupportGeneratorLayerExtruded bottom_contact_layer;
        SupportGeneratorLayerExtruded top_contact_layer;
        SupportGeneratorLayerExtruded base_layer;
        SupportGeneratorLayerExtruded interface_layer;
        SupportGeneratorLayerExtruded base_interface_layer;
        boost::container::static_vector<LayerCacheItem, 5> nonempty;

        void add_nonempty_and_sort()
        {
            for (SupportGeneratorLayerExtruded *item :
                 {&bottom_contact_layer, &top_contact_layer, &interface_layer, &base_interface_layer, &base_layer})
                if (!item->empty())
                    this->nonempty.emplace_back(item);
            // Sort the layers with the same print_z coordinate by their heights, thickest first.
            std::stable_sort(this->nonempty.begin(), this->nonempty.end(),
                             [](const LayerCacheItem &lc1, const LayerCacheItem &lc2)
                             { return lc1.layer_extruded->layer->height > lc2.layer_extruded->layer->height; });
        }
    };
    std::vector<LayerCache> layer_caches(support_layers.size());

    // The object's position among the print's objects: the number its debug geometry records carry.
    size_t baobab_object_idx = 0;
    if (baobab && !support_layers.empty() && support_layers.front()->object() != nullptr)
        for (const PrintObject *other : support_layers.front()->object()->print()->objects())
        {
            if (other == support_layers.front()->object())
                break;
            ++baobab_object_idx;
        }

    tbb::parallel_for(
        tbb::blocked_range<size_t>(n_raft_layers, support_layers.size()),
        [&config, &slicing_params, &support_params, &support_layers, &bottom_contacts, &top_contacts,
         &intermediate_layers, &interface_layers, &base_interface_layers, &layer_caches, &loop_interface_processor,
         &bbox_object, &angles, n_raft_layers, link_max_length_factor, baobab, &baobab_fill, &baobab_interiors,
         &baobab_layer_of, baobab_fill_layers, after_another_pass, record_regions,
         baobab_object_idx](const tbb::blocked_range<size_t> &range)
        {
            // Indices of the 1st layer in their respective container at the support layer height.
            size_t idx_layer_bottom_contact = size_t(-1);
            size_t idx_layer_top_contact = size_t(-1);
            size_t idx_layer_intermediate = size_t(-1);
            size_t idx_layer_interface = size_t(-1);
            size_t idx_layer_base_interface = size_t(-1);
            const auto fill_type_first_layer = ipRectilinear;
            auto filler_interface = std::unique_ptr<Fill>(Fill::new_from_type(support_params.contact_fill_pattern));
            // Filler for the 1st layer interface, if different from filler_interface.
            auto filler_first_layer_ptr = std::unique_ptr<Fill>(
                range.begin() == 0 && support_params.contact_fill_pattern != fill_type_first_layer
                    ? Fill::new_from_type(fill_type_first_layer)
                    : nullptr);
            // Pointer to the 1st layer interface filler.
            auto filler_first_layer = filler_first_layer_ptr ? filler_first_layer_ptr.get() : filler_interface.get();
            // Filler for the 1st layer interface, if different from filler_interface.
            auto filler_raft_contact_ptr = std::unique_ptr<Fill>(
                range.begin() == n_raft_layers && config.support_material_interface_layers.value == 0
                    ? Fill::new_from_type(support_params.raft_interface_fill_pattern)
                    : nullptr);
            // Pointer to the 1st layer interface filler.
            auto filler_raft_contact = filler_raft_contact_ptr ? filler_raft_contact_ptr.get() : filler_interface.get();
            // Filler for the base interface (to be used for soluble interface / non soluble base, to produce non soluble interface layer below soluble interface layer).
            auto filler_base_interface = std::unique_ptr<Fill>(
                base_interface_layers.empty()
                    ? nullptr
                    : Fill::new_from_type(support_params.interface_density > 0.95 || support_params.with_sheath
                                              ? ipRectilinear
                                              : ipSupportBase));
            auto filler_support = std::unique_ptr<Fill>(Fill::new_from_type(support_params.base_fill_pattern));
            filler_interface->set_bounding_box(bbox_object);
            if (filler_first_layer_ptr)
                filler_first_layer_ptr->set_bounding_box(bbox_object);
            if (filler_raft_contact_ptr)
                filler_raft_contact_ptr->set_bounding_box(bbox_object);
            if (filler_base_interface)
                filler_base_interface->set_bounding_box(bbox_object);
            filler_support->set_bounding_box(bbox_object);
            for (size_t support_layer_id = range.begin(); support_layer_id < range.end(); ++support_layer_id)
            {
                SupportLayer &support_layer = *support_layers[support_layer_id];
                LayerCache &layer_cache = layer_caches[support_layer_id];
                const float support_interface_angle = config.support_material_style.value == smsGrid
                                                          ? support_params.interface_angle
                                                          : support_params.raft_interface_angle(
                                                                support_layer.interface_id());

                // Find polygons with the same print_z.
                SupportGeneratorLayerExtruded &bottom_contact_layer = layer_cache.bottom_contact_layer;
                SupportGeneratorLayerExtruded &top_contact_layer = layer_cache.top_contact_layer;
                SupportGeneratorLayerExtruded &base_layer = layer_cache.base_layer;
                SupportGeneratorLayerExtruded &interface_layer = layer_cache.interface_layer;
                SupportGeneratorLayerExtruded &base_interface_layer = layer_cache.base_interface_layer;
                // Increment the layer indices to find a layer at support_layer.print_z.
                {
                    auto fun = [&support_layer](const SupportGeneratorLayer *l)
                    {
                        return l->print_z >= support_layer.print_z - EPSILON;
                    };
                    idx_layer_bottom_contact = idx_higher_or_equal(bottom_contacts, idx_layer_bottom_contact, fun);
                    idx_layer_top_contact = idx_higher_or_equal(top_contacts, idx_layer_top_contact, fun);
                    idx_layer_intermediate = idx_higher_or_equal(intermediate_layers, idx_layer_intermediate, fun);
                    idx_layer_interface = idx_higher_or_equal(interface_layers, idx_layer_interface, fun);
                    idx_layer_base_interface = idx_higher_or_equal(base_interface_layers, idx_layer_base_interface,
                                                                   fun);
                }
                // Copy polygons from the layers.
                if (idx_layer_bottom_contact < bottom_contacts.size() &&
                    bottom_contacts[idx_layer_bottom_contact]->print_z < support_layer.print_z + EPSILON)
                    bottom_contact_layer.layer = bottom_contacts[idx_layer_bottom_contact];
                if (idx_layer_top_contact < top_contacts.size() &&
                    top_contacts[idx_layer_top_contact]->print_z < support_layer.print_z + EPSILON)
                    top_contact_layer.layer = top_contacts[idx_layer_top_contact];
                if (idx_layer_interface < interface_layers.size() &&
                    interface_layers[idx_layer_interface]->print_z < support_layer.print_z + EPSILON)
                    interface_layer.layer = interface_layers[idx_layer_interface];
                if (idx_layer_base_interface < base_interface_layers.size() &&
                    base_interface_layers[idx_layer_base_interface]->print_z < support_layer.print_z + EPSILON)
                    base_interface_layer.layer = base_interface_layers[idx_layer_base_interface];
                if (idx_layer_intermediate < intermediate_layers.size() &&
                    intermediate_layers[idx_layer_intermediate]->print_z < support_layer.print_z + EPSILON)
                    base_layer.layer = intermediate_layers[idx_layer_intermediate];

                // The base layer of a pass that draws its base as sparse lines, and its polygons as
                // they stand before a contact is merged into them: merging rewrites the layer's
                // polygons. A tree pass draws its base as loops and keeps neither, and neither is kept
                // when no other pass will read them.
                const SupportGeneratorLayer *sparse_base_layer = nullptr;
                Polygons sparse_base_polygons;
                if (record_regions && !baobab && config.support_material_style.value != smsOrganic &&
                    base_layer.layer != nullptr)
                {
                    sparse_base_layer = base_layer.layer;
                    sparse_base_polygons = base_layer.layer->polygons;
                }

                // This layer is a raft contact layer. Any contact polygons at this layer are raft contacts.
                bool raft_layer = slicing_params.interface_raft_layers && top_contact_layer.layer &&
                                  is_approx(top_contact_layer.layer->print_z, slicing_params.raft_contact_top_z);
                if (config.support_material_interface_layers == 0)
                {
                    // If no top interface layers were requested, we treat the contact layer exactly as a generic base layer.
                    // Don't merge the raft contact layer though.
                    // When top_contact_extrusion_width < 100%, keep top_contact_layer separate to apply reduced width.
                    bool has_top_contact_width_reduction = config.support_material_top_contact_extrusion_width.value <
                                                           100.0;
                    if (support_params.can_merge_support_regions && !raft_layer && !has_top_contact_width_reduction)
                    {
                        if (base_layer.could_merge(top_contact_layer))
                            base_layer.merge(std::move(top_contact_layer));
                        else if (base_layer.empty())
                            base_layer = std::move(top_contact_layer);
                    }
                }
                else
                {
                    loop_interface_processor.generate(top_contact_layer,
                                                      support_params.support_material_interface_flow);
                    // If no loops are allowed, we treat the contact layer exactly as a generic interface layer.
                    // Merge interface_layer into top_contact_layer, as the top_contact_layer is not synchronized and therefore it will be used
                    // to trim other layers.
                    if (top_contact_layer.could_merge(interface_layer) && !raft_layer)
                        top_contact_layer.merge(std::move(interface_layer));
                }
                // When half_layer_bottom_gap is set, we keep bottom_contact separate to apply reduced flow.
                // This creates a sparse or solid "island" over the object with 50% width by 50% height extrusion.
                if ((config.support_material_interface_layers == 0 ||
                     config.support_material_bottom_interface_layers == 0) &&
                    support_params.can_merge_support_regions && !slicing_params.half_layer_bottom_gap)
                {
                    // Normal case: merge bottom_contact into base_layer (sparse support)
                    if (base_layer.could_merge(bottom_contact_layer))
                        base_layer.merge(std::move(bottom_contact_layer));
                    else if (base_layer.empty() && !bottom_contact_layer.empty())
                        base_layer = std::move(bottom_contact_layer);
                }
                else if (bottom_contact_layer.could_merge(top_contact_layer) && !raft_layer)
                    top_contact_layer.merge(std::move(bottom_contact_layer));
                else if (bottom_contact_layer.could_merge(interface_layer))
                    bottom_contact_layer.merge(std::move(interface_layer));

                // Top and bottom contacts, interface layers.
                // BottomContactHalfGapSparse: sparse pattern (like base) with configurable W by 50% H flow
                // BottomContactHalfGapSolid: solid interface pattern with configurable W by 50% H flow
                // TopContactAsBase: top contact layer with sparse pattern and width reduction
                // TopInterfaceAsBase: interface layer with sparse pattern and width reduction (when interface_layers = 0)
                enum class InterfaceLayerType
                {
                    TopContact,
                    TopContactAsBase,
                    TopInterfaceAsBase,
                    BottomContact,
                    RaftContact,
                    Interface,
                    InterfaceAsBase,
                    BottomContactHalfGapSparse,
                    BottomContactHalfGapSolid
                };
                auto extrude_interface =
                    [&](SupportGeneratorLayerExtruded &layer_ex, InterfaceLayerType interface_layer_type)
                {
                    if (!layer_ex.empty() && !layer_ex.polygons_to_extrude().empty())
                    {
                        bool is_half_gap_sparse = interface_layer_type ==
                                                  InterfaceLayerType::BottomContactHalfGapSparse;
                        bool is_half_gap_solid = interface_layer_type == InterfaceLayerType::BottomContactHalfGapSolid;
                        bool is_half_gap = is_half_gap_sparse || is_half_gap_solid;
                        bool is_top_contact = interface_layer_type == InterfaceLayerType::TopContact ||
                                              interface_layer_type == InterfaceLayerType::TopContactAsBase ||
                                              interface_layer_type == InterfaceLayerType::TopInterfaceAsBase;
                        // For half-gap sparse, top contact as base, or top interface as base, use base (sparse) settings
                        bool interface_as_base = interface_layer_type == InterfaceLayerType::InterfaceAsBase ||
                                                 interface_layer_type == InterfaceLayerType::TopContactAsBase ||
                                                 interface_layer_type == InterfaceLayerType::TopInterfaceAsBase ||
                                                 is_half_gap_sparse;
                        bool raft_contact = interface_layer_type == InterfaceLayerType::RaftContact;
                        auto *filler = raft_contact ? filler_raft_contact : filler_interface.get();
                        auto interface_flow = (raft_contact        ? &support_params.raft_interface_flow
                                               : interface_as_base ? &support_params.support_material_flow
                                                                   : &support_params.support_material_interface_flow)
                                                  ->with_height(float(layer_ex.layer->height));

                        // Thinner extrusion that leaves a gap between support and object.
                        // Width from config (50-100%), height always 50%. Floor at the
                        // rounded-rectangle minimum to prevent negative spacing.
                        if (is_half_gap)
                        {
                            float width_percent = float(config.support_material_bottom_contact_extrusion_width.value) /
                                                  100.0f;
                            float reduced_width = interface_flow.width() * width_percent;
                            float reduced_height = interface_flow.height() * 0.5f;
                            float min_width = reduced_height * float(1. - 0.25 * M_PI) + 0.01f;
                            reduced_width = std::max(reduced_width, min_width);
                            interface_flow = interface_flow.with_width(reduced_width).with_height(reduced_height);
                        }

                        // Reduced width for easier support removal from object surface.
                        // Width from config (50-100%). Floor at the rounded-rectangle minimum
                        // to prevent negative spacing (width must exceed height * (1 - PI/4)).
                        if (is_top_contact)
                        {
                            float width_percent = float(config.support_material_top_contact_extrusion_width.value) /
                                                  100.0f;
                            if (width_percent < 1.0f)
                            {
                                float reduced_width = interface_flow.width() * width_percent;
                                float min_width = interface_flow.height() * float(1. - 0.25 * M_PI) + 0.01f;
                                reduced_width = std::max(reduced_width, min_width);
                                interface_flow = interface_flow.with_width(reduced_width);
                            }
                        }

                        filler->angle =
                            interface_as_base
                                ?
                                // If zero interface layers are configured, use the same angle as for the base layers.
                                angles[support_layer_id % angles.size()]
                                :
                                // Use interface angle for the interface layers.
                                raft_contact ? support_params.raft_interface_angle(support_layer.interface_id())
                                             : support_interface_angle;
                        double density = raft_contact        ? support_params.raft_interface_density
                                         : interface_as_base ? support_params.support_density
                                                             : support_params.interface_density;
                        filler->spacing = raft_contact ? support_params.raft_interface_flow.spacing()
                                          : interface_as_base
                                              ? support_params.support_material_flow.spacing()
                                              : support_params.support_material_interface_flow.spacing();
                        // Without this, bounding_width=0 causes positive offset which breaks rectilinear fill
                        filler->bounding_width = filler->spacing;
                        filler->link_max_length = coord_t(scale_(filler->spacing * link_max_length_factor / density));
                        fill_expolygons_generate_paths(
                            // Destination
                            layer_ex.extrusions,
                            // Regions to fill
                            union_safety_offset_ex(layer_ex.polygons_to_extrude()),
                            // Filler and its parameters
                            filler, float(density),
                            // Extrusion parameters
                            interface_as_base ? ExtrusionRole::SupportMaterial
                                              : ExtrusionRole::SupportMaterialInterface,
                            interface_flow, layer_ex.layer->print_z);
                    }
                };
                const bool top_interfaces = config.support_material_interface_layers.value != 0;
                const bool bottom_interfaces = top_interfaces && config.support_material_bottom_interface_layers != 0;
                extrude_interface(top_contact_layer, raft_layer       ? InterfaceLayerType::RaftContact
                                                     : top_interfaces ? InterfaceLayerType::TopContact
                                                                      : InterfaceLayerType::TopContactAsBase);
                // When half_layer_bottom_gap:
                //   - bottom_interfaces true (>=1 layers): use BottomContactHalfGapSolid (solid pattern, config W by 50% H)
                //   - bottom_interfaces false (0 layers): use BottomContactHalfGapSparse (sparse pattern, config W by 50% H)
                // When not half_layer_bottom_gap: use original logic
                InterfaceLayerType bottom_contact_type;
                if (slicing_params.half_layer_bottom_gap)
                {
                    bottom_contact_type = bottom_interfaces ? InterfaceLayerType::BottomContactHalfGapSolid
                                                            : InterfaceLayerType::BottomContactHalfGapSparse;
                }
                else
                {
                    bottom_contact_type = bottom_interfaces ? InterfaceLayerType::BottomContact
                                                            : InterfaceLayerType::InterfaceAsBase;
                }
                extrude_interface(bottom_contact_layer, bottom_contact_type);
                extrude_interface(interface_layer, top_interfaces ? InterfaceLayerType::Interface
                                                                  : InterfaceLayerType::TopInterfaceAsBase);

                // Base interface layers under soluble interfaces
                if (!base_interface_layer.empty() && !base_interface_layer.polygons_to_extrude().empty())
                {
                    Fill *filler = filler_base_interface.get();
                    Flow interface_flow = support_params.support_material_flow.with_height(
                        float(base_interface_layer.layer->height));
                    filler->angle = support_interface_angle;
                    filler->spacing = support_params.support_material_interface_flow.spacing();
                    filler->bounding_width = filler->spacing;
                    filler->link_max_length = coord_t(
                        scale_(filler->spacing * link_max_length_factor / support_params.interface_density));
                    fill_expolygons_generate_paths(
                        // Destination
                        base_interface_layer.extrusions,
                        //base_layer_interface.extrusions,
                        // Regions to fill
                        union_safety_offset_ex(base_interface_layer.polygons_to_extrude()),
                        // Filler and its parameters
                        filler, float(support_params.interface_density),
                        // Extrusion parameters
                        ExtrusionRole::SupportMaterial, interface_flow, base_interface_layer.layer->print_z);
                }

                // Base support or flange.
                if (!base_layer.empty() && !base_layer.polygons_to_extrude().empty())
                {
                    Fill *filler = filler_support.get();
                    filler->angle = angles[support_layer_id % angles.size()];
                    // We don't use $base_flow->spacing because we need a constant spacing
                    // value that guarantees that all layers are correctly aligned.
                    auto flow = support_params.support_material_flow.with_height(float(base_layer.layer->height));
                    filler->spacing = support_params.support_material_flow.spacing();
                    filler->bounding_width = filler->spacing;
                    filler->link_max_length = coord_t(
                        scale_(filler->spacing * link_max_length_factor / support_params.support_density));
                    float density = float(support_params.support_density);
                    bool sheath = support_params.with_sheath;
                    bool no_sort = false;
                    bool done = false;
                    if (base_layer.layer->bottom_z < EPSILON)
                    {
                        // Base flange (the 1st layer).
                        filler = filler_first_layer;
                        filler->angle = Geometry::deg2rad(float(config.support_material_angle.value + 90.));
                        density = float(config.raft_first_layer_density.value * 0.01);
                        flow = support_params.first_layer_flow;
                        // use the proper spacing for first layer as we don't need to align
                        // its pattern to the other layers
                        filler->spacing = flow.spacing();
                        filler->bounding_width = filler->spacing;
                        filler->link_max_length = coord_t(scale_(filler->spacing * link_max_length_factor / density));
                        sheath = true;
                        no_sort = true;
                    }
                    else if (baobab)
                    {
                        // Hollow wall loops with a scattered seam, plus the fill filling the bore.
                        Polylines fill;
                        if (baobab_fill)
                            if (const auto it = baobab_layer_of.find(base_layer.layer);
                                it != baobab_layer_of.end() && it->second < baobab_fill_layers)
                            {
                                fill = baobab_fill->getTreesForLayer(it->second)
                                           .convertToLines(baobab_interiors[it->second],
                                                           coord_t(0.5 * flow.scaled_spacing()));
                                if (debug_enabled(DBG_BAOBAB) && !fill.empty())
                                {
                                    // Anchored = an end lies on the fill region's boundary, so
                                    // the line reaches into the wall band. Floating lines stand
                                    // only on the fill below - normal at a mouth rim where the
                                    // trees seed, a defect when widespread at depth.
                                    const Polygons &region = baobab_interiors[it->second];
                                    const double eps2 = sqr(double(scaled<coord_t>(0.05)));
                                    size_t anchored = 0;
                                    for (const Polyline &pl : fill)
                                    {
                                        bool hit = false;
                                        for (const Point &e : {pl.points.front(), pl.points.back()})
                                        {
                                            for (const Polygon &contour : region)
                                            {
                                                Point prev = contour.points.back();
                                                for (const Point &p2 : contour.points)
                                                {
                                                    Point closest;
                                                    if (line_alg::distance_to_squared(Line{prev, p2}, e, &closest) <=
                                                        eps2)
                                                    {
                                                        hit = true;
                                                        break;
                                                    }
                                                    prev = p2;
                                                }
                                                if (hit)
                                                    break;
                                            }
                                            if (hit)
                                                break;
                                        }
                                        anchored += hit;
                                    }
                                    dbg_log(DBG_BAOBAB, base_layer.layer->print_z, "BAOBAB-FILL",
                                            "lines=%zu anchored=%zu floating=%zu", fill.size(), anchored,
                                            fill.size() - anchored);
                                }
                            }
                        baobab_generate_paths(base_layer.extrusions, base_layer.polygons_to_extrude(), flow,
                                              support_params, support_layer_id, fill, base_layer.layer->print_z,
                                              baobab_object_idx);
                        done = true;
                    }
                    else if (config.support_material_style == SupportMaterialStyle::smsOrganic)
                    {
                        // in organic_draw_branches() via the tip_polygons tracking. The width reduction is
                        // applied through the extrude_interface() call for TopContactAsBase type, just like
                        // grid/snug supports. No special handling needed here for base layer.
                        tree_supports_generate_paths(base_layer.extrusions, base_layer.polygons_to_extrude(), flow,
                                                     support_params);
                        // What this layer draws as tree loops, for a later tree pass to merge with.
                        if (record_regions)
                            support_layer.tree_base_islands = union_ex(base_layer.polygons_to_extrude());
                        done = true;
                    }
                    if (!done)
                    {
                        // The base flange gets full geometry dumps: it is a single layer, and toolpath
                        // defects there are visible on the bed.
                        const bool dbg_flange = base_layer.layer->bottom_z < EPSILON;
                        // Previous smoothing attempts failed because diff() in generate_base_layers() and
                        // trim_support_layers_by_object() re-introduces jagged vertices at intersection points.
                        // This is the last point before toolpath generation - smoothing here actually works.
                        Polygons polygons_for_fill = base_layer.polygons_to_extrude();
                        if (debug_enabled(DBG_SUPPORT) && dbg_flange)
                            dbg_log(DBG_SUPPORT, base_layer.layer->print_z, "SUPPORT-FLANGE",
                                    "in polys=%zu holes=%zu area=%.1f %s", polygons_for_fill.size(),
                                    baobab_count_holes(polygons_for_fill),
                                    area(polygons_for_fill) * SCALING_FACTOR * SCALING_FACTOR,
                                    baobab_wkt(union_ex(polygons_for_fill)).c_str());
                        if (config.support_material_style == SupportMaterialStyle::smsSnug)
                        {
                            // Use 2x spacing for more aggressive smoothing of jagged edges
                            polygons_for_fill = to_polygons(
                                smooth_outward(union_ex(polygons_for_fill), scaled<coord_t>(2.0 * flow.spacing())));
                            if (debug_enabled(DBG_SUPPORT) && dbg_flange)
                                dbg_log(DBG_SUPPORT, base_layer.layer->print_z, "SUPPORT-FLANGE",
                                        "smoothed polys=%zu holes=%zu area=%.1f %s", polygons_for_fill.size(),
                                        baobab_count_holes(polygons_for_fill),
                                        area(polygons_for_fill) * SCALING_FACTOR * SCALING_FACTOR,
                                        baobab_wkt(union_ex(polygons_for_fill)).c_str());
                        }
                        // The sparse base this layer draws is recorded for the later passes of the
                        // object. Not the flange, and not a contact that took the place of a missing
                        // base.
                        const bool record_sparse_base = base_layer.layer->bottom_z >= EPSILON &&
                                                        base_layer.layer == sparse_base_layer;
                        fill_expolygons_with_sheath_generate_paths(
                            // Destination
                            base_layer.extrusions,
                            // Regions to fill
                            polygons_for_fill,
                            // Filler and its parameters
                            filler, density,
                            // Extrusion parameters
                            ExtrusionRole::SupportMaterial, flow, sheath, no_sort,
                            support_params.prefer_clockwise_movements, base_layer.layer->print_z, dbg_flange,
                            // The region the lines are drawn in
                            record_sparse_base ? &support_layer.sparse_base_filled : nullptr);
                        // The base as it was before any contact joined it.
                        if (record_sparse_base)
                            support_layer.sparse_base_islands = union_ex(sparse_base_polygons);
                    }
                }

                // What this layer prints other than its base, for the sparse base of an earlier pass to
                // give way to. A contact that was merged into the base above is drawn as base and is
                // left out. Taken here, while the base interface is still an item of its own.
                if (after_another_pass)
                {
                    Polygons not_base;
                    for (const SupportGeneratorLayerExtruded *item :
                         {&bottom_contact_layer, &top_contact_layer, &interface_layer, &base_interface_layer})
                        if (!item->empty())
                            item->polygons_append(not_base);
                    if (!not_base.empty())
                        support_layer.interface_islands = union_ex(not_base);
                }

                // Merge base_interface_layers to base_layers to avoid unneccessary retractions
                if (!base_layer.empty() && !base_interface_layer.empty() && !base_layer.polygons_to_extrude().empty() &&
                    !base_interface_layer.polygons_to_extrude().empty() && base_layer.could_merge(base_interface_layer))
                    base_layer.merge(std::move(base_interface_layer));

                layer_cache.add_nonempty_and_sort();

                // Collect the support areas with this print_z into islands, as there is no need
                // for retraction over these islands.
                Polygons polys;
                // Collect the extrusions, sorted by the bottom extrusion height.
                for (LayerCacheItem &layer_cache_item : layer_cache.nonempty)
                {
                    // Collect islands to polys.
                    layer_cache_item.layer_extruded->polygons_append(polys);
                    // The print_z of the top contact surfaces and bottom_z of the bottom contact surfaces are "free"
                    // in a sense that they are not synchronized with other support layers. As the top and bottom contact surfaces
                    // are inflated to achieve a better anchoring, it may happen, that these surfaces will at least partially
                    // overlap in Z with another support layers, leading to over-extrusion.
                    // Mitigate the over-extrusion by modulating the extrusion rate over these regions.
                    // The print head will follow the same print_z, but the layer thickness will be reduced
                    // where it overlaps with another support layer.
                    // Collect overlapping top/bottom surfaces.
                    layer_cache_item.overlapping.reserve(20);
                    coordf_t bottom_z = layer_cache_item.layer_extruded->layer->bottom_print_z() + EPSILON;
                    auto add_overlapping =
                        [&layer_cache_item, bottom_z](const SupportGeneratorLayersPtr &layers, size_t idx_top)
                    {
                        for (int i = int(idx_top) - 1; i >= 0 && layers[i]->print_z > bottom_z; --i)
                            layer_cache_item.overlapping.push_back(layers[i]);
                    };
                    add_overlapping(top_contacts, idx_layer_top_contact);
                    if (layer_cache_item.layer_extruded->layer->layer_type == SupporLayerType::BottomContact)
                    {
                        // Bottom contact layer may overlap with a base layer, which may be changed to interface layer.
                        add_overlapping(intermediate_layers, idx_layer_intermediate);
                        add_overlapping(interface_layers, idx_layer_interface);
                        add_overlapping(base_interface_layers, idx_layer_base_interface);
                    }
                    // Order the layers by lexicographically by an increasing print_z and a decreasing layer height.
                    std::stable_sort(layer_cache_item.overlapping.begin(), layer_cache_item.overlapping.end(),
                                     [](auto *l1, auto *l2) { return *l1 < *l2; });
                }
                assert(support_layer.support_islands.empty());
                if (!polys.empty())
                {
                    support_layer.support_islands = union_ex(polys);
                    support_layer.support_islands_bboxes.reserve(support_layer.support_islands.size());
                    for (const ExPolygon &expoly : support_layer.support_islands)
                        support_layer.support_islands_bboxes.emplace_back(get_extents(expoly).inflated(SCALED_EPSILON));
                }
            } // for each support_layer_id
        });

    // Now modulate the support layer height in parallel.
    tbb::parallel_for(tbb::blocked_range<size_t>(n_raft_layers, support_layers.size()),
                      [&support_layers, &layer_caches](const tbb::blocked_range<size_t> &range)
                      {
                          for (size_t support_layer_id = range.begin(); support_layer_id < range.end();
                               ++support_layer_id)
                          {
                              SupportLayer &support_layer = *support_layers[support_layer_id];
                              LayerCache &layer_cache = layer_caches[support_layer_id];
                              // For all extrusion types at this print_z, ordered by decreasing layer height:
                              for (LayerCacheItem &layer_cache_item : layer_cache.nonempty)
                              {
                                  // Trim the extrusion height from the bottom by the overlapping layers.
                                  modulate_extrusion_by_overlapping_layers(layer_cache_item.layer_extruded->extrusions,
                                                                           *layer_cache_item.layer_extruded->layer,
                                                                           layer_cache_item.overlapping);
                                  support_layer.support_fills.append(
                                      std::move(layer_cache_item.layer_extruded->extrusions));
                              }
                          }
                      });

#ifndef NDEBUG
    struct Test
    {
        static bool verify_nonempty(const ExtrusionEntityCollection *collection)
        {
            for (const ExtrusionEntity *ee : collection->entities)
            {
                if (const ExtrusionPath *path = dynamic_cast<const ExtrusionPath *>(ee))
                    assert(!path->empty());
                else if (const ExtrusionMultiPath *multipath = dynamic_cast<const ExtrusionMultiPath *>(ee))
                    assert(!multipath->empty());
                else if (const ExtrusionEntityCollection *eecol = dynamic_cast<const ExtrusionEntityCollection *>(ee))
                {
                    assert(!eecol->empty());
                    return verify_nonempty(eecol);
                }
                else
                    assert(false);
            }
            return true;
        }
    };
    for (const SupportLayer *support_layer : support_layers)
        assert(Test::verify_nonempty(&support_layer->support_fills));
#endif // NDEBUG
}

/*
void PrintObjectSupportMaterial::clip_by_pillars(
    const PrintObject   &object,
    LayersPtr           &bottom_contacts,
    LayersPtr           &top_contacts,
    LayersPtr           &intermediate_contacts);

{
    // this prevents supplying an empty point set to BoundingBox constructor
    if (top_contacts.empty())
        return;

    coord_t pillar_size    = scale_(PILLAR_SIZE);
    coord_t pillar_spacing = scale_(PILLAR_SPACING);
    
    // A regular grid of pillars, filling the 2D bounding box.
    Polygons grid;
    {
        // Rectangle with a side of 2.5x2.5mm.
        Polygon pillar;
        pillar.points.push_back(Point(0, 0));
        pillar.points.push_back(Point(pillar_size, 0));
        pillar.points.push_back(Point(pillar_size, pillar_size));
        pillar.points.push_back(Point(0, pillar_size));
        
        // 2D bounding box of the projection of all contact polygons.
        BoundingBox bbox;
        for (LayersPtr::const_iterator it = top_contacts.begin(); it != top_contacts.end(); ++ it)
            bbox.merge(get_extents((*it)->polygons));
        grid.reserve(size_t(ceil(bb.size()(0) / pillar_spacing)) * size_t(ceil(bb.size()(1) / pillar_spacing)));
        for (coord_t x = bb.min(0); x <= bb.max(0) - pillar_size; x += pillar_spacing) {
            for (coord_t y = bb.min(1); y <= bb.max(1) - pillar_size; y += pillar_spacing) {
                grid.push_back(pillar);
                for (size_t i = 0; i < pillar.points.size(); ++ i)
                    grid.back().points[i].translate(Point(x, y));
            }
        }
    }
    
    // add pillars to every layer
    for my $i (0..n_support_z) {
        $shape->[$i] = [ @$grid ];
    }
    
    // build capitals
    for my $i (0..n_support_z) {
        my $z = $support_z->[$i];
        
        my $capitals = intersection(
            $grid,
            $contact->{$z} // [],
        );
        
        // work on one pillar at time (if any) to prevent the capitals from being merged
        // but store the contact area supported by the capital because we need to make 
        // sure nothing is left
        my $contact_supported_by_capitals = [];
        foreach my $capital (@$capitals) {
            // enlarge capital tops
            $capital = offset([$capital], +($pillar_spacing - $pillar_size)/2);
            push @$contact_supported_by_capitals, @$capital;
            
            for (my $j = $i-1; $j >= 0; $j--) {
                my $jz = $support_z->[$j];
                $capital = offset($capital, -$self->interface_flow->scaled_width/2);
                last if !@$capitals;
                push @{ $shape->[$j] }, @$capital;
            }
        }
        
        // Capitals will not generally cover the whole contact area because there will be
        // remainders. For now we handle this situation by projecting such unsupported
        // areas to the ground, just like we would do with a normal support.
        my $contact_not_supported_by_capitals = diff(
            $contact->{$z} // [],
            $contact_supported_by_capitals,
        );
        if (@$contact_not_supported_by_capitals) {
            for (my $j = $i-1; $j >= 0; $j--) {
                push @{ $shape->[$j] }, @$contact_not_supported_by_capitals;
            }
        }
    }
}

sub clip_with_shape {
    my ($self, $support, $shape) = @_;
    
    foreach my $i (keys %$support) {
        // don't clip bottom layer with shape so that we 
        // can generate a continuous base flange 
        // also don't clip raft layers
        next if $i == 0;
        next if $i < $self->object_config->raft_layers;
        $support->{$i} = intersection(
            $support->{$i},
            $shape->[$i],
        );
    }
}
*/

} // namespace Luminary::FFFSupport
