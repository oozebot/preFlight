///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Lukáš Hejl @hejllukas, Pavel Mikuš @Godrak, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, Enrico Turri @enricoturri1966, Oleksandra Iushchenko @YuSanka, David Kocík @kocikdav, Roman Beránek @zavorka
///|/ Copyright (c) 2021 Justin Schuh @jschuh
///|/ Copyright (c) 2021 Ilya @xorza
///|/ Copyright (c) 2016 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2014 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2015 Maksim Derbasov @ntfshard
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/concurrent_vector.h>
#include <oneapi/tbb/parallel_for.h>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <array>
#include <initializer_list>
#include <memory>
#include <cassert>
#include <cfloat>
#include <chrono>
#include <cstdlib>

#include "luminary/geometry/index/AABBTreeLines.hpp"
#include "luminary/calibration/Calibration.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/toolpath/flow/Flow.hpp"
#include "luminary/analysis/extrusion_annotation/ExtrusionProcessor.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/core/I18N.hpp"
#include "LocalesUtils.hpp"
#include "luminary/core/format.hpp"
#include "luminary/layer/progress/ProgressConfig.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/layer/print/PrintBase.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/toolpath/diagnostics/DebugFingerprint.hpp"
#include "luminary/supports/baobab/BaobabSupport.hpp"
#include "luminary/supports/backend/SupportCommon.hpp"
#include "luminary/supports/backend/SupportYield.hpp"
#include "luminary/supports/classic/SupportMaterial.hpp"
#include "luminary/supports/tree/TreeBaseMerge.hpp"
#include "luminary/supports/tree/TreeSupport.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/geometry/surface/Surface.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/geometry/surface/SurfaceCollection.hpp"
#include "luminary/geometry/triangulate/Tesselate.hpp"
#include "luminary/mesh/slicer/TriangleMeshSlicer.hpp"
#include "luminary/platform/process/Memory.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/fill/adaptive/FillAdaptive.hpp"
#include "luminary/fill/patterns/lightning/FillLightning.hpp"
#include "luminary/fill/contract/FillBase.hpp"
#include "luminary/layer/support_spots/SupportSpotsGenerator.hpp"
#include "luminary/core/Prelude.hpp"
#include "admesh/stl.h"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/layer/region/LayerRegion.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/slice/mm_segmentation/MultiMaterialSegmentation.hpp"
#include "luminary/mesh/paint/TriangleSelector.hpp"
#include "tcbspan/span.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/pipeline/bridging/InfillAboveBridges.hpp"
#include "luminary/walls/fuzzy_skin/FuzzySkinValues.hpp"
// The pattern a calibration test draws in the place of an object's fills.
#include "luminary/calibration/CalibrationDrawn.hpp"
// The cause a calibration test's slice is refused with.
#include "luminary/calibration/CalibrationCodes.hpp"
// The crash report's activity scopes, and its test points in a test-hook build.
#include "luminary/platform/crash/CrashReport.hpp"
#if defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)
#include <thread>
#endif

using namespace std::literals;

// #define PRINT_OBJECT_TIMING

#ifdef PRINT_OBJECT_TIMING
// time limit for one ClipperLib operation (union / diff / offset), in ms
#define PRINT_OBJECT_TIME_LIMIT_DEFAULT 50
#include <boost/current_function.hpp>

#include "luminary/core/diagnostics/Timer.hpp"

#define PRINT_OBJECT_TIME_LIMIT_SECONDS(limit) \
    Timing::TimeLimitAlarm time_limit_alarm(uint64_t(limit) * 1000000000l, BOOST_CURRENT_FUNCTION)
#define PRINT_OBJECT_TIME_LIMIT_MILLIS(limit) \
    Timing::TimeLimitAlarm time_limit_alarm(uint64_t(limit) * 1000000l, BOOST_CURRENT_FUNCTION)
#else
#define PRINT_OBJECT_TIME_LIMIT_SECONDS(limit) \
    do                                         \
    {                                          \
    } while (false)
#define PRINT_OBJECT_TIME_LIMIT_MILLIS(limit) \
    do                                        \
    {                                         \
    } while (false)
#endif // PRINT_OBJECT_TIMING

#include "luminary/core/diagnostics/PerfTiming.hpp"
static thread_local Luminary::PerfStageTimer pf_timer;
#define PF_TIMER_RESET() pf_timer.reset()
#define PF_TIMER_STAGE(name) pf_timer.stage(name)

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
#define PREFLIGHT_DEBUG
#endif

// #define PREFLIGHT_DEBUG

// Make assert active if PREFLIGHT_DEBUG
#ifdef PREFLIGHT_DEBUG
#undef NDEBUG
#define DEBUG
#define _DEBUG
#include "luminary/geometry/diagnostics/SVG.hpp"

#undef assert
#include <cassert>
#endif

namespace Luminary
{

// Perf timing globals defined in Fill.cpp
extern PerfAccumTimer g_mf_group_fills, g_mf_intersection, g_mf_fill_surface;
extern PerfAccumTimer g_pg_main_walls, g_pg_voronoi, g_pg_inner_contour, g_pg_traverse, g_pg_interlock,
    g_pg_extra_perims, g_pg_il_phase1, g_pg_il_phase2, g_pg_il_lanes, g_pg_wtp_prep, g_pg_beading, g_pg_thin_retry,
    g_st_central, g_st_bead_count, g_st_noncentral, g_st_trans_ribs, g_st_extra_ribs, g_st_seg_init, g_st_seg_propagate,
    g_st_seg_junctions, g_st_seg_connect;
extern std::atomic<int> g_mf_layer_count;

// Constructor is called from the main thread, therefore all Model / ModelObject / ModelIntance data are valid.
PrintObject::PrintObject(Print *print, ModelObject *model_object, const Transform3d &trafo, PrintInstances &&instances)
    : PrintObjectBaseWithState(print, model_object), m_trafo(trafo)
{
    // Compute centering offet to be applied to our meshes so that we work with smaller coordinates
    // requiring less bits to represent Clipper coordinates.

    // Snug bounding box of a rotated and scaled object by the 1st instantion, without the instance translation applied.
    // All the instances share the transformation matrix with the exception of translation in XY and rotation by Z,
    // therefore a bounding box from 1st instance of a ModelObject is good enough for calculating the object center,
    // snug height and an approximate bounding box in XY.
    BoundingBoxf3 bbox = model_object->raw_bounding_box();
    Vec3d bbox_center = bbox.center();
    // We may need to rotate the bbox / bbox_center from the original instance to the current instance.
    double z_diff = Geometry::rotation_diff_z(model_object->instances.front()->get_matrix(),
                                              instances.front().model_instance->get_matrix());
    if (std::abs(z_diff) > EPSILON)
    {
        auto z_rot = Eigen::AngleAxisd(z_diff, Vec3d::UnitZ());
        bbox = bbox.transformed(Transform3d(z_rot));
        bbox_center = (z_rot * bbox_center).eval();
    }

    // Center of the transformed mesh (without translation).
    m_center_offset = Point::new_scale(bbox_center.x(), bbox_center.y());
    // Size of the transformed mesh. This bounding may not be snug in XY plane, but it is snug in Z.
    m_size = (bbox.size() * (1. / SCALING_FACTOR)).cast<coord_t>();
    m_size.z() = coord_t(model_object->max_z() * (1. / SCALING_FACTOR));

    this->set_instances(std::move(instances));
}

PrintBase::ApplyStatus PrintObject::set_instances(PrintInstances &&instances)
{
    for (PrintInstance &i : instances)
        // Add the center offset, which will be subtracted from the mesh when slicing.
        i.shift += m_center_offset;
    // Invalidate and set copies.
    PrintBase::ApplyStatus status = PrintBase::APPLY_STATUS_UNCHANGED;
    bool equal_length = instances.size() == m_instances.size();
    bool equal = equal_length &&
                 std::equal(instances.begin(), instances.end(), m_instances.begin(),
                            [](const PrintInstance &lhs, const PrintInstance &rhs)
                            { return lhs.model_instance == rhs.model_instance && lhs.shift == rhs.shift; });
    if (!equal)
    {
        status = PrintBase::APPLY_STATUS_CHANGED;
        if (m_print->invalidate_steps({psSkirtBrim, psGCodeExport}) ||
            (!equal_length && m_print->invalidate_step(psWipeTower)))
            status = PrintBase::APPLY_STATUS_INVALIDATED;
        m_instances = std::move(instances);
        for (PrintInstance &i : m_instances)
            i.print_object = this;
    }
    return status;
}

std::vector<std::reference_wrapper<const PrintRegion>> PrintObject::all_regions() const
{
    std::vector<std::reference_wrapper<const PrintRegion>> out;
    out.reserve(m_shared_regions->all_regions.size());
    for (const std::unique_ptr<Luminary::PrintRegion> &region : m_shared_regions->all_regions)
        out.emplace_back(*region.get());
    return out;
}

// 1) Merges typed region slices into stInternal type.
// 2) Increases an "extra perimeters" counter at region slices where needed.
// 3) Generates perimeters, gap fills and fill regions (fill regions of type stInternal).
void PrintObject::make_perimeters()
{
    // prerequisites
    {
        // The crash report's activity scope for the slice step, whose only caller is here.
        CRASH_SCOPE("slice", m_print->bed_index(), this->model_object()->id().id);
        this->slice();
    }

    if (!this->set_started(posPerimeters))
        return;
    // The crash report's activity scope for this step.
    CRASH_SCOPE("make_perimeters", m_print->bed_index(), this->model_object()->id().id);
#if defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)
    crash::crash_test_point("slice");
#endif

    m_serpentine_wall_fallbacks.store(0, std::memory_order_relaxed);

    const float total = g_progress_config.slicing.total_base();
    const float accum_start = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                              g_progress_config.slicing.process_sliced_regions +
                              g_progress_config.slicing.process_geometry + g_progress_config.slicing.build_layer_graph;
    const float weight_range = g_progress_config.slicing.perimeters;

    // Helper lambda to report incremental progress within this phase
    auto report_progress = [&](float progress_within_phase)
    {
        float accum = accum_start + (weight_range * progress_within_phase);
        m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Generating perimeters"));
    };

    report_progress(0.0f); // Start of phase
    PF_TIMER_RESET();
    BOOST_LOG_TRIVIAL(info) << "Generating perimeters..." << log_memory_info();

    // Revert the typed slices into untyped slices.
    if (m_typed_slices)
    {
        for (Layer *layer : m_layers)
        {
            layer->clear_fills();
            layer->restore_untyped_slices();
            m_print->throw_if_canceled();
        }
        m_typed_slices = false;
    }

    // compare each layer to the one below, and mark those slices needing
    // one additional inner perimeter, like the top of domed objects-

    // this algorithm makes sure that at least one perimeter is overlapping
    // but we don't generate any extra perimeter if fill density is zero, as they would be floating
    // inside the object
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        const PrintRegion &region = this->printing_region(region_id);
        if (!region.config().extra_perimeters || region.config().perimeters == 0 || region.config().fill_density == 0 ||
            this->layer_count() < 2)
            continue;

        BOOST_LOG_TRIVIAL(debug) << "Generating extra perimeters for region " << region_id << " in parallel - start";
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size() - 1),
            [this, &region, region_id](const tbb::blocked_range<size_t> &range)
            {
                PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                {
                    m_print->throw_if_canceled();
                    LayerRegion &layerm = *m_layers[layer_idx]->get_region(region_id);
                    const LayerRegion &upper_layerm = *m_layers[layer_idx + 1]->get_region(region_id);
                    const Polygons upper_layerm_polygons = to_polygons(upper_layerm.slices().surfaces);
                    // Filter upper layer polygons in intersection_ppl by their bounding boxes?
                    // my $upper_layerm_poly_bboxes= [ map $_->bounding_box, @{$upper_layerm_polygons} ];
                    const double total_loop_length = total_length(upper_layerm_polygons);
                    // Loop-invariant of the growth loop below.
                    const Polylines upper_layerm_polylines = to_polylines(upper_layerm_polygons);
                    const coord_t perimeter_spacing = layerm.flow(frPerimeter).scaled_spacing();
                    const Flow ext_perimeter_flow = layerm.flow(frExternalPerimeter);
                    const coord_t ext_perimeter_width = ext_perimeter_flow.scaled_width();
                    const coord_t ext_perimeter_spacing = ext_perimeter_flow.scaled_spacing();

                    // slice is not const because slice.extra_perimeters is being incremented.
                    for (Surface &slice : layerm.m_slices.surfaces)
                    {
                        for (;;)
                        {
                            // compute the total thickness of perimeters
                            const coord_t perimeters_thickness = ext_perimeter_width / 2 + ext_perimeter_spacing / 2 +
                                                                 (region.config().perimeters - 1 +
                                                                  slice.extra_perimeters) *
                                                                     perimeter_spacing;
                            // define a critical area where we don't want the upper slice to fall into
                            // (it should either lay over our perimeters or outside this area)
                            const coord_t critical_area_depth = coord_t(perimeter_spacing * 1.5);
                            const Polygons critical_area = diff(offset(slice.expolygon, float(-perimeters_thickness)),
                                                                offset(slice.expolygon, float(-perimeters_thickness -
                                                                                              critical_area_depth)));
                            // check whether a portion of the upper slices falls inside the critical area
                            const Polylines intersection = intersection_pl(upper_layerm_polylines, critical_area);
                            // only add an additional loop if at least 30% of the slice loop would benefit from it
                            if (total_length(intersection) <= total_loop_length * 0.3)
                                break;
                            ++slice.extra_perimeters;
                        }
#ifdef DEBUG
                        if (slice.extra_perimeters > 0)
                            printf("  adding %d more perimeter(s) at layer %zu\n", slice.extra_perimeters, layer_idx);
#endif
                    }
                }
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Generating extra perimeters for region " << region_id << " in parallel - end";
    }
    report_progress(0.33f); // 33% - extra perimeters calculated
    PF_TIMER_STAGE("make_perimeters: extra perimeters");

    BOOST_LOG_TRIVIAL(debug) << "Generating perimeters in parallel - start";
#if defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)
    // The worker crash test point fires only on a thread other than the one running this step.
    const std::thread::id crash_test_caller = std::this_thread::get_id();
#endif
    // Captures by reference so a test-hook build reaches the caller's thread id; otherwise only this is used.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()),
                      [&](const tbb::blocked_range<size_t> &range)
                      {
                          PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
#if defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)
                          if (std::this_thread::get_id() != crash_test_caller)
                              crash::crash_test_point("worker");
#endif
                          for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                          {
                              m_print->throw_if_canceled();
                              m_layers[layer_idx]->make_perimeters();
                              m_layers[layer_idx]->clear_visibility_cache();
                          }
                      });
    m_print->throw_if_canceled();
    report_progress(1.0f); // 100% - perimeter generation complete
    PF_TIMER_STAGE("make_perimeters: generate perimeters");
    {
        perf_print("[TIMING]   make_perimeters breakdown (thread-summed, Athena path):\n"
                   "[TIMING]     main walls:     %7.1fms (inner contour %7.1fms)\n"
                   "[TIMING]     all WallToolPaths runs: prep %7.1fms, voronoi construction %7.1fms, beading %7.1fms, "
                   "thin retry %7.1fms\n"
                   "[TIMING]       beading stages: central %7.1fms, bead count %7.1fms, noncentral %7.1fms, "
                   "transition ribs %7.1fms, extra ribs %7.1fms\n"
                   "[TIMING]       segments: init beadings %7.1fms, propagate %7.1fms, junctions %7.1fms, "
                   "connect %7.1fms\n"
                   "[TIMING]     traverse:       %7.1fms (fuzzy skin, overhang clipping)\n"
                   "[TIMING]     interlocking:   %7.1fms (phase 1 %7.1fms, phase 2 %7.1fms, lanes %7.1fms)\n"
                   "[TIMING]     extra perims:   %7.1fms\n",
                   g_pg_main_walls.ms(), g_pg_inner_contour.ms(), g_pg_wtp_prep.ms(), g_pg_voronoi.ms(),
                   g_pg_beading.ms(), g_pg_thin_retry.ms(), g_st_central.ms(), g_st_bead_count.ms(),
                   g_st_noncentral.ms(), g_st_trans_ribs.ms(), g_st_extra_ribs.ms(), g_st_seg_init.ms(),
                   g_st_seg_propagate.ms(), g_st_seg_junctions.ms(), g_st_seg_connect.ms(), g_pg_traverse.ms(),
                   g_pg_interlock.ms(), g_pg_il_phase1.ms(), g_pg_il_phase2.ms(), g_pg_il_lanes.ms(),
                   g_pg_extra_perims.ms());
        for (PerfAccumTimer *t :
             {&g_pg_main_walls,   &g_pg_voronoi,    &g_pg_inner_contour, &g_pg_traverse,      &g_pg_interlock,
              &g_pg_extra_perims, &g_pg_il_phase1,  &g_pg_il_phase2,     &g_pg_il_lanes,      &g_pg_wtp_prep,
              &g_pg_beading,      &g_pg_thin_retry, &g_st_central,       &g_st_bead_count,    &g_st_noncentral,
              &g_st_trans_ribs,   &g_st_extra_ribs, &g_st_seg_init,      &g_st_seg_propagate, &g_st_seg_junctions,
              &g_st_seg_connect})
            t->reset();
    }
    BOOST_LOG_TRIVIAL(debug) << "Generating perimeters in parallel - end";

    // One breadcrumb per object: the regions Serpentine handed to ordinary walls are visible in
    // the Preview as External perimeter paths inside an otherwise Serpentine print.
    if (const size_t fallbacks = m_serpentine_wall_fallbacks.load(std::memory_order_relaxed); fallbacks > 0)
        this->active_step_add_warning(
            PrintStateBase::WarningLevel::NON_CRITICAL,
            Luminary::format(_u8L("Serpentine generated %1% region(s) with ordinary walls because the pattern could "
                                  "not be hosted there (too thin or too intricate). Review the External perimeter "
                                  "paths in Preview."),
                             fallbacks));

    this->set_done(posPerimeters);
}

void PrintObject::prepare_infill()
{
    if (!this->set_started(posPrepareInfill))
        return;
    // The crash report's activity scope for this step.
    CRASH_SCOPE("prepare_infill", m_print->bed_index(), this->model_object()->id().id);
    PF_TIMER_RESET();

    const float total = g_progress_config.slicing.total_base();
    const float accum_start = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                              g_progress_config.slicing.process_sliced_regions +
                              g_progress_config.slicing.process_geometry + g_progress_config.slicing.build_layer_graph +
                              g_progress_config.slicing.perimeters;
    const float weight_range = g_progress_config.slicing.prepare_infill;

    // Helper lambda to report incremental progress within this phase
    auto report_progress = [&](float progress_within_phase)
    {
        float accum = accum_start + (weight_range * progress_within_phase);
        m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Preparing infill"));
    };

    report_progress(0.0f); // Start of phase

    if (m_typed_slices)
    {
        // Keeps detect_surfaces_type() sound when reslicing, which works with typed slices.
        // The preceding step (perimeter generator) only modifies extra_perimeters and the extra perimeters are only used by discover_vertical_shells()
        // with more than a single region. If this step does not use Surface::extra_perimeters or Surface::extra_perimeters is always zero, it is safe
        // to reset to the untyped slices before re-runnning detect_surfaces_type().
        for (Layer *layer : m_layers)
        {
            layer->restore_untyped_slices_no_extra_perimeters();
            m_print->throw_if_canceled();
        }
    }

    // This will assign a type (top/bottom/internal) to $layerm->slices.
    // Then the classifcation of $layerm->slices is transfered onto
    // the $layerm->fill_surfaces by clipping $layerm->fill_surfaces
    // by the cummulative area of the previous $layerm->fill_surfaces.
    this->detect_surfaces_type();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("prepare_infill: detect_surfaces_type");
    report_progress(0.25f); // 25% - surface types detected

    // Decide what surfaces are to be filled.
    // Here the stTop / stBottomBridge / stBottom infill is turned to just stInternal if zero top / bottom infill layers are configured.
    // Also tiny stInternal surfaces are turned to stInternalSolid.
    BOOST_LOG_TRIVIAL(info) << "Preparing fill surfaces..." << log_memory_info();
    for (auto *layer : m_layers)
        for (auto *region : layer->m_regions)
        {
            region->prepare_fill_surfaces();
            m_print->throw_if_canceled();
        }
    PF_TIMER_STAGE("prepare_infill: prepare_fill_surfaces");
    report_progress(0.5f); // 50% - fill surfaces prepared

    // Add solid fills to ensure the shell vertical thickness.
    this->discover_vertical_shells();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("prepare_infill: discover_vertical_shells");
    report_progress(0.75f); // 75% - vertical shells discovered

    // Debugging output.
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-final");
            layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-final");
        } // for each layer
    } // for each region
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

    // this will detect bridges and reverse bridges
    // and rearrange top/bottom/internal surfaces
    // It produces enlarged overlapping bridging areas.
    //
    // 1) stBottomBridge / stBottom infill is grown by 3mm and clipped by the total infill area. Bridges are detected. The areas may overlap.
    // 2) stTop is grown by 3mm and clipped by the grown bottom areas. The areas may overlap.
    // 3) Clip the internal surfaces by the grown top/bottom surfaces.
    // 4) Merge surfaces with the same style. This will mostly get rid of the overlaps.
    this->process_external_surfaces();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("prepare_infill: process_external_surfaces");
    report_progress(1.0f); // 100% - external surfaces processed, phase complete

    // Debugging output.
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("3_process_external_surfaces-final");
            layerm->export_region_fill_surfaces_to_svg_debug("3_process_external_surfaces-final");
        } // for each layer
    } // for each region
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

    // Detect, which fill surfaces are near external layers.
    // They will be split in internal and internal-solid surfaces.
    // The purpose is to add a configurable number of solid layers to support the TOP surfaces
    // and to add a configurable number of solid layers above the BOTTOM / BOTTOMBRIDGE surfaces
    // to close these surfaces reliably.
    this->discover_horizontal_shells();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("prepare_infill: discover_horizontal_shells");

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("7_discover_horizontal_shells-final");
            layerm->export_region_fill_surfaces_to_svg_debug("7_discover_horizontal_shells-final");
        } // for each layer
    } // for each region
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("8_clip_surfaces-final");
            layerm->export_region_fill_surfaces_to_svg_debug("8_clip_surfaces-final");
        } // for each layer
    } // for each region
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

    // The bridging, combination and above-bridge stages retype these surfaces in place; keep
    // the prepared set so they re-run from it without the typing stages above.
    for (Layer *layer : m_layers)
        for (LayerRegion *layerm : layer->m_regions)
            layerm->m_fill_surfaces_prepared = layerm->m_fill_surfaces;
    PF_TIMER_STAGE("prepare_infill: store prepared surfaces");

    this->set_done(posPrepareInfill);
}

// Bridging over sparse infill, infill combination across layers and the split of the infill
// above bridges, from the surfaces prepare_infill stored. The bridging stage generates the
// sparse infill polylines with the fill parameters to decide which bridges the infill anchors,
// so a fill change re-runs this step and not the surface typing.
void PrintObject::prepare_bridge_over_infill()
{
    if (!this->set_started(posBridgeOverInfill))
        return;
    // The crash report's activity scope for this step.
    CRASH_SCOPE("bridge_over_infill", m_print->bed_index(), this->model_object()->id().id);
    PF_TIMER_RESET();

    const float total = g_progress_config.slicing.total_base();
    const float accum_start = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                              g_progress_config.slicing.process_sliced_regions +
                              g_progress_config.slicing.process_geometry + g_progress_config.slicing.build_layer_graph +
                              g_progress_config.slicing.perimeters + g_progress_config.slicing.prepare_infill;
    const float weight_range = g_progress_config.slicing.bridge_over_infill;

    auto report_progress = [&](float progress_within_phase)
    {
        float accum = accum_start + (weight_range * progress_within_phase);
        m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Preparing infill"));
    };

    report_progress(0.0f); // Start of phase

    // Every stage below modifies the fill surfaces in place; start from the prepared set.
    for (Layer *layer : m_layers)
        for (LayerRegion *layerm : layer->m_regions)
            layerm->m_fill_surfaces = layerm->m_fill_surfaces_prepared;
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("bridge_over_infill: restore prepared surfaces");

    // With no fill surface anywhere the three stages have nothing to retype, and the
    // octrees / lightning generator they would build feed nothing.
    if (!this->has_fill_surfaces())
    {
        DBG_COUNT("BRIDGE_STAGES_SKIPPED_EMPTY");
        report_progress(1.0f);
        this->set_done(posBridgeOverInfill);
        return;
    }

    // the following step needs to be done before combination because it may need
    // to remove only half of the combined infill
    this->bridge_over_infill();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("bridge_over_infill: bridge_over_infill");
    report_progress(0.8f); // 80% - bridges over infill detected, the expensive stage

    // combine fill surfaces to honor the "infill every N layers" option
    this->combine_infill();
    m_print->throw_if_canceled();
    PF_TIMER_STAGE("bridge_over_infill: combine_infill");

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("9_prepare_infill-final");
            layerm->export_region_fill_surfaces_to_svg_debug("9_prepare_infill-final");
        } // for each layer
    } // for each region
    for (const Layer *layer : m_layers)
    {
        layer->export_region_slices_to_svg_debug("9_prepare_infill-final");
        layer->export_region_fill_surfaces_to_svg_debug("9_prepare_infill-final");
    } // for each layer
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

    PrepareInfill::SurfaceRefs surfaces;
    for (const Layer *layer : m_layers)
    {
        surfaces.emplace_back();
        for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        {
            LayerRegion *layerm = layer->m_regions[region_id];
            if (!layerm->fill_surfaces().empty() && layerm->region().config().over_bridge_speed > 0)
            {
                surfaces.back().push_back(std::ref(layerm->m_fill_surfaces));
            }
        }
    }
    constexpr double infill_over_bridges_expand{1.0};
    PrepareInfill::separate_infill_above_bridges(surfaces, infill_over_bridges_expand);
    PF_TIMER_STAGE("bridge_over_infill: separate_infill_above_bridges");
    report_progress(1.0f); // 100% - phase complete

    this->set_done(posBridgeOverInfill);
}

void PrintObject::clear_fills()
{
    for (Layer *layer : m_layers)
        layer->clear_fills();
}

// The adaptive-infill octrees and the lightning generator are built by the bridging stage from
// its surfaces and the fill parameters, so they are released with that step.
void PrintObject::clear_fill_structures()
{
    m_adaptive_fill_octrees.first.reset();
    m_adaptive_fill_octrees.second.reset();
    m_lightning_generator.reset();
}

bool PrintObject::has_fill_surfaces() const
{
    for (const Layer *layer : m_layers)
        for (const LayerRegion *layerm : layer->regions())
            if (!layerm->fill_surfaces().empty())
                return true;
    return false;
}

namespace
{

// True when a path of the pattern lies on a layer the pattern does not have, or has fewer than two points. This is the
// "paths" guard, which then applies to every layer of the object.
bool drawn_paths_fault(const DrawnPattern &pattern)
{
    return std::any_of(
        pattern.paths.begin(), pattern.paths.end(), [&pattern](const DrawnPath &path)
        { return path.layer < 0 || size_t(path.layer) >= pattern.heights.size() || path.points.size() < 2; });
}

// The first guard of the drawn install that applies to one layer of the object, or null when the pattern can be
// installed on that layer. paths_fault: what drawn_paths_fault returns for the pattern. centre: the centre of the
// bounding box of the first layer's slices.
const char *drawn_layer_guard(const PrintObject &object, size_t layer_idx, const DrawnPattern &pattern,
                              bool paths_fault, const std::optional<Point> &centre)
{
    const Layer &layer = *object.get_layer(int(layer_idx));
    if (pattern.refused != DrawnRefusal::None)
        return "refused";
    if (paths_fault)
        return "paths";
    if (object.layer_count() != pattern.heights.size())
        return "layers";
    if (std::abs(layer.height - pattern.heights[layer_idx]) > 1e-6)
        return "height";
    if (layer.lslices_ex.empty() || layer.lslices_ex.front().islands.empty() || !centre)
        return "no_island";
    if (layer.region_count() != 1)
        return "regions";
    const LayerRegion &layerm = *layer.get_region(0);
    if (!layerm.perimeters().empty() || !layerm.thin_fills().empty())
        return "walls";
    // The drawn fill is printed with the wall tool and planned with the infill tool.
    if (layerm.region().config().perimeter_extruder.value != layerm.region().config().infill_extruder.value)
        return "tools";
    return nullptr;
}

} // namespace

void PrintObject::infill()
{
    // prerequisites
    this->prepare_infill();
    this->prepare_bridge_over_infill();

    if (this->set_started(posInfill))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("infill", m_print->bed_index(), this->model_object()->id().id);
        // TRN Status for the Print calculation
        const float total = g_progress_config.slicing.total_base();
        const float accum_start = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                                  g_progress_config.slicing.process_sliced_regions +
                                  g_progress_config.slicing.process_geometry +
                                  g_progress_config.slicing.build_layer_graph + g_progress_config.slicing.perimeters +
                                  g_progress_config.slicing.prepare_infill +
                                  g_progress_config.slicing.bridge_over_infill;
        const float weight_range = g_progress_config.slicing.making_infill;

        // Helper lambda to report incremental progress within this phase
        auto report_progress = [&](float progress_within_phase)
        {
            float accum = accum_start + (weight_range * progress_within_phase);
            m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Making infill"));
        };

        report_progress(0.0f); // Start of phase
        PF_TIMER_RESET();

        const auto &adaptive_fill_octree = this->m_adaptive_fill_octrees.first;
        const auto &support_fill_octree = this->m_adaptive_fill_octrees.second;

        BOOST_LOG_TRIVIAL(debug) << "Filling layers in parallel - start";
        // An object with no fill surface on any layer (every region solid-less, or filled by
        // another feature) has nothing for make_fills to do.
        if (!this->has_fill_surfaces())
            DBG_COUNT("FILL_STAGES_SKIPPED_EMPTY");
        else
            tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()),
                              [this, &adaptive_fill_octree,
                               &support_fill_octree](const tbb::blocked_range<size_t> &range)
                              {
                                  PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                                  for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                                  {
                                      m_print->throw_if_canceled();
                                      m_layers[layer_idx]->make_fills(adaptive_fill_octree.get(),
                                                                      support_fill_octree.get(),
                                                                      this->m_lightning_generator.get());
                                  }
                              });
        m_print->throw_if_canceled();
        report_progress(1.0f); // 100% - infill generation complete
        PF_TIMER_STAGE("infill: make_fills (parallel)");
        {
            perf_print("[TIMING]   make_fills breakdown (%d layers, thread-summed):\n"
                       "[TIMING]     group_fills:    %7.1fms\n"
                       "[TIMING]     intersection:   %7.1fms\n"
                       "[TIMING]     fill_surface:   %7.1fms\n",
                       g_mf_layer_count.load(), g_mf_group_fills.ms(), g_mf_intersection.ms(), g_mf_fill_surface.ms());
            g_mf_group_fills.reset();
            g_mf_intersection.reset();
            g_mf_fill_surface.reset();
            g_mf_layer_count = 0;
        }
        BOOST_LOG_TRIVIAL(debug) << "Filling layers in parallel - end";
        /*  we could free memory now, but this would make this step not idempotent
        ### $_->fill_surfaces->clear for map @{$_->regions}, @{$object->layers};
        */
        // A calibration test's drawn body prints in place of the object's fills, whether or not the object had a fill
        // surface. If the install leaves a layer without fill, the slice stops with the test's own cause before the
        // step is marked done. The reason is the guard of the lowest such layer, or "unnamed" when checking the guards
        // again finds none.
        if (std::optional<DrawnPattern> pattern = calibration_drawn_pattern(*m_print, *this);
            pattern.has_value() && install_drawn_paths(*pattern) < m_layers.size())
        {
            const bool paths_fault = drawn_paths_fault(*pattern);
            const std::optional<Point> centre = calibration_drawn_centre(*this);
            const char *reason = "unnamed";
            for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++layer_idx)
                if (const char *guard = drawn_layer_guard(*this, layer_idx, *pattern, paths_fault, centre))
                {
                    reason = guard;
                    break;
                }
            CalibrationCause cause{CalibrationCode::drawn_not_installed, {reason}};
            const std::string sentence = calibration_reason_text(cause);
            throw CalibrationRefused(std::move(cause), sentence);
        }
        this->set_done(posInfill);
    }
}

size_t PrintObject::install_drawn_paths(const DrawnPattern &pattern)
{
    const std::optional<Point> centre = calibration_drawn_centre(*this);
    const std::string &object_name = this->model_object()->name;

    // The pattern's paths sorted by layer, each layer's paths in the pattern's order. A path on a layer the pattern
    // does not have is in no layer's list.
    std::vector<std::vector<const DrawnPath *>> layer_paths(pattern.heights.size());
    const bool paths_fault = drawn_paths_fault(pattern);
    for (const DrawnPath &path : pattern.paths)
    {
        if (path.layer >= 0 && size_t(path.layer) < layer_paths.size())
            layer_paths[size_t(path.layer)].push_back(&path);
    }

    size_t filled = 0;
    for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++layer_idx)
    {
        Layer *layer = m_layers[layer_idx];
        // Cleared first, so a second call leaves the same fills and a guarded layer keeps none.
        layer->clear_fills();

        // If any guard applies, the layer is left without fill.
        if (const char *guard = drawn_layer_guard(*this, layer_idx, pattern, paths_fault, centre))
        {
            DBG_COUNT("CAL_DRAWN_GUARD");
            if (debug_enabled(DBG_PERIMETERS))
                dbg_log(DBG_PERIMETERS, layer->print_z, "CALDRAWN",
                        "object=%s layer=%d paths=0 lines=0 cells=0 reason=%s", object_name.c_str(), int(layer_idx),
                        guard);
            continue;
        }

        // One bead as a wall path: its points placed around the centre, with the flow of its width at this layer's
        // height.
        const float height = float(layer->height);
        auto make_path = [&](const DrawnPath &path)
        {
            Polyline polyline;
            polyline.points.reserve(path.points.size());
            for (const DrawnPoint &point : path.points)
                polyline.points.push_back(
                    Point(centre->x() + scaled<coord_t>(point.x), centre->y() + scaled<coord_t>(point.y)));
            const bool external = path.role == DrawnRole::ExternalPerimeter;
            const float width = float(path.width);
            const ExtrusionRole role = external ? ExtrusionRole::ExternalPerimeter : ExtrusionRole::Perimeter;
            const ExtrusionFlow flow{Flow(width, height, float(pattern.nozzle)).mm3_per_mm(), width, height};
            ExtrusionAttributes attributes{role, flow, uint16_t(external ? 0 : 1)};
            attributes.drawn_cell = int16_t(path.cell);
            return ExtrusionPath(std::move(polyline), attributes);
        };

        // The layer's paths in the pattern's order. A path and the paths after it that continue it print as one line.
        // The first path of a layer always starts a line, even if it is marked to continue.
        const std::vector<const DrawnPath *> &paths = layer_paths[layer_idx];
        ExtrusionEntityCollection collection;
        collection.no_sort = true;
        std::unordered_set<int> cells;
        for (size_t first = 0; first < paths.size();)
        {
            size_t end = first + 1;
            while (end < paths.size() && paths[end]->continues)
                ++end;
            if (end - first == 1)
                collection.append(make_path(*paths[first]));
            else
            {
                ExtrusionMultiPath line;
                line.paths.reserve(end - first);
                for (size_t i = first; i < end; ++i)
                    line.paths.push_back(make_path(*paths[i]));
                collection.append(std::move(line));
            }
            for (size_t i = first; i < end; ++i)
                if (paths[i]->cell >= 0)
                    cells.insert(paths[i]->cell);
            first = end;
        }

        // Stored in region 0's fills and assigned to the layer's first island, the way make_fills stores a fill.
        LayerRegion *layerm = layer->get_region(0);
        const uint32_t stored = uint32_t(layerm->m_fills.entities.size());
        const size_t lines = collection.entities.size();
        layerm->m_fills.append(std::move(collection));
        layer->lslices_ex.front().islands.front().add_fill_range(LayerExtrusionRange{0, {stored, stored + 1}});

        ++filled;
        DBG_COUNT("CAL_DRAWN_LAYERS");
        DBG_COUNT_ADD("CAL_DRAWN_PATHS", paths.size());
        if (debug_enabled(DBG_PERIMETERS))
            dbg_log(DBG_PERIMETERS, layer->print_z, "CALDRAWN",
                    "object=%s layer=%d paths=%d lines=%d cells=%d reason=ok", object_name.c_str(), int(layer_idx),
                    int(paths.size()), int(lines), int(cells.size()));
    }
    return filled;
}

void PrintObject::ironing()
{
    if (this->set_started(posIroning))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("ironing", m_print->bed_index(), this->model_object()->id().id);
        BOOST_LOG_TRIVIAL(debug) << "Ironing in parallel - start";
        PF_TIMER_RESET();
        tbb::parallel_for(
            // Ironing starting with layer 0 to support ironing all surfaces.
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this](const tbb::blocked_range<size_t> &range)
            {
                PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                {
                    m_print->throw_if_canceled();
                    m_layers[layer_idx]->make_ironing();
                }
            });
        m_print->throw_if_canceled();
        PF_TIMER_STAGE("ironing: make_ironing (parallel)");
        BOOST_LOG_TRIVIAL(debug) << "Ironing in parallel - end";
        this->set_done(posIroning);
    }
}

void PrintObject::generate_support_spots()
{
    if (this->set_started(posSupportSpotsSearch))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("generate_support_spots", m_print->bed_index(), this->model_object()->id().id);
        // Objects covered by automatic supports skip the search. Everything else is analyzed,
        // including manually painted objects: the alert step filters out the trouble spots the
        // enforcers already cover and alerts on the rest.
        // The support painting gizmo can trigger a re-slice if it needs this data.
        if (this->has_automatic_support())
        {
            BOOST_LOG_TRIVIAL(debug) << "Skipping support spots search - automatic supports cover this object";
            this->set_done(posSupportSpotsSearch);
            return;
        }
        BOOST_LOG_TRIVIAL(debug) << "Searching support spots - start";
        const float total = g_progress_config.slicing.total_with_conditionals(true, false, false, false, false);
        const float accum_start = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                                  g_progress_config.slicing.process_sliced_regions +
                                  g_progress_config.slicing.process_geometry +
                                  g_progress_config.slicing.build_layer_graph + g_progress_config.slicing.perimeters +
                                  g_progress_config.slicing.prepare_infill +
                                  g_progress_config.slicing.bridge_over_infill +
                                  g_progress_config.slicing.making_infill;
        const float weight_range = g_progress_config.slicing.support_spots;

        // Helper lambda to report incremental progress within this phase
        auto report_progress = [&](float progress_within_phase)
        {
            float accum = accum_start + (weight_range * progress_within_phase);
            m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Searching support spots"));
        };

        report_progress(0.0f); // Start of phase
        if (!this->shared_regions()->generated_support_points.has_value())
        {
            PrintTryCancel cancel_func = m_print->make_try_cancel();
            SupportSpotsGenerator::Params params{this->print()->m_config.filament_type.values,
                                                 float(this->config().perimeter_acceleration.getFloat()),
                                                 this->config().raft_layers.getInt(), this->config().brim_type.value,
                                                 float(this->config().brim_width.getFloat())};
            PF_TIMER_RESET();
            auto [supp_points, partial_objects] = SupportSpotsGenerator::full_search(this, cancel_func, params);
            PF_TIMER_STAGE("support spots: full_search");
            Transform3d po_transform = this->trafo_centered();
            if (this->layer_count() > 0)
            {
                po_transform = Geometry::translation_transform(Vec3d{0, 0, this->layers().front()->bottom_z()}) *
                               po_transform;
            }
            this->m_shared_regions->generated_support_points = {po_transform, supp_points, partial_objects};
            m_print->throw_if_canceled();
        }
        report_progress(1.0f); // 100% - support spot search complete
        BOOST_LOG_TRIVIAL(debug) << "Searching support spots - end";
        this->set_done(posSupportSpotsSearch);
    }
}

void PrintObject::generate_support_material()
{
    if (this->set_started(posSupportMaterial))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("generate_support_material", m_print->bed_index(), this->model_object()->id().id);
        this->clear_support_layers();
        if ((this->has_support() && m_layers.size() > 1) || (this->has_raft() && !m_layers.empty()))
        {
            const float total = g_progress_config.slicing.total_with_conditionals(false, true, false, false, false);
            const float accum_start = g_progress_config.slicing.prepare_layers +
                                      g_progress_config.slicing.slice_volumes +
                                      g_progress_config.slicing.process_sliced_regions +
                                      g_progress_config.slicing.process_geometry +
                                      g_progress_config.slicing.build_layer_graph +
                                      g_progress_config.slicing.perimeters + g_progress_config.slicing.prepare_infill +
                                      g_progress_config.slicing.bridge_over_infill +
                                      g_progress_config.slicing.making_infill;
            const float weight_range = g_progress_config.slicing.support_material;

            // Helper lambda to report incremental progress within this phase
            auto report_progress = [&](float progress_within_phase)
            {
                float accum = accum_start + (weight_range * progress_within_phase);
                m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Generating support material"));
            };

            report_progress(0.0f); // Start of phase
            this->_generate_support_material();
            m_print->throw_if_canceled();
            report_progress(1.0f); // 100% - support material generation complete
        }
        else
        {
        }
        this->set_done(posSupportMaterial);
    }
}

// First-trip warning for a generated extrusion width above the width warning maximum, mirroring
// the print stability alert: it appears while slicing, at the first path that trips the limit,
// once per slicing run for the whole plate. The trip z is whichever offending layer wins the
// parallel race, so it names an offender, not necessarily the lowest one. Thread safe; callers
// run inside TBB layer loops. Geometric widths, not extrusion-rate derived ones, so deliberate
// over-extrusion does not register. The width warning minimum is not checked against generated
// beads: gap fill and thin walls are narrower by design. On a multi-object plate a partial
// re-slice re-checks only the invalidated objects; a cached object's overrun stays current in
// its stored step warning and the completion refresh re-pushes it. A user dismissal holds
// for the rest of that slicing run.
bool PrintObject::width_overrun_tripped() const
{
    return m_print->width_overrun_tripped();
}

bool PrintObject::calibration_owns_wall_width() const
{
    const CalibrationPtr &calibration = m_print->model().calibration();
    return calibration != nullptr && calibration->resolved().flow_test && this->model_object() != nullptr &&
           calibration->owns(this->model_object()->id());
}

void PrintObject::warn_on_width_overrun(float width_mm, double nozzle_diameter, double warn_max_pct, double print_z)
{
    if (!m_print->trip_width_overrun())
        return;
    dbg_log(DBG_PERIMETERS, print_z, "WIDTHWARN", "trip w=%.3f nozzle=%.3f pct=%d limit_pct=%d", double(width_mm),
            nozzle_diameter, int(std::lround(100. * double(width_mm) / nozzle_diameter)),
            int(std::lround(warn_max_pct)));
    // The width carries three decimals, as the G-code WIDTH comment does: two cannot resolve the
    // half percent that trips the whole-percent check on a small nozzle.
    this->active_step_add_warning(
        PrintStateBase::WarningLevel::NON_CRITICAL,
        Luminary::format(_u8L("An extrusion width of %1% mm (%2%%% of the nozzle diameter) exceeds the "
                              "width warning maximum of %3%%%, at z = %4% mm."),
                         float_to_string_decimal_point(double(width_mm), 3),
                         int(std::lround(100. * double(width_mm) / nozzle_diameter)), int(std::lround(warn_max_pct)),
                         float_to_string_decimal_point(print_z, 2)));
}

void PrintObject::estimate_curled_extrusions()
{
    if (this->set_started(posEstimateCurledExtrusions))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("estimate_curled_extrusions", m_print->bed_index(), this->model_object()->id().id);
        if (this->config().avoid_crossing_curled_overhangs ||
            std::any_of(this->print()->m_print_regions.begin(), this->print()->m_print_regions.end(),
                        [](const PrintRegion *region)
                        { return region->config().enable_dynamic_overhang_speeds.getBool(); }))
        {
            BOOST_LOG_TRIVIAL(debug) << "Estimating areas with curled extrusions - start";
            const float total = g_progress_config.slicing.total_with_conditionals(false, false, true, false, false);
            const float accum = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                                g_progress_config.slicing.process_sliced_regions +
                                g_progress_config.slicing.process_geometry +
                                g_progress_config.slicing.build_layer_graph + g_progress_config.slicing.perimeters +
                                g_progress_config.slicing.prepare_infill +
                                g_progress_config.slicing.bridge_over_infill + g_progress_config.slicing.making_infill +
                                g_progress_config.slicing.curled_extrusions;
            m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Estimating curled extrusions"));

            // Estimate curling of support material and add it to the malformaition lines of each layer
            float support_flow_width = support_material_flow(this, this->config().layer_height).width();
            SupportSpotsGenerator::Params params{this->print()->m_config.filament_type.values,
                                                 float(this->config().perimeter_acceleration.getFloat()),
                                                 this->config().raft_layers.getInt(), this->config().brim_type.value,
                                                 float(this->config().brim_width.getFloat())};
            PF_TIMER_RESET();
            SupportSpotsGenerator::estimate_supports_malformations(this->support_layers(), support_flow_width, params);
            SupportSpotsGenerator::estimate_malformations(this->layers(), params);
            PF_TIMER_STAGE("curled extrusions: estimate");
            m_print->throw_if_canceled();
            BOOST_LOG_TRIVIAL(debug) << "Estimating areas with curled extrusions - end";
        }
        if (debug_enabled(DBG_PERIMETERS))
        {
            // Determinism fingerprint of the curled lines the travel planner avoids: `hash` is
            // order-insensitive, `ord` follows the stored order.
            auto emit = [](const char *kind, size_t index, const Layer &layer)
            {
                uint64_t hash = 0, ord = 1469598103934665603ull;
                for (const Line &line : layer.curled_lines)
                {
                    const uint64_t h = DetermFingerprint::polyline(Points{line.a, line.b});
                    hash += h;
                    ord = DetermFingerprint::mix(ord, h);
                }
                dbg_log(DBG_PERIMETERS, layer.print_z, "DETERM",
                        "CURLED_FP kind=%s idx=%zu lines=%zu hash=%016llx ord=%016llx", kind, index,
                        layer.curled_lines.size(), (unsigned long long) hash, (unsigned long long) ord);
            };
            for (size_t i = 0; i < m_layers.size(); ++i)
                emit("object", i, *m_layers[i]);
            for (size_t i = 0; i < m_support_layers.size(); ++i)
                emit("support", i, *m_support_layers[i]);
        }
        this->set_done(posEstimateCurledExtrusions);
    }
}

void PrintObject::calculate_overhanging_perimeters()
{
    if (this->set_started(posCalculateOverhangingPerimeters))
    {
        // The crash report's activity scope for this step.
        CRASH_SCOPE("calculate_overhanging_perimeters", m_print->bed_index(), this->model_object()->id().id);
        BOOST_LOG_TRIVIAL(debug) << "Calculating overhanging perimeters - start";
        const float total = g_progress_config.slicing.total_with_conditionals(false, false, false, true, false);
        const float accum = g_progress_config.slicing.prepare_layers + g_progress_config.slicing.slice_volumes +
                            g_progress_config.slicing.process_sliced_regions +
                            g_progress_config.slicing.process_geometry + g_progress_config.slicing.build_layer_graph +
                            g_progress_config.slicing.perimeters + g_progress_config.slicing.prepare_infill +
                            g_progress_config.slicing.bridge_over_infill + g_progress_config.slicing.making_infill +
                            g_progress_config.slicing.overhanging_perims;
        m_print->set_status(static_cast<int>((accum / total) * 33.0f), _u8L("Calculating overhanging perimeters"));
        std::vector<unsigned int> extruders;
        std::unordered_set<const PrintRegion *> regions_with_dynamic_speeds;
        for (const PrintRegion *pr : this->print()->m_print_regions)
        {
            if (pr->config().enable_dynamic_overhang_speeds.getBool())
            {
                regions_with_dynamic_speeds.insert(pr);
            }
            extruders.clear();
            pr->collect_object_printing_extruders(*this->print(), extruders);
            auto cfg = this->print()->config();
            if (std::any_of(extruders.begin(), extruders.end(), [&cfg](unsigned int extruder_id)
                            { return cfg.enable_dynamic_fan_speeds.get_at(extruder_id); }))
            {
                regions_with_dynamic_speeds.insert(pr);
            }
        }

        if (!regions_with_dynamic_speeds.empty())
        {
            std::unordered_map<size_t, AABBTreeLines::LinesDistancer<CurledLine>> curled_lines;
            std::unordered_map<size_t, AABBTreeLines::LinesDistancer<Linef>> unscaled_polygons_lines;
            for (const Layer *l : this->layers())
            {
                curled_lines[l->id()] = AABBTreeLines::LinesDistancer<CurledLine>{l->curled_lines};
                unscaled_polygons_lines[l->id()] = AABBTreeLines::LinesDistancer<Linef>{to_unscaled_linesf(l->lslices)};
            }
            curled_lines[size_t(-1)] = {};
            unscaled_polygons_lines[size_t(-1)] = {};

            tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()),
                              [this, &curled_lines, &unscaled_polygons_lines,
                               &regions_with_dynamic_speeds](const tbb::blocked_range<size_t> &range)
                              {
                                  PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                                  for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                                  {
                                      auto l = m_layers[layer_idx];
                                      if (l->id() == 0)
                                      { // first layer, do not split
                                          continue;
                                      }
                                      for (LayerRegion *layer_region : l->regions())
                                      {
                                          if (regions_with_dynamic_speeds.find(layer_region->m_region) ==
                                              regions_with_dynamic_speeds.end())
                                          {
                                              continue;
                                          }
                                          size_t prev_layer_id = l->lower_layer ? l->lower_layer->id() : size_t(-1);
                                          // Split from the perimeters as generated: a re-run of this
                                          // step must not split already split paths.
                                          if (layer_region->m_perimeters_unsplit.empty())
                                              layer_region->m_perimeters_unsplit = layer_region->m_perimeters;
                                          else
                                              layer_region->m_perimeters = layer_region->m_perimeters_unsplit;
                                          layer_region->m_perimeters =
                                              ExtrusionProcessor::calculate_and_split_overhanging_extrusions(
                                                  &layer_region->m_perimeters, unscaled_polygons_lines[prev_layer_id],
                                                  curled_lines[l->id()]);
                                      }
                                  }
                              });

            m_print->throw_if_canceled();
            BOOST_LOG_TRIVIAL(debug) << "Calculating overhanging perimeters - end";
        }
        this->set_done(posCalculateOverhangingPerimeters);
    }
}

std::pair<FillAdaptive::OctreePtr, FillAdaptive::OctreePtr> PrintObject::prepare_adaptive_infill_data(
    const std::vector<std::pair<const Surface *, float>> &surfaces_w_bottom_z) const
{
    using namespace FillAdaptive;

    auto [adaptive_line_spacing, support_line_spacing] = adaptive_fill_line_spacing(*this);
    if ((adaptive_line_spacing == 0. && support_line_spacing == 0.) || this->layers().empty())
        return std::make_pair(OctreePtr(), OctreePtr());

    indexed_triangle_set mesh = this->model_object()->raw_indexed_triangle_set();
    // Rotate mesh and build octree on it with axis-aligned (standart base) cubes.
    auto to_octree = transform_to_octree().toRotationMatrix();
    its_transform(mesh, to_octree * this->trafo_centered(), true);

    // Triangulate internal bridging surfaces.
    std::vector<std::vector<Vec3d>> overhangs(std::max(surfaces_w_bottom_z.size(), size_t(1)));
    // ^ make sure vector is not empty, even with no briding surfaces we still want to build the adaptive trees later, some continue normally
    tbb::parallel_for(tbb::blocked_range<int>(0, surfaces_w_bottom_z.size()),
                      [this, &to_octree, &overhangs, &surfaces_w_bottom_z](const tbb::blocked_range<int> &range)
                      {
                          PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                          for (int surface_idx = range.begin(); surface_idx < range.end(); ++surface_idx)
                          {
                              std::vector<Vec3d> &out = overhangs[surface_idx];
                              m_print->throw_if_canceled();
                              append(out, triangulate_expolygon_3d(surfaces_w_bottom_z[surface_idx].first->expolygon,
                                                                   surfaces_w_bottom_z[surface_idx].second));
                              for (Vec3d &p : out)
                                  p = (to_octree * p).eval();
                          }
                      });
    // and gather them.
    for (size_t i = 1; i < overhangs.size(); ++i)
        append(overhangs.front(), std::move(overhangs[i]));

    return std::make_pair(adaptive_line_spacing ? build_octree(mesh, overhangs.front(), adaptive_line_spacing, false)
                                                : OctreePtr(),
                          support_line_spacing ? build_octree(mesh, overhangs.front(), support_line_spacing, true)
                                               : OctreePtr());
}

FillLightning::GeneratorPtr PrintObject::prepare_lightning_infill_data()
{
    bool has_lightning_infill = false;
    coordf_t lightning_density = 0.;
    size_t lightning_cnt = 0;
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        if (const PrintRegionConfig &config = this->printing_region(region_id).config();
            config.fill_density > 0 && config.fill_pattern == ipLightning)
        {
            has_lightning_infill = true;
            lightning_density += config.fill_density;
            ++lightning_cnt;
        }

    if (has_lightning_infill)
        lightning_density /= coordf_t(lightning_cnt);

    return has_lightning_infill ? FillLightning::build_generator(std::as_const(*this), lightning_density,
                                                                 [this]() -> void { this->throw_if_canceled(); })
                                : FillLightning::GeneratorPtr();
}

void PrintObject::clear_layers()
{
    for (Layer *l : m_layers)
        delete l;
    m_layers.clear();
}

Layer *PrintObject::add_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z)
{
    m_layers.emplace_back(new Layer(id, this, height, print_z, slice_z));
    return m_layers.back();
}

void PrintObject::clear_support_layers()
{
    for (Layer *l : m_support_layers)
        delete l;
    m_support_layers.clear();
}

void PrintObject::remove_synthetic_support_layers()
{
    auto it = std::remove_if(m_support_layers.begin(), m_support_layers.end(),
                             [](SupportLayer *layer)
                             {
                                 if (layer->id() != size_t(-1))
                                     return false;
                                 DBG_COUNT("WIPE_TOWER_SYNTHETIC_LAYER_DROPPED");
                                 delete layer;
                                 return true;
                             });
    m_support_layers.erase(it, m_support_layers.end());
}

SupportLayer *PrintObject::add_support_layer(int id, int interface_id, coordf_t height, coordf_t print_z)
{
    m_support_layers.emplace_back(new SupportLayer(id, interface_id, this, height, print_z, -1));
    return m_support_layers.back();
}

SupportLayerPtrs::iterator PrintObject::insert_support_layer(SupportLayerPtrs::iterator pos, size_t id,
                                                             size_t interface_id, coordf_t height, coordf_t print_z,
                                                             coordf_t slice_z)
{
    return m_support_layers.insert(pos, new SupportLayer(id, interface_id, this, height, print_z, slice_z));
}

// Called by Print::apply().
// This method only accepts PrintObjectConfig and PrintRegionConfig option keys.
namespace
{

// The conditional rows of the invalidation table: what a key invalidates besides its fixed
// steps, decided from the object's state or from the old and new values.
enum class InvalidationRule : uint8_t
{
    None,
    // "perimeters": the painted fuzzy skin segmentation depth follows the perimeter count.
    PerimetersFuzzyPainted,
    // "fuzzy_skin_painted_perimeters": the painted segmentation lives in posSlice.
    FuzzySkinPainted,
    // "support_material": with a soluble (no gap) interface and no bridge gap, the bridging
    // logic flips with the supports, which is decided at slicing.
    SupportMaterialSolubleGap,
    // "bottom_solid_layers": a spiral vase re-slices; serpentine solid surfaces re-run perimeters.
    BottomSolidLayers,
    // "top_solid_layers": serpentine solid surfaces re-run perimeters.
    TopSolidLayers,
    // "over_bridge_speed": the surfaces above bridges are separated only when the speed is
    // nonzero, so crossing zero re-runs the bridging step; every change re-exports.
    OverBridgeSpeed,
    // "fill_density": crossing 0% or 100% changes what the perimeters produce.
    FillDensity,
    // A wall setting read by the export: the perimeter step also compares it between the regions
    // of a layer to decide which share their walls, so it re-runs where the object has more than
    // one region.
    WallGrouping,
};

struct ObjectKeyInvalidation
{
    std::vector<PrintObjectStep> object_steps;
    std::vector<PrintStep> print_steps;
    InvalidationRule rule{InvalidationRule::None};
};

// One row per object or region key. A key with no row invalidates every step (the fallback
// the table is meant to keep empty); a key in two rows is a mistake, asserted at build time.
const std::unordered_map<std::string, ObjectKeyInvalidation> &object_key_invalidation_table()
{
    static const std::unordered_map<std::string, ObjectKeyInvalidation> table = []()
    {
        std::unordered_map<std::string, ObjectKeyInvalidation> t;
        auto add = [&t](std::initializer_list<const char *> keys, std::vector<PrintObjectStep> object_steps,
                        std::vector<PrintStep> print_steps = {}, InvalidationRule rule = InvalidationRule::None)
        {
            for (const char *key : keys)
            {
                assert(t.find(key) == t.end());
                t[key] = ObjectKeyInvalidation{object_steps, print_steps, rule};
            }
        };
        // Brim is printed below supports, support invalidates brim and skirt.
        add({"brim_width", "brim_separation", "brim_type", "brim_ears_detection_length", "brim_ears_max_angle"},
            {posSupportSpotsSearch, posSupportMaterial});
        add({"perimeters"}, {posPerimeters}, {}, InvalidationRule::PerimetersFuzzyPainted);
        add({"extra_perimeters",
             "extra_perimeters_on_overhangs",
             "perimeter_extrusion_width",
             "infill_overlap",
             "external_perimeters_first",
             "top_one_perimeter_type",
             "only_one_perimeter_first_layer",
             "min_wall_length",
             "serpentine_enabled",
             "serpentine_extrusion_width",
             "serpentine_overlap",
             "serpentine_max_bead",
             "serpentine_solid_surfaces",
             "serpentine_ridges",
             "serpentine_aim",
             "serpentine_limit_depth",
             "serpentine_depth",
             "serpentine_relaxed",
             "serpentine_spacing",
             "serpentine_outer_loop"},
            {posPerimeters});
        add({"layer_height",
             "mmu_segmented_region_max_width",
             "mmu_segmented_region_interlocking_depth",
             "raft_layers",
             "raft_contact_distance",
             "slice_closing_radius",
             "slicing_mode",
             "interlocking_beam",
             "interlocking_orientation",
             "interlocking_beam_layer_count",
             "interlocking_depth",
             "interlocking_boundary_avoidance",
             "interlocking_beam_width",
             "elefant_foot_compensation",
             "support_material_contact_distance",
             "xy_size_compensation",
             "perimeter_generator",
             "wall_transition_length",
             "wall_transition_filter_deviation",
             "wall_transition_angle",
             "wall_distribution_count",
             "min_feature_size",
             "min_bead_width",
             "color_mixing_base_extruder",
             "color_mixing_base_layers",
             "support_material_contact_distance_custom"},
            {posSlice});
        // These flip the automatic-support predicate that decides whether the stability
        // analysis runs; a skipped search is marked done with no data, so it must be
        // reconsidered. Enforce-layers only feeds the alert-step filter and stays out.
        add({"support_material"}, {posSupportMaterial, posSupportSpotsSearch}, {},
            InvalidationRule::SupportMaterialSolubleGap);
        add({"support_material_auto"}, {posSupportMaterial, posSupportSpotsSearch});
        add({"support_material_angle",
             "support_material_buildplate_only",
             "support_material_enforce_layers",
             "support_material_extruder",
             "support_material_extrusion_width",
             "support_material_bottom_contact_distance",
             "support_material_interface_layers",
             "support_material_bottom_interface_layers",
             "support_material_interface_pattern",
             "support_material_interface_contact_loops",
             "support_material_interface_extruder",
             "support_material_interface_spacing",
             "support_material_pattern",
             "support_material_style",
             "support_material_xy_spacing",
             "support_material_spacing",
             "support_material_closing_radius",
             "support_material_threshold",
             "support_material_with_sheath",
             "support_baobab_angle",
             "support_baobab_angle_slow",
             "support_baobab_trunk_consolidation",
             "support_baobab_canopy_density",
             "support_baobab_max_canopy_angle",
             "support_baobab_plant_on_model",
             "support_baobab_trunk_diameter",
             "support_baobab_trunk_diameter_angle",
             "support_baobab_trunk_distance",
             "support_baobab_min_opening",
             "support_tree_angle",
             "support_tree_angle_slow",
             "support_tree_branch_diameter",
             "support_tree_branch_diameter_angle",
             "support_tree_branch_diameter_double_wall",
             "support_tree_top_rate",
             "support_tree_branch_distance",
             "support_tree_tip_diameter",
             "support_tree_min_opening",
             "raft_expansion",
             "raft_first_layer_density",
             "raft_first_layer_expansion",
             "dont_support_bridges",
             "support_material_bottom_contact_extrusion_width",
             "support_material_top_contact_extrusion_width",
             "support_material_interface_extrusion_width",
             "support_material_min_area"},
            {posSupportMaterial});
        // Gates the stability search and the alert it feeds.
        add({"support_alerts"}, {posSupportSpotsSearch}, {psAlertWhenSupportsNeeded});
        add({"bottom_solid_layers"}, {posPrepareInfill}, {}, InvalidationRule::BottomSolidLayers);
        add({"top_solid_layers"}, {posPrepareInfill}, {}, InvalidationRule::TopSolidLayers);
        // Read by the surface typing, the shells and the external surfaces; fill_pattern and
        // the flows also by the fill-surface preparation and the infill combination.
        add({"interface_shells", "solid_infill_every_layers", "ensure_vertical_shell_thickness",
             "bottom_solid_min_thickness", "top_solid_min_thickness", "solid_infill_below_area", "infill_extruder",
             "solid_infill_extruder", "infill_extrusion_width", "bridge_angle", "fill_pattern",
             "bridge_infill_perimeter_overlap"},
            {posPrepareInfill});
        // Read by the infill combination only.
        add({"infill_every_layers", "automatic_infill_combination", "automatic_infill_combination_max_layer_height"},
            {posBridgeOverInfill});
        // Fill parameters: bridging over infill generates the sparse infill polylines (angle,
        // pattern, anchors, link length) to decide which bridges the infill anchors, and the
        // fills read them again.
        add({"top_fill_pattern", "bottom_fill_pattern", "fill_angle", "infill_anchor", "infill_anchor_max",
             "top_infill_extrusion_width", "bridge_infill_overlap", "merge_top_solid_infills", "narrow_to_athena",
             "narrow_to_athena_threshold", "narrow_to_athena_top_bottom", "solid_fill_pattern"},
            {posBridgeOverInfill, posInfill});
        add({"over_bridge_speed"}, {}, {psGCodeExport}, InvalidationRule::OverBridgeSpeed);
        add({"fill_density"}, {posPrepareInfill}, {}, InvalidationRule::FillDensity);
        // The perimeter - infill overlap is calculated from the solid infill width.
        add({"solid_infill_extrusion_width"}, {posPerimeters, posPrepareInfill});
        add({"fuzzy_skin_painted_perimeters"}, {posPerimeters}, {}, InvalidationRule::FuzzySkinPainted);
        // Every flow can fall back to the generic width and the bridging flow is read by the
        // perimeters, the surface typing, the fill grouping and the support generator.
        add({"external_perimeter_extrusion_width", "perimeter_extruder", "fuzzy_skin", "fuzzy_skin_thickness",
             "fuzzy_skin_point_dist", "overhangs", "bridge_extrusion_width", "bridge_flow_ratio", "extrusion_width",
             "extrusion_width_percent_of_nozzle"},
            {posPerimeters, posSupportMaterial});
        add({"seam_position", "support_material_speed", "support_material_interface_speed", "bridge_speed",
             "external_perimeter_speed", "solid_infill_speed", "top_solid_infill_speed",
             // Seam placement runs inside the export.
             "staggered_inner_seams",
             // Read by the extrusion emitter.
             "first_layer_acceleration_over_raft", "first_layer_speed_over_raft", "first_layer_infill_speed"},
            {}, {psGCodeExport});
        // Read by the export. The perimeter step compares them between the regions of a layer to
        // decide which regions share their walls; Flow ratio also keeps the fill and ironing of
        // regions apart, which the perimeter step's dependents regroup.
        add({"scarf_seam_placement", "scarf_seam_only_on_smooth", "scarf_seam_start_height", "scarf_seam_entire_loop",
             "scarf_seam_length", "scarf_seam_max_segment_length", "scarf_seam_on_inner_perimeters",
             "small_perimeter_diameter", "small_perimeter_speed", "seam_type", "seam_notch_angle", "seam_notch_width",
             "interlock_flow_detection", "print_flow_ratio", "overhang_perimeter_speed",
             "overhang_external_perimeter_speed"},
            {}, {psGCodeExport}, InvalidationRule::WallGrouping);
        // The first-layer ceiling is read per path by the emitter; the wipe tower builds its first
        // layer at the project value.
        add({"first_layer_speed"}, {}, {psWipeTower, psSkirtBrim});
        // The speed caps are applied per path by the emitter; the wipe tower derives its extruder
        // speed limits from the project's flow cap when it is generated.
        add({"auto_speed", "max_print_speed", "max_volumetric_speed"}, {}, {psGCodeExport});
        add({"max_volumetric_flow"}, {}, {psWipeTower, psGCodeExport});
        // The seam gaps clip each loop when its smooth path is generated, from the owning object's
        // config; skirt, brim, support and tower loops take the project value.
        add({"external_seam_gap_distance", "seam_gap_distance"}, {}, {psGCodeExport});
        // The island order is decided per island from the owning object's config; the wipe-into
        // planning of the tool ordering reads each object's value where it iterates the objects.
        add({"infill_first"}, {}, {psWipeTower, psSkirtBrim});
        // The slicing tolerance is applied by the mesh slicer of the owning object; the G-code
        // resolution where each object generates and smooths its paths, the plate brim and the
        // skirt at the project value.
        add({"resolution"}, {posSlice});
        // The first-layer width feeds every flow of the object's first layer, including the
        // external-perimeter flow the elephant-foot compensation applies while slicing; the skirt
        // and brim take the project value.
        add({"first_layer_extrusion_width"}, {posSlice, posPerimeters, posInfill, posSupportMaterial}, {psSkirtBrim});
        // The travel routers decide per travel from the destination object's config at emission;
        // the curled-overhang router also needs the object's curled estimate.
        add({"avoid_crossing_perimeters", "avoid_crossing_perimeters_max_detour",
             "only_retract_when_crossing_perimeters"},
            {}, {psGCodeExport});
        add({"avoid_crossing_curled_overhangs"}, {posEstimateCurledExtrusions});
        add({"gcode_resolution"}, {posPerimeters, posInfill, posSupportMaterial}, {psSkirtBrim});
        // The extrusion emitter picks the acceleration per path from the owning object's config;
        // the skirt and brim take the first object printed on their layer, the wipe tower the
        // project value.
        add({"default_acceleration", "first_layer_acceleration", "perimeter_acceleration",
             "external_perimeter_acceleration", "infill_acceleration", "solid_infill_acceleration",
             "top_solid_infill_acceleration", "bridge_acceleration", "overhang_perimeter_acceleration",
             "overhang_external_perimeter_acceleration"},
            {}, {psGCodeExport});
        add({"wipe_into_infill", "wipe_into_objects", "infill_speed", "perimeter_speed"}, {},
            {psWipeTower, psGCodeExport});
        // Fuzzy skin noise and visibility are applied by the perimeter generator; the
        // interlocking shells are generated there and read again by the surface typing, the
        // fill grouping, the tool ordering and the export, all of which posPerimeters
        // invalidates. Athena bead parameters and the perimeter traversal likewise; the bridge
        // gap flag is read again by the surface typing.
        add({"enable_dynamic_overhang_speeds",
             "overhang_speed_0",
             "overhang_speed_1",
             "overhang_speed_2",
             "overhang_speed_3",
             "external_overhang_speed_0",
             "external_overhang_speed_1",
             "external_overhang_speed_2",
             "external_overhang_speed_3",
             "fuzzy_skin_first_layer",
             "fuzzy_skin_mode",
             "fuzzy_skin_noise_type",
             "fuzzy_skin_octaves",
             "fuzzy_skin_on_top",
             "fuzzy_skin_persistence",
             "fuzzy_skin_point_placement",
             "fuzzy_skin_scale",
             "fuzzy_skin_visibility_detection",
             "top_surface_visibility_detection",
             "interlock_perimeters_enabled",
             "interlock_perimeter_count",
             "interlock_perimeter_overlap",
             "interlock_regular_perimeters",
             "interlock_solid_layers_bottom",
             "interlock_solid_layers_top",
             "interlocking_perimeter_extruder",
             "external_perimeter_overlap",
             "max_perimeter_width",
             "perimeter_compression",
             "perimeter_perimeter_overlap",
             "thin_wall_precision",
             "top_surface_flow_reduction",
             "support_material_bridge_no_gap"},
            {posPerimeters});
        // Read only by Layer::make_ironing() (the speed also by the G-code export, which
        // posIroning invalidates); the ironing step owns its extrusions and re-runs alone.
        add({"ironing", "ironing_type", "ironing_flowrate", "ironing_spacing", "ironing_speed"}, {posIroning});
        return t;
    }();
    return table;
}

} // namespace

std::vector<std::string> object_key_invalidation_keys()
{
    std::vector<std::string> keys;
    for (const auto &[key, row] : object_key_invalidation_table())
        keys.push_back(key);
    return keys;
}

std::optional<ObjectKeyInvalidationRow> object_key_invalidation_row(const std::string &key)
{
    const auto &table = object_key_invalidation_table();
    auto it = table.find(key);
    if (it == table.end())
        return std::nullopt;
    return ObjectKeyInvalidationRow{it->second.object_steps, it->second.print_steps,
                                    it->second.rule != InvalidationRule::None};
}

// The steps a changed key invalidates according to the table; false when the key has no row.
bool PrintObject::table_invalidation_steps_for_key(const ConfigOptionResolver &old_config,
                                                   const ConfigOptionResolver &new_config,
                                                   const t_config_option_key &opt_key,
                                                   std::vector<PrintObjectStep> &steps,
                                                   std::vector<PrintStep> &print_steps) const
{
    const auto &table = object_key_invalidation_table();
    auto it = table.find(opt_key);
    if (it == table.end())
        return false;
    const ObjectKeyInvalidation &row = it->second;
    append(steps, row.object_steps);
    append(print_steps, row.print_steps);
    const auto serpentine_solid_surfaces = [this]()
    {
        if (this->shared_regions() != nullptr)
            for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
                if (this->printing_region(region_id).config().serpentine_enabled &&
                    this->printing_region(region_id).config().serpentine_solid_surfaces)
                    return true;
        return false;
    };
    switch (row.rule)
    {
    case InvalidationRule::None:
        break;
    case InvalidationRule::PerimetersFuzzyPainted:
    case InvalidationRule::FuzzySkinPainted:
        if (this->is_fuzzy_skin_painted())
            steps.emplace_back(posSlice);
        break;
    case InvalidationRule::SupportMaterialSolubleGap:
        if (m_config.support_material_contact_distance == stcgNoGap && !m_config.support_material_bridge_no_gap)
            steps.emplace_back(posSlice);
        break;
    case InvalidationRule::BottomSolidLayers:
        if (m_print->config().spiral_vase)
            steps.emplace_back(posSlice);
        if (serpentine_solid_surfaces())
            steps.emplace_back(posPerimeters);
        break;
    case InvalidationRule::TopSolidLayers:
        if (serpentine_solid_surfaces())
            steps.emplace_back(posPerimeters);
        break;
    case InvalidationRule::OverBridgeSpeed:
    {
        const auto *old_speed = old_config.option<ConfigOptionFloat>(opt_key);
        const auto *new_speed = new_config.option<ConfigOptionFloat>(opt_key);
        if (old_speed == nullptr || new_speed == nullptr || old_speed->value == 0 || new_speed->value == 0)
            steps.emplace_back(posBridgeOverInfill);
        break;
    }
    case InvalidationRule::FillDensity:
    {
        const auto *old_density = old_config.option<ConfigOptionPercent>(opt_key);
        const auto *new_density = new_config.option<ConfigOptionPercent>(opt_key);
        assert(old_density && new_density);
        if (is_approx(old_density->value, 0.) || is_approx(old_density->value, 100.) ||
            is_approx(new_density->value, 0.) || is_approx(new_density->value, 100.))
            steps.emplace_back(posPerimeters);
        break;
    }
    case InvalidationRule::WallGrouping:
        if (this->shared_regions() != nullptr && this->num_printing_regions() > 1)
            steps.emplace_back(posPerimeters);
        break;
    }
    return true;
}

bool PrintObject::invalidate_state_by_config_options(const ConfigOptionResolver &old_config,
                                                     const ConfigOptionResolver &new_config,
                                                     const std::vector<t_config_option_key> &opt_keys)
{
    if (opt_keys.empty())
        return false;

    std::vector<PrintObjectStep> steps;
    std::vector<PrintStep> print_steps;
    bool invalidate_all = false;
    for (const t_config_option_key &opt_key : opt_keys)
        if (!this->table_invalidation_steps_for_key(old_config, new_config, opt_key, steps, print_steps))
            invalidate_all = true;
    sort_remove_duplicates(steps);
    sort_remove_duplicates(print_steps);

    bool invalidated = false;
    if (invalidate_all)
    {
        this->invalidate_all_steps();
        invalidated = true;
    }
    for (PrintStep step : print_steps)
        invalidated |= m_print->invalidate_step(step);
    for (PrintObjectStep step : steps)
        invalidated |= this->invalidate_step(step);
    return invalidated;
}

bool PrintObject::invalidate_step(PrintObjectStep step)
{
    bool invalidated = Inherited::invalidate_step(step);

    // propagate to dependent steps
    // The support generator reads the bridge-typed fill surfaces and the bridging perimeters of
    // the object layers (contact trimming, dont_support_bridges), so it follows the perimeters,
    // the infill preparation and the bridging stage.
    if (step == posPerimeters)
    {
        invalidated |= this->invalidate_steps({posPrepareInfill, posBridgeOverInfill, posInfill, posIroning,
                                               posSupportSpotsSearch, posSupportMaterial, posEstimateCurledExtrusions,
                                               posCalculateOverhangingPerimeters});
        invalidated |= m_print->invalidate_steps({psSkirtBrim});
    }
    else if (step == posPrepareInfill)
    {
        invalidated |= this->invalidate_steps({posBridgeOverInfill, posInfill, posIroning, posSupportSpotsSearch,
                                               posSupportMaterial, posEstimateCurledExtrusions});
        invalidated |= m_print->invalidate_steps({psSkirtBrim});
    }
    else if (step == posBridgeOverInfill)
    {
        // The bridging stages retype internal surfaces only (stInternalBridge, stBridgeAnchor,
        // stInternalSolid, stInternal); the bottom bridges and their angles that the support
        // generator reads come from the external-surface processing, so the supports, the
        // curled estimate and the brim do not follow this step.
        invalidated |= this->invalidate_steps({posInfill, posIroning, posSupportSpotsSearch});
    }
    else if (step == posInfill)
    {
        // The fills read the bridged surfaces without consuming them (the sliver filter in
        // make_fills is idempotent), so no step before posInfill follows it. Of the later steps
        // only the support-spots search and ironing read the fill extrusions: the support
        // generator decides bridging from the fill surfaces, the skirt and brim read the slices
        // and the supports, the curled estimate the unsplit perimeters and the supports.
        invalidated |= this->invalidate_steps({posIroning, posSupportSpotsSearch});
    }
    else if (step == posSlice)
    {
        invalidated |= this->invalidate_steps({posPerimeters, posPrepareInfill, posBridgeOverInfill, posInfill,
                                               posIroning, posSupportSpotsSearch, posSupportMaterial,
                                               posEstimateCurledExtrusions, posCalculateOverhangingPerimeters});
        invalidated |= m_print->invalidate_steps({psSkirtBrim});
        m_slicing_params.valid = false;
        m_seam_visibility_cache = {};
    }
    else if (step == posSupportMaterial)
    {
        invalidated |= m_print->invalidate_steps({
            psSkirtBrim,
        });
        invalidated |= this->invalidate_steps({posEstimateCurledExtrusions});
        m_slicing_params.valid = false;
    }

    // invalidate alerts step always: it depends on everything, including the paint and the
    // support configuration that drive its skip decision and coverage filtering.
    invalidated |= m_print->invalidate_step(psAlertWhenSupportsNeeded);
    // Wipe tower depends on the ordering of extruders, which in turn depends on everything.
    // It also decides about what the wipe_into_infill / wipe_into_object features will do,
    // and that too depends on many of the settings.
    invalidated |= m_print->invalidate_step(psWipeTower);
    // Invalidate G-code export in any case.
    invalidated |= m_print->invalidate_step(psGCodeExport);
    return invalidated;
}

bool PrintObject::invalidate_all_steps()
{
    // First call the "invalidate" functions, which may cancel background processing. Both always run, in this order.
    const bool own_invalidated = Inherited::invalidate_all_steps();
    const bool print_invalidated = m_print->invalidate_all_steps();
    bool result = own_invalidated || print_invalidated;
    // Then reset some of the depending values.
    m_slicing_params.valid = false;
    return result;
}

// Called on main thread with stopped or paused background processing to let PrintObject release data for its milestones that were invalidated or canceled.
void PrintObject::cleanup()
{
    if (this->query_reset_dirty_step_unguarded(posBridgeOverInfill))
        this->clear_fill_structures();
    if (this->query_reset_dirty_step_unguarded(posInfill))
        this->clear_fills();
    // Ironing re-runs on its own when only its keys changed; drop its previous extrusions so the
    // re-run does not append a second set (clear_fills() above already removed them if it ran).
    if (this->query_reset_dirty_step_unguarded(posIroning))
        for (Layer *layer : m_layers)
            layer->clear_ironing();
    if (this->query_reset_dirty_step_unguarded(posSupportMaterial))
        this->clear_support_layers();
}

// This function analyzes slices of a region (SurfaceCollection slices).
// Each region slice (instance of Surface) is analyzed, whether it is supported or whether it is the top surface.
// Initially all slices are of type stInternal.
// Slices are compared against the top / bottom slices and regions and classified to the following groups:
// stTop          - Part of a region, which is not covered by any upper layer. This surface will be filled with a top solid infill.
// stBottomBridge - Part of a region, which is not fully supported, but it hangs in the air, or it hangs losely on a support or a raft.
// stBottom       - Part of a region, which is not supported by the same region, but it is supported either by another region, or by a soluble interface layer.
// stInternal     - Part of a region, which is supported by the same region type.
// If a part of a region is of stBottom and stTop, the stBottom wins.
void PrintObject::detect_surfaces_type()
{
    BOOST_LOG_TRIVIAL(info) << "Detecting solid surfaces..." << log_memory_info();

    // Interface shells: the intersecting parts are treated as self standing objects supporting each other.
    // Each of the objects will have a full number of top / bottom layers, even if these top / bottom layers
    // are completely hidden inside a collective body of intersecting parts.
    // This is useful if one of the parts is to be dissolved, or if it is transparent and the internal shells
    // should be visible.
    bool spiral_vase = this->print()->config().spiral_vase.value;
    bool interface_shells = !spiral_vase && m_config.interface_shells.value;
    size_t num_layers = spiral_vase
                            ? std::min(size_t(this->printing_region(0).config().bottom_solid_layers), m_layers.size())
                            : m_layers.size();

    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id << " in parallel - start";
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
        for (Layer *layer : m_layers)
            layer->m_regions[region_id]->export_region_fill_surfaces_to_svg_debug("1_detect_surfaces_type-initial");
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

        // If interface shells are allowed, the region->surfaces cannot be overwritten as they may be used by other threads.
        // Cache the result of the following parallel_loop.
        std::vector<Surfaces> surfaces_new;
        if (interface_shells)
            surfaces_new.assign(num_layers, Surfaces());

        tbb::parallel_for(
            tbb::blocked_range<size_t>(
                0,
                spiral_vase
                    ?
                    // In spiral vase mode, reserve the last layer for the top surface if more than 1 layer is planned for the vase bottom.
                    ((num_layers > 1) ? num_layers - 1 : num_layers)
                    :
                    // In non-spiral vase mode, go over all layers.
                    m_layers.size()),
            [this, region_id, interface_shells, &surfaces_new](const tbb::blocked_range<size_t> &range)
            {
                PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                // With soluble support (no gap) and bridge_no_gap OFF, the overhang
                // rests on support - no bridge needed.
                SurfaceType surface_type_bottom_other = (this->has_support() &&
                                                         m_config.support_material_contact_distance.value ==
                                                             stcgNoGap &&
                                                         !m_config.support_material_bridge_no_gap)
                                                            ? stBottom
                                                            : stBottomBridge;
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                {
                    m_print->throw_if_canceled();
                    // BOOST_LOG_TRIVIAL(trace) << "Detecting solid surfaces for region " << region_id << " and layer " << layer->print_z;
                    Layer *layer = m_layers[idx_layer];
                    LayerRegion *layerm = layer->m_regions[region_id];
                    // comparison happens against the *full* slices (considering all regions)
                    // unless internal shells are requested
                    Layer *upper_layer = (idx_layer + 1 < this->layer_count()) ? m_layers[idx_layer + 1] : nullptr;
                    Layer *lower_layer = (idx_layer > 0) ? m_layers[idx_layer - 1] : nullptr;
                    // collapse very narrow parts (using the safety offset in the diff is not enough)
                    float offset = layerm->flow(frExternalPerimeter).scaled_width() / 10.f;

                    // find top surfaces (difference between current surfaces
                    // of current layer and upper one)
                    Surfaces top;
                    if (upper_layer)
                    {
                        ExPolygons upper_slices = interface_shells
                                                      ? diff_ex(layerm->slices().surfaces,
                                                                upper_layer->m_regions[region_id]->slices().surfaces,
                                                                ApplySafetyOffset::Yes)
                                                      : diff_ex(layerm->slices().surfaces, upper_layer->lslices,
                                                                ApplySafetyOffset::Yes);
                        surfaces_append(top, opening_ex(upper_slices, offset), stTop);
                    }
                    else
                    {
                        // if no upper layer, all surfaces of this one are solid
                        // we clone surfaces because we're going to clear the slices collection
                        top = layerm->slices().surfaces;
                        for (Surface &surface : top)
                            surface.surface_type = stTop;
                    }

                    // Find bottom surfaces (difference between current surfaces of current layer and lower one).
                    Surfaces bottom;
                    if (lower_layer)
                    {
                        // Any surface lying on the void is a true bottom bridge (an overhang)
                        surfaces_append(bottom,
                                        opening_ex(diff_ex(layerm->slices().surfaces, lower_layer->lslices,
                                                           ApplySafetyOffset::Yes),
                                                   offset),
                                        surface_type_bottom_other);
                        // if user requested internal shells, we need to identify surfaces
                        // lying on other slices not belonging to this region
                        if (interface_shells)
                        {
                            // non-bridging bottom surfaces: any part of this layer lying
                            // on something else, excluding those lying on our own region
                            surfaces_append(bottom,
                                            opening_ex(diff_ex(intersection(layerm->slices().surfaces,
                                                                            lower_layer->lslices), // supported
                                                               lower_layer->m_regions[region_id]->slices().surfaces,
                                                               ApplySafetyOffset::Yes),
                                                       offset),
                                            stBottom);
                        }
                    }
                    else
                    {
                        // if no lower layer, all surfaces of this one are solid
                        // we clone surfaces because we're going to clear the slices collection
                        bottom = layerm->slices().surfaces;
                        for (Surface &surface : bottom)
                            surface.surface_type = stBottom;
                    }

                    // now, if the object contained a thin membrane, we could have overlapping bottom
                    // and top surfaces; let's do an intersection to discover them and consider them
                    // as bottom surfaces (to allow for bridge detection)
                    if (!top.empty() && !bottom.empty())
                    {
                        //                Polygons overlapping = intersection(to_polygons(top), to_polygons(bottom));
                        //                Luminary::debugf "  layer %d contains %d membrane(s)\n", $layerm->layer->id, scalar(@$overlapping)
                        //                    if $Luminary::debug;
                        Polygons top_polygons = to_polygons(std::move(top));
                        top.clear();
                        surfaces_append(top, diff_ex(top_polygons, bottom), stTop);
                    }

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        static int iRun = 0;
                        std::vector<std::pair<Luminary::ExPolygons, SVG::ExPolygonAttributes>>
                            expolygons_with_attributes;
                        expolygons_with_attributes.emplace_back(
                            std::make_pair(union_ex(top), SVG::ExPolygonAttributes("green")));
                        expolygons_with_attributes.emplace_back(
                            std::make_pair(union_ex(bottom), SVG::ExPolygonAttributes("brown")));
                        expolygons_with_attributes.emplace_back(std::make_pair(to_expolygons(layerm->slices().surfaces),
                                                                               SVG::ExPolygonAttributes("black")));
                        SVG::export_expolygons(debug_out_path("1_detect_surfaces_type_%d_region%d-layer_%f.svg", iRun++,
                                                              region_id, layer->print_z)
                                                   .c_str(),
                                               expolygons_with_attributes);
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    // save surfaces to layer
                    Surfaces &surfaces_out = interface_shells ? surfaces_new[idx_layer] : layerm->m_slices.surfaces;
                    Surfaces surfaces_backup;
                    if (!interface_shells)
                    {
                        surfaces_backup = std::move(surfaces_out);
                        surfaces_out.clear();
                    }
                    const Surfaces &surfaces_prev = interface_shells ? layerm->slices().surfaces : surfaces_backup;

                    // find internal surfaces (difference between top/bottom surfaces and others)
                    {
                        Polygons topbottom = to_polygons(top);
                        polygons_append(topbottom, to_polygons(bottom));
                        surfaces_append(surfaces_out, diff_ex(surfaces_prev, topbottom), stInternal);
                    }

                    surfaces_append(surfaces_out, std::move(top));
                    surfaces_append(surfaces_out, std::move(bottom));

                //            Luminary::debugf "  layer %d has %d bottom, %d top and %d internal surfaces\n",
                //                $layerm->layer->id, scalar(@bottom), scalar(@top), scalar(@internal) if $Luminary::debug;

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    layerm->export_region_slices_to_svg_debug("detect_surfaces_type-final");
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                }
            }); // for each layer of a region
        m_print->throw_if_canceled();

        if (interface_shells)
        {
            // Move surfaces_new to layerm->slices.surfaces
            for (size_t idx_layer = 0; idx_layer < num_layers; ++idx_layer)
                m_layers[idx_layer]->m_regions[region_id]->m_slices.set(std::move(surfaces_new[idx_layer]));
        }

        if (spiral_vase)
        {
            if (num_layers > 1)
                // Turn the last bottom layer infill to a top infill, so it will be extruded with a proper pattern.
                m_layers[num_layers - 1]->m_regions[region_id]->m_slices.set_type(stTop);
            for (size_t i = num_layers; i < m_layers.size(); ++i)
                m_layers[i]->m_regions[region_id]->m_slices.set_type(stInternal);
        }

        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id
                                 << " - clipping in parallel - start";
        // Fill in layerm->fill_surfaces by trimming the layerm->slices by the cummulative layerm->fill_surfaces.
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()),
                          [this, region_id](const tbb::blocked_range<size_t> &range)
                          {
                              PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                              for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                              {
                                  m_print->throw_if_canceled();
                                  LayerRegion *layerm = m_layers[idx_layer]->m_regions[region_id];
                                  layerm->slices_to_fill_surfaces_clipped();
                                  // Remove narrow fill surface slivers immediately so
                                  // discover_horizontal_shells() doesn't carve bridge
                                  // anchors around degenerate geometry
                                  layerm->remove_narrow_fill_surfaces();
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                                  layerm->export_region_fill_surfaces_to_svg_debug("1_detect_surfaces_type-final");
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                              } // for each layer of a region
                          });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id
                                 << " - clipping in parallel - end";
    } // for each this->print->region_count

    // Mark the object to have the region slices classified (typed, which also means they are split based on whether they are supported, bridging, top layers etc.)
    m_typed_slices = true;
}

void PrintObject::process_external_surfaces()
{
    BOOST_LOG_TRIVIAL(info) << "Processing external surfaces..." << log_memory_info();

    // Cached surfaces covered by some extrusion, defining regions, over which the from the surfaces one layer higher are allowed to expand.
    std::vector<Polygons> surfaces_covered;
    // Is there any printing region, that has zero infill? If so, then we don't want the expansion to be performed over the complete voids, but only
    // over voids, which are supported by the layer below.
    bool has_voids = false;
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        if (this->printing_region(region_id).config().fill_density == 0)
        {
            has_voids = true;
            break;
        }
    if (has_voids && m_layers.size() > 1)
    {
        // All but stInternal fill surfaces will get expanded and possibly trimmed.
        std::vector<unsigned char> layer_expansions_and_voids(m_layers.size(), false);
        for (size_t layer_idx = 1; layer_idx < m_layers.size(); ++layer_idx)
        {
            const Layer *layer = m_layers[layer_idx];
            bool expansions = false;
            bool voids = false;
            for (const LayerRegion *layerm : layer->regions())
            {
                for (const Surface &surface : layerm->fill_surfaces())
                {
                    if (surface.surface_type == stInternal)
                        voids = true;
                    else
                        expansions = true;
                    if (voids && expansions)
                    {
                        layer_expansions_and_voids[layer_idx] = true;
                        goto end;
                    }
                }
            }
        end:;
        }
        BOOST_LOG_TRIVIAL(debug) << "Collecting surfaces covered with extrusions in parallel - start";
        surfaces_covered.resize(m_layers.size() - 1, Polygons());
        auto unsupported_width = -float(scale_(0.3 * EXTERNAL_INFILL_MARGIN));
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size() - 1),
                          [this, &surfaces_covered, &layer_expansions_and_voids,
                           unsupported_width](const tbb::blocked_range<size_t> &range)
                          {
                              PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                              for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                                  if (layer_expansions_and_voids[layer_idx + 1])
                                  {
                                      // Layer above is partially filled with solid infill (top, bottom, bridging...),
                                      // while some sparse inill regions are empty (0% infill).
                                      m_print->throw_if_canceled();
                                      Polygons voids;
                                      for (const LayerRegion *layerm : m_layers[layer_idx]->regions())
                                      {
                                          if (layerm->region().config().fill_density.value == 0.)
                                              for (const Surface &surface : layerm->fill_surfaces())
                                                  // Shrink the holes, let the layer above expand slightly inside the unsupported areas.
                                                  polygons_append(voids, offset(surface.expolygon, unsupported_width));
                                      }
                                      surfaces_covered[layer_idx] = diff(m_layers[layer_idx]->lslices, voids);
                                  }
                          });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Collecting surfaces covered with extrusions in parallel - end";
    }

    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        BOOST_LOG_TRIVIAL(debug) << "Processing external surfaces for region " << region_id << " in parallel - start";
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()),
                          [this, &surfaces_covered, region_id](const tbb::blocked_range<size_t> &range)
                          {
                              PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                              for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx)
                              {
                                  m_print->throw_if_canceled();
                                  // BOOST_LOG_TRIVIAL(trace) << "Processing external surface, layer" << m_layers[layer_idx]->print_z;
                                  m_layers[layer_idx]
                                      ->get_region(int(region_id))
                                      ->process_external_surfaces(
                                          // lower layer
                                          (layer_idx == 0) ? nullptr : m_layers[layer_idx - 1],
                                          // lower layer polygons with density > 0%
                                          (layer_idx == 0 || surfaces_covered.empty() ||
                                           surfaces_covered[layer_idx - 1].empty())
                                              ? nullptr
                                              : &surfaces_covered[layer_idx - 1]);
                              }
                          });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Processing external surfaces for region " << region_id << " in parallel - end";
    }

    if (this->has_raft() && !m_layers.empty())
    {
        // Adjust bridge direction of 1st object layer over raft to be perpendicular to the raft contact layer direction.
        Layer &layer = *m_layers.front();
        assert(layer.id() > 0);
        for (LayerRegion *layerm : layer.regions())
            for (Surface &fill : layerm->m_fill_surfaces)
                fill.bridge_angle = -1;
    }
} // void PrintObject::process_external_surfaces()

namespace
{

// A layer's islands, sorted by the number of pieces their walls were generated in
struct IslandsByWallPieces
{
    // The islands whose walls were generated in two or more pieces
    ExPolygons apart;
    // The other islands, collected only when asked for
    ExPolygons skipped;
    // How many islands have their walls in one piece
    size_t together = 0;
    // How many slices filed no island (no wall and no fill)
    size_t none = 0;
};

IslandsByWallPieces islands_by_wall_pieces(const Layer &layer, bool collect_skipped)
{
    IslandsByWallPieces out;
    for (size_t i = 0; i < layer.lslices.size(); ++i)
    {
        // lslices_ex is built from lslices one for one; a slice without an entry counts as one that filed no island
        const size_t pieces = i < layer.lslices_ex.size() ? layer.lslices_ex[i].islands.size() : 0;
        if (pieces >= 2)
        {
            out.apart.push_back(layer.lslices[i]);
            continue;
        }
        if (pieces == 1)
            ++out.together;
        else
            ++out.none;
        if (collect_skipped)
            out.skipped.push_back(layer.lslices[i]);
    }
    return out;
}

// The polygons' areas summed as if each were an outline, so a hole adds to the total instead of subtracting
double absolute_area_total(const Polygons &polygons)
{
    double total = 0.;
    for (const Polygon &p : polygons)
        total += std::abs(p.area());
    return total;
}

} // namespace

// A region's ring is the part of its internal areas that the holes do not cover. The holes are where the layer may
// stay sparse, so the ring is made solid as part of the vertical shell. Returns whether the ring is added to the shell;
// ring receives it when it is. Where the internal polygons and the holes are the same area, Clipper2's rounding can
// leave them 1 nm apart and the ring as slivers along their edges. So where their summed areas agree within 0.01%, a
// hole adding to its total as an outline does, the ring is measured as the region's area less the part of it the holes
// cover, and it is left out when that is under small_limit, the area under which the small-piece filter drops a piece
// as very small. Equal totals alone do not make an empty ring: a ring at the outline can cancel one at a hole, and
// holes over another region can make up for the part of this region they miss. ring_area receives the measured area,
// or -1 where the totals differ and the ring is not measured. Areas are in scaled units squared. External linkage so
// the unit tests can call it.
bool vertical_shell_ring(const Polygons &internal, const Polygons &holes, double small_limit, Polygons &ring,
                         double &ring_area)
{
    ring.clear();
    ring_area = -1.;
    const double internal_total = absolute_area_total(internal);
    const double holes_total = absolute_area_total(holes);
    if (holes_total != 0 && std::abs(internal_total - holes_total) <= internal_total * 0.0001)
    {
        // The intersection lies inside the region, so an area below zero is rounding
        ring_area = std::max(0., area(internal) - area(intersection(internal, holes)));
        if (ring_area < small_limit)
            return false;
    }
    ring = diff(internal, holes);
    return true;
}

void PrintObject::discover_vertical_shells()
{
    BOOST_LOG_TRIVIAL(info) << "Discovering vertical shells..." << log_memory_info();

    struct DiscoverVerticalShellsCacheEntry
    {
        // Collected polygons, offsetted
        Polygons top_surfaces;
        Polygons bottom_surfaces;
        Polygons holes;
    };
    bool spiral_vase = this->print()->config().spiral_vase.value;
    size_t num_layers = spiral_vase
                            ? std::min(size_t(this->printing_region(0).config().bottom_solid_layers), m_layers.size())
                            : m_layers.size();
    std::vector<DiscoverVerticalShellsCacheEntry> cache_top_botom_regions(num_layers,
                                                                          DiscoverVerticalShellsCacheEntry());
    bool top_bottom_surfaces_all_regions = this->num_printing_regions() > 1 && !m_config.interface_shells.value;
    //    static constexpr const float top_bottom_expansion_coeff = 1.05f;
    // Just a tiny fraction of an infill extrusion width to merge neighbor regions reliably.
    static constexpr const float top_bottom_expansion_coeff = 0.05f;
    if (top_bottom_surfaces_all_regions)
    {
        // This is a multi-material print and interface_shells are disabled, meaning that the vertical shell thickness
        // is calculated over all materials.
        // Is the "ensure vertical wall thickness" applicable to any region?
        bool has_extra_layers = false;
        for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        {
            const PrintRegionConfig &config = this->printing_region(region_id).config();
            if (config.ensure_vertical_shell_thickness.value == EnsureVerticalShellThickness::Enabled ||
                config.ensure_vertical_shell_thickness.value == EnsureVerticalShellThickness::Partial)
            {
                has_extra_layers = true;
                break;
            }
        }

        if (!has_extra_layers)
        {
            // The "ensure vertical wall thickness" feature is not applicable to any of the regions. Quit.
            return;
        }

        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells in parallel - start : cache top / bottom";
        size_t grain_size = std::max(num_layers / 16, size_t(1));
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, num_layers, grain_size),
            [this, &cache_top_botom_regions](const tbb::blocked_range<size_t> &range)
            {
                PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                const std::initializer_list<SurfaceType> surfaces_bottom{stBottom, stBottomBridge};
                const size_t num_regions = this->num_printing_regions();
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                {
                    m_print->throw_if_canceled();
                    const Layer &layer = *m_layers[idx_layer];
                    DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[idx_layer];
                    // Simulate single set of perimeters over all merged regions.
                    float perimeter_offset = 0.f;
                    float perimeter_min_spacing = FLT_MAX;
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    static size_t debug_idx = 0;
                    ++debug_idx;
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                    for (size_t region_id = 0; region_id < num_regions; ++region_id)
                    {
                        LayerRegion &layerm = *layer.m_regions[region_id];
                        float top_bottom_expansion = float(layerm.flow(frSolidInfill).scaled_spacing()) *
                                                     top_bottom_expansion_coeff;
                        // Top surfaces.
                        append(cache.top_surfaces, offset(layerm.slices().filter_by_type(stTop), top_bottom_expansion));
                        //                        append(cache.top_surfaces, offset(layerm.fill_surfaces().filter_by_type(stTop), top_bottom_expansion));
                        // Bottom surfaces.
                        append(cache.bottom_surfaces,
                               offset(layerm.slices().filter_by_types(surfaces_bottom), top_bottom_expansion));
                        //                        append(cache.bottom_surfaces, offset(layerm.fill_surfaces().filter_by_types(surfaces_bottom), top_bottom_expansion));
                        // Calculate the maximum perimeter offset as if the slice was extruded with a single extruder only.
                        // First find the maxium number of perimeters per region slice.
                        unsigned int perimeters = 0;
                        for (const Surface &s : layerm.slices())
                            perimeters = std::max<unsigned int>(perimeters, s.extra_perimeters);
                        perimeters += layerm.region().config().perimeters.value;
                        // Then calculate the infill offset.
                        if (perimeters > 0)
                        {
                            Flow extflow = layerm.flow(frExternalPerimeter);
                            Flow flow = layerm.flow(frPerimeter);
                            perimeter_offset = std::max(perimeter_offset,
                                                        0.5f * float(extflow.scaled_width() +
                                                                     extflow.scaled_spacing()) +
                                                            (float(perimeters) - 1.f) * flow.scaled_spacing());
                            perimeter_min_spacing = std::min(perimeter_min_spacing,
                                                             float(std::min(extflow.scaled_spacing(),
                                                                            flow.scaled_spacing())));
                        }
                        polygons_append(cache.holes, to_polygons(layerm.fill_expolygons()));
                    }
                    // Save some computing time by reducing the number of polygons.
                    cache.top_surfaces = union_(cache.top_surfaces);
                    cache.bottom_surfaces = union_(cache.bottom_surfaces);
                    // An island whose walls were generated in two or more pieces has walls along the lines where the
                    // pieces meet. They are not infill, so its real fill areas have a gap along each such line, and
                    // its infill is simulated as if one set of walls had been generated over all its regions. An
                    // island whose walls are one piece keeps its real fill areas, as on an object with one region.
                    const bool fill_debug = debug_enabled(DBG_FILL);
                    const IslandsByWallPieces islands = islands_by_wall_pieces(layer, fill_debug);
                    DBG_COUNT_ADD("VSHELL_SIM_APART", islands.apart.size());
                    DBG_COUNT_ADD("VSHELL_SIM_SKIPPED", islands.together + islands.none);
                    dbg_log(DBG_FILL, layer.print_z, "FILL",
                            "VSHELL_SIM layer=%zu islands=%zu apart=%zu together=%zu none=%zu", layer.id(),
                            layer.lslices.size(), islands.apart.size(), islands.together, islands.none);
                    if (perimeter_offset > 0.)
                    {
                        const float expansion = 0.3f * perimeter_min_spacing;
                        if (fill_debug && !islands.skipped.empty())
                        {
                            // The infill the skipped islands would have been given beyond their real fill areas, which
                            // cache.holes holds alone at this point
                            const double withheld = area(diff(offset2(islands.skipped, expansion,
                                                                      -perimeter_offset - expansion),
                                                              cache.holes)) *
                                                    SCALING_FACTOR * SCALING_FACTOR;
                            // Shown only when it is above zero at four decimals
                            if (withheld >= 0.00005)
                                dbg_log(DBG_FILL, layer.print_z, "FILL", "VSHELL_SIM_WITHHELD layer=%zu area=%.4fmm2",
                                        layer.id(), withheld);
                        }
                        // The islands are forced to merge by expanding them first.
                        if (!islands.apart.empty())
                            polygons_append(cache.holes,
                                            offset2(islands.apart, expansion, -perimeter_offset - expansion));
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                        {
                            Luminary::SVG svg(debug_out_path("discover_vertical_shells-extra-holes-%d.svg", debug_idx),
                                              get_extents(layer.lslices));
                            svg.draw(layer.lslices, "blue");
                            svg.draw(union_ex(cache.holes), "red");
                            svg.draw_outline(union_ex(cache.holes), "black", "blue", scale_(0.05));
                            svg.Close();
                        }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                    }
                    cache.holes = union_(cache.holes);
                }
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells in parallel - end : cache top / bottom";
    }

    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        const PrintRegion &region = this->printing_region(region_id);
        if (region.config().ensure_vertical_shell_thickness.value != EnsureVerticalShellThickness::Enabled &&
            region.config().ensure_vertical_shell_thickness.value != EnsureVerticalShellThickness::Partial)
        {
            // This region will be handled by discover_horizontal_shells().
            continue;
        }

        size_t grain_size = std::max(num_layers / 16, size_t(1));

        if (!top_bottom_surfaces_all_regions)
        {
            // This is either a single material print, or a multi-material print and interface_shells are enabled, meaning that the vertical shell thickness
            // is calculated over a single material.
            BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id
                                     << " in parallel - start : cache top / bottom";
            tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers, grain_size),
                              [this, region_id, &cache_top_botom_regions](const tbb::blocked_range<size_t> &range)
                              {
                                  PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                                  const std::initializer_list<SurfaceType> surfaces_bottom{stBottom, stBottomBridge};
                                  for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                                  {
                                      m_print->throw_if_canceled();
                                      Layer &layer = *m_layers[idx_layer];
                                      LayerRegion &layerm = *layer.m_regions[region_id];
                                      float top_bottom_expansion = float(layerm.flow(frSolidInfill).scaled_spacing()) *
                                                                   top_bottom_expansion_coeff;
                                      // Top surfaces.
                                      auto &cache = cache_top_botom_regions[idx_layer];
                                      cache.top_surfaces = offset(layerm.slices().filter_by_type(stTop),
                                                                  top_bottom_expansion);
                                      //                        append(cache.top_surfaces, offset(layerm.fill_surfaces().filter_by_type(stTop), top_bottom_expansion));
                                      // Bottom surfaces.
                                      cache.bottom_surfaces = offset(layerm.slices().filter_by_types(surfaces_bottom),
                                                                     top_bottom_expansion);
                                      //                        append(cache.bottom_surfaces, offset(layerm.fill_surfaces().filter_by_types(surfaces_bottom), top_bottom_expansion));
                                      // Holes over all regions. Only collect them once, they are valid for all region_id iterations.
                                      if (cache.holes.empty())
                                      {
                                          for (size_t region_id = 0; region_id < layer.regions().size(); ++region_id)
                                              polygons_append(cache.holes,
                                                              to_polygons(
                                                                  layer.regions()[region_id]->fill_expolygons()));
                                      }
                                  }
                              });
            m_print->throw_if_canceled();
            BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id
                                     << " in parallel - end : cache top / bottom";
        }

        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id
                                 << " in parallel - start : ensure vertical wall thickness";
        grain_size = 1;
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, num_layers, grain_size),
            [this, region_id, &cache_top_botom_regions](const tbb::blocked_range<size_t> &range)
            {
                PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                // printf("discover_vertical_shells from %d to %d\n", range.begin(), range.end());
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                {
                    m_print->throw_if_canceled();
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    static size_t debug_idx = 0;
                    ++debug_idx;
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    Layer *layer = m_layers[idx_layer];
                    LayerRegion *layerm = layer->m_regions[region_id];
                    const PrintRegionConfig &region_config = layerm->region().config();

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-initial");
                    layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-initial");
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    Flow solid_infill_flow = layerm->flow(frSolidInfill);
                    coord_t infill_line_spacing = solid_infill_flow.scaled_spacing();
                    // Find a union of perimeters below / above this surface to guarantee a minimum shell thickness.
                    Polygons shell;
                    Polygons holes;
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    ExPolygons shell_ex;
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                    float min_perimeter_infill_spacing = float(infill_line_spacing) * 1.05f;
                    polygons_append(holes, cache_top_botom_regions[idx_layer].holes);
                    auto combine_holes = [&holes](const Polygons &holes2)
                    {
                        if (holes.empty() || holes2.empty())
                            holes.clear();
                        else
                            holes = intersection(holes, holes2);
                    };
                    auto combine_shells = [&shell](const Polygons &shells2)
                    {
                        if (shell.empty())
                            shell = std::move(shells2);
                        else if (!shells2.empty())
                        {
                            polygons_append(shell, shells2);
                            // Running the union_ using the Clipper library piece by piece is cheaper
                            // than running the union_ all at once.
                            shell = union_(shell);
                        }
                    };
                    static constexpr const bool one_more_layer_below_top_bottom_surfaces = false;
                    if (int n_top_layers = region_config.top_solid_layers.value; n_top_layers > 0)
                    {
                        // Gather top regions projected to this layer.
                        coordf_t print_z = layer->print_z;
                        int i = int(idx_layer) + 1;
                        int itop = int(idx_layer) + n_top_layers;
                        bool at_least_one_top_projected = false;
                        for (; i < int(cache_top_botom_regions.size()) &&
                               (i < itop ||
                                m_layers[i]->print_z - print_z < region_config.top_solid_min_thickness - EPSILON);
                             ++i)
                        {
                            at_least_one_top_projected = true;
                            const DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[i];
                            if (region_config.ensure_vertical_shell_thickness.value !=
                                EnsureVerticalShellThickness::Partial)
                            {
                                combine_holes(cache.holes);
                            }

                            combine_shells(cache.top_surfaces);
                        }
                        if (!at_least_one_top_projected && i < int(cache_top_botom_regions.size()))
                        {
                            // Lets consider this a special case - with only 1 top solid and minimal shell thickness settings, the
                            // boundaries of solid layers are not anchored over/under perimeters, so lets fix it by adding at least one
                            // perimeter width of area
                            Polygons anchor_area =
                                intersection(expand(cache_top_botom_regions[idx_layer].top_surfaces,
                                                    layerm->flow(frExternalPerimeter).scaled_spacing()),
                                             to_polygons(m_layers[i]->lslices));
                            combine_shells(anchor_area);
                        }

                        if (one_more_layer_below_top_bottom_surfaces)
                            if (i < int(cache_top_botom_regions.size()) &&
                                (i <= itop ||
                                 m_layers[i]->bottom_z() - print_z < region_config.top_solid_min_thickness - EPSILON))
                                combine_holes(cache_top_botom_regions[i].holes);
                    }
                    if (int n_bottom_layers = region_config.bottom_solid_layers.value; n_bottom_layers > 0)
                    {
                        // Gather bottom regions projected to this layer.
                        coordf_t bottom_z = layer->bottom_z();
                        int i = int(idx_layer) - 1;
                        int ibottom = int(idx_layer) - n_bottom_layers;
                        bool at_least_one_bottom_projected = false;
                        for (; i >= 0 && (i > ibottom || bottom_z - m_layers[i]->bottom_z() <
                                                             region_config.bottom_solid_min_thickness - EPSILON);
                             --i)
                        {
                            at_least_one_bottom_projected = true;
                            const DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[i];
                            if (region_config.ensure_vertical_shell_thickness.value !=
                                EnsureVerticalShellThickness::Partial)
                            {
                                combine_holes(cache.holes);
                            }

                            combine_shells(cache.bottom_surfaces);
                        }

                        if (!at_least_one_bottom_projected && i >= 0)
                        {
                            Polygons anchor_area =
                                intersection(expand(cache_top_botom_regions[idx_layer].bottom_surfaces,
                                                    layerm->flow(frExternalPerimeter).scaled_spacing()),
                                             to_polygons(m_layers[i]->lslices));
                            combine_shells(anchor_area);
                        }

                        if (one_more_layer_below_top_bottom_surfaces)
                            if (i >= 0 && (i > ibottom || bottom_z - m_layers[i]->print_z <
                                                              region_config.bottom_solid_min_thickness - EPSILON))
                                combine_holes(cache_top_botom_regions[i].holes);
                    }
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-perimeters-before-union-%d.svg",
                                                         debug_idx),
                                          get_extents(shell));
                        svg.draw(shell);
                        svg.draw_outline(shell, "black", scale_(0.05));
                        svg.Close();
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    shell_ex = union_safety_offset_ex(shell);
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                //if (shell.empty())
                //    continue;

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-perimeters-after-union-%d.svg",
                                                         debug_idx),
                                          get_extents(shell));
                        svg.draw(shell_ex);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-internal-wshell-%d.svg", debug_idx),
                                          get_extents(shell));
                        svg.draw(layerm->fill_surfaces().filter_by_type(stInternal), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces().filter_by_type(stInternal), "black", "blue",
                                         scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-internalvoid-wshell-%d.svg",
                                                         debug_idx),
                                          get_extents(shell));
                        svg.draw(layerm->fill_surfaces().filter_by_type(stInternalVoid), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces().filter_by_type(stInternalVoid), "black", "blue",
                                         scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-internalsolid-wshell-%d.svg",
                                                         debug_idx),
                                          get_extents(shell));
                        svg.draw(layerm->fill_surfaces().filter_by_type(stInternalSolid), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces().filter_by_type(stInternalSolid), "black", "blue",
                                         scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    // Trim the shells region by the internal & internal void surfaces.
                    const Polygons polygonsInternal = to_polygons(
                        layerm->fill_surfaces().filter_by_types({stInternal, stInternalVoid, stInternalSolid}));
                    shell = intersection(shell, polygonsInternal, ApplySafetyOffset::Yes);
                    // diff(polygonsInternal, holes) generates vertical shell rings that fill the perimeter-to-sparse gap.
                    // When interlocking perimeters are enabled, they fill this same gap with overlapping concentric shells.
                    // Both cannot coexist - vertical shell rings break the interlocking pattern with stray solid infill beads.
                    // Skip generating vertical rings when interlocking is enabled. Solid support from projected stTop/stBottom
                    // surfaces (added at line 1820) is still preserved.
                    // EXCEPTION: Don't skip if this layer has bridges - bridges need solid areas for anchoring!
                    const bool layer_has_bridges =
                        !layerm->fill_surfaces().filter_by_types({stBottomBridge, stInternalBridge}).empty();
                    if (!region_config.interlock_perimeters_enabled || layerm->num_interlocking_shells() == 0 ||
                        layer_has_bridges)
                    {
                        // The small-piece filter's limit for a very small piece, as the filter below works it out
                        const double small_limit = min_perimeter_infill_spacing * scaled(1.5);
                        Polygons ring;
                        double ring_area = -1.;
                        const bool ring_added = vertical_shell_ring(polygonsInternal, holes, small_limit, ring,
                                                                    ring_area);
                        // The ring is measured only where the two totals agree, and counted there whether it is kept
                        // or left out
                        if (ring_area >= 0.)
                        {
                            if (ring_added)
                                DBG_COUNT("VSHELL_RING_KEPT");
                            else
                                DBG_COUNT("VSHELL_RING_SKIPPED");
                            if (debug_enabled(DBG_FILL) && z_window_ok(layer->print_z))
                            {
                                const double internal_mm2 = absolute_area_total(polygonsInternal) * SCALING_FACTOR *
                                                            SCALING_FACTOR;
                                const double holes_mm2 = absolute_area_total(holes) * SCALING_FACTOR * SCALING_FACTOR;
                                const double ring_mm2 = ring_area * SCALING_FACTOR * SCALING_FACTOR;
                                const double limit_mm2 = small_limit * SCALING_FACTOR * SCALING_FACTOR;
                                if (ring_added)
                                    dbg_log(DBG_FILL, layer->print_z, "FILL",
                                            "VSHELL_RING_KEPT layer=%zu region=%zu internal=%.4fmm2 holes=%.4fmm2 "
                                            "ring=%.4fmm2 limit=%.4fmm2",
                                            layer->id(), region_id, internal_mm2, holes_mm2, ring_mm2, limit_mm2);
                                else
                                    dbg_log(DBG_FILL, layer->print_z, "FILL",
                                            "VSHELL_RING_SKIPPED layer=%zu region=%zu internal=%.4fmm2 holes=%.4fmm2 "
                                            "ring=%.4fmm2 limit=%.4fmm2",
                                            layer->id(), region_id, internal_mm2, holes_mm2, ring_mm2, limit_mm2);
                            }
                        }
                        if (ring_added)
                            polygons_append(shell, std::move(ring));
                    }
                    if (shell.empty())
                        continue;

                    // Append the internal solids, so they will be merged with the new ones.
                    // ALWAYS append existing stInternalSolid surfaces to maintain the proper top/bottom solid layer structure.
                    // The 6-layer top solid structure (bridge + 5 solid + 1 top) requires these surfaces to propagate correctly.
                    // Previously this was skipped when interlocking was enabled to prevent a "feedback loop", but that broke
                    // the top solid layer detection, causing top surfaces to appear one layer too late.
                    const Polygons entry_solid = to_polygons(layerm->fill_surfaces().filter_by_type(stInternalSolid));
                    polygons_append(shell, entry_solid);

                // These regions will be filled by a rectilinear full infill. Currently this type of infill
                // only fills regions, which fit at least a single line. To avoid gaps in the sparse infill,
                // make sure that this region does not contain parts narrower than the infill spacing width.
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    Polygons shell_before = shell;
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
                    ExPolygons regularized_shell;
                    {
                        // Open to remove (filter out) regions narrower than a bit less than an infill extrusion line width.
                        // Such narrow regions are difficult to fill in with a gap fill algorithm (or Arachne), however they are most likely
                        // not needed for print stability / quality.
                        const float narrow_ensure_vertical_wall_thickness_region_radius = 0.5f * 0.65f *
                                                                                          min_perimeter_infill_spacing;
                        // Then close gaps narrower than 1.2 * line width, such gaps are difficult to fill in with sparse infill,
                        // thus they will be merged into the solid infill.
                        const float narrow_sparse_infill_region_radius = 0.5f * 1.2f * min_perimeter_infill_spacing;
                        // Finally expand the infill a bit to remove tiny gaps between solid infill and the other regions.
                        const float tiny_overlap_radius = 0.2f * min_perimeter_infill_spacing;
                        regularized_shell = shrink_ex(
                            offset2_ex(
                                union_ex(shell),
                                // Open to remove (filter out) regions narrower than an infill extrusion line width.
                                -narrow_ensure_vertical_wall_thickness_region_radius,
                                // Then close gaps narrower than 1.2 * line width, such gaps are difficult to fill in with sparse infill.
                                narrow_ensure_vertical_wall_thickness_region_radius +
                                    narrow_sparse_infill_region_radius,
                                JoinType::Square),
                            // Finally expand the infill a bit to remove tiny gaps between solid infill and the other regions.
                            narrow_sparse_infill_region_radius - tiny_overlap_radius, JoinType::Square);
                        // Nothing left to filter: skip the volume construction below.
                        if (regularized_shell.empty())
                            continue;

                        Polygons object_volume;
                        Polygons internal_volume;
                        {
                            Polygons shrinked_bottom_slice = idx_layer > 0
                                                                 ? to_polygons(m_layers[idx_layer - 1]->lslices)
                                                                 : Polygons{};
                            Polygons shrinked_upper_slice = (idx_layer + 1) < m_layers.size()
                                                                ? to_polygons(m_layers[idx_layer + 1]->lslices)
                                                                : Polygons{};
                            object_volume = intersection(shrinked_bottom_slice, shrinked_upper_slice);
                            internal_volume = closing(polygonsInternal, float(SCALED_EPSILON));
                        }

                        // The regularization operation may cause scattered tiny drops on the smooth parts of the model, filter them out
                        // If the region checks both following conditions, it is removed:
                        //   1. the area is very small,
                        //      OR the area is quite small and it is fully wrapped in model (not visible)
                        //      the in-model condition is there due to small sloping surfaces, e.g. top of the hull of the benchy
                        //   2. the area does not fully cover an internal polygon
                        //         This is there mainly for a very thin parts, where the solid layers would be missing if the part area is quite small
                        regularized_shell.erase(
                            std::remove_if(
                                regularized_shell.begin(), regularized_shell.end(),
                                [&internal_volume, &min_perimeter_infill_spacing, &object_volume, layer,
                                 region_id](const ExPolygon &p)
                                {
                                    const bool very_small = p.area() < min_perimeter_infill_spacing * scaled(1.5);
                                    if (!very_small && !(p.area() < min_perimeter_infill_spacing * scaled(8.0) &&
                                                         diff(to_polygons(p), object_volume).empty()))
                                        return false;
                                    // Condition 2 counts the internal polygons left once the piece is taken
                                    // away: fewer than before means the piece covered one of them whole.
                                    const size_t polys_left = diff(internal_volume,
                                                                   expand(to_polygons(p), min_perimeter_infill_spacing))
                                                                  .size();
                                    if (polys_left < internal_volume.size())
                                        return false;
                                    DBG_COUNT("VSHELL_PIECE_DROPPED");
                                    if (debug_enabled(DBG_FILL) && z_window_ok(layer->print_z))
                                    {
                                        const double limit = very_small ? min_perimeter_infill_spacing * scaled(1.5)
                                                                        : min_perimeter_infill_spacing * scaled(8.0);
                                        const BoundingBox bb = get_extents(p);
                                        dbg_log(DBG_FILL, layer->print_z, "FILL",
                                                "VSHELL_PIECE_DROPPED layer=%zu region=%zu clause=%s area=%.4fmm2 "
                                                "limit=%.4fmm2 holes=%zu internal_polys=%zu left_polys=%zu "
                                                "bbox=(%.2f,%.2f)-(%.2f,%.2f)",
                                                layer->id(), region_id, very_small ? "small" : "wrapped",
                                                p.area() * SCALING_FACTOR * SCALING_FACTOR,
                                                limit * SCALING_FACTOR * SCALING_FACTOR, p.holes.size(),
                                                internal_volume.size(), polys_left, unscaled<double>(bb.min.x()),
                                                unscaled<double>(bb.min.y()), unscaled<double>(bb.max.x()),
                                                unscaled<double>(bb.max.y()));
                                    }
                                    return true;
                                }),
                            regularized_shell.end());
                    }
                    if (regularized_shell.empty())
                        continue;

                    ExPolygons new_internal_solid = intersection_ex(polygonsInternal, regularized_shell);
#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        Luminary::SVG svg(debug_out_path("discover_vertical_shells-regularized-%d.svg", debug_idx),
                                          get_extents(shell_before));
                        // Source shell.
                        svg.draw(union_safety_offset_ex(shell_before));
                        // Shell trimmed to the internal surfaces.
                        svg.draw_outline(union_safety_offset_ex(shell), "black", "blue", scale_(0.05));
                        // Regularized infill region.
                        svg.draw_outline(new_internal_solid, "red", "magenta", scale_(0.05));
                        svg.Close();
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    // Trim the internal & internalvoid by the shell.
                    Luminary::ExPolygons new_internal = diff_ex(layerm->fill_surfaces().filter_by_type(stInternal),
                                                                regularized_shell);
                    Luminary::ExPolygons new_internal_void =
                        diff_ex(layerm->fill_surfaces().filter_by_type(stInternalVoid), regularized_shell);

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
                    {
                        SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal-%d.svg",
                                                              debug_idx),
                                               get_extents(shell), new_internal, "black", "blue", scale_(0.05));
                        SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal_void-%d.svg",
                                                              debug_idx),
                                               get_extents(shell), new_internal_void, "black", "blue", scale_(0.05));
                        SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal_solid-%d.svg",
                                                              debug_idx),
                                               get_extents(shell), new_internal_solid, "black", "blue", scale_(0.05));
                    }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */

                    // The internal solid the region held on entry that is not solid on exit: the opening or the
                    // small-piece filter took it out of the shell, and the sparse and void surfaces, cut from the
                    // region's old ones, do not take it in, so it is left with no fill at all
                    if (!entry_solid.empty())
                    {
                        const Polygons removed = diff(entry_solid, new_internal_solid);
                        const double removed_mm2 = area(removed) * SCALING_FACTOR * SCALING_FACTOR;
                        // Counted and shown only when it is above zero at four decimals
                        if (removed_mm2 >= 0.00005)
                        {
                            DBG_COUNT("VSHELL_SOLID_REMOVED");
                            if (debug_enabled(DBG_FILL) && z_window_ok(layer->print_z))
                            {
                                const BoundingBox bb = get_extents(removed);
                                dbg_log(DBG_FILL, layer->print_z, "FILL",
                                        "VSHELL_SOLID_REMOVED layer=%zu region=%zu area=%.4fmm2 "
                                        "bbox=(%.2f,%.2f)-(%.2f,%.2f)",
                                        layer->id(), region_id, removed_mm2, unscaled<double>(bb.min.x()),
                                        unscaled<double>(bb.min.y()), unscaled<double>(bb.max.x()),
                                        unscaled<double>(bb.max.y()));
                            }
                        }
                    }

                    // Assign resulting internal surfaces to layer.
                    // stInternalBridge surfaces are created by process_external_surfaces() and discover_horizontal_shells()
                    // before discover_vertical_shells() runs. They represent bridge spans that need to be preserved.
                    // Without this, bridge infill is deleted and Fill.cpp receives empty stInternalBridge surfaces.
                    layerm->m_fill_surfaces.keep_types({stTop, stBottom, stBottomBridge, stInternalBridge});
                    layerm->m_fill_surfaces.append(new_internal, stInternal);
                    layerm->m_fill_surfaces.append(new_internal_void, stInternalVoid);
                    layerm->m_fill_surfaces.append(new_internal_solid, stInternalSolid);
                } // for each layer
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id << " in parallel - end";

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
        for (size_t idx_layer = 0; idx_layer < m_layers.size(); ++idx_layer)
        {
            LayerRegion *layerm = m_layers[idx_layer]->get_region(region_id);
            layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-final");
            layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-final");
        }
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
    } // for each region
} // void PrintObject::discover_vertical_shells()

// #define DEBUG_BRIDGE_OVER_INFILL
#ifdef DEBUG_BRIDGE_OVER_INFILL
template<typename T>
void debug_draw(std::string name, const T &a, const T &b, const T &c, const T &d)
{
    std::vector<std::string> colors = {"red", "green", "blue", "orange"};
    BoundingBox bbox = get_extents(a);
    bbox.merge(get_extents(b));
    bbox.merge(get_extents(c));
    bbox.merge(get_extents(d));
    bbox.offset(scale_(1.));
    ::Luminary::SVG svg(debug_out_path(name.c_str()).c_str(), bbox);
    svg.draw(a, colors[0], scale_(0.3));
    svg.draw(b, colors[1], scale_(0.23));
    svg.draw(c, colors[2], scale_(0.16));
    svg.draw(d, colors[3], scale_(0.10));
    svg.Close();
}
#endif

// True when the region's perimeters carry interlocking shells on this layer. The config
// alone cannot answer that: interlocking is skipped on the solid layers next to the top and
// bottom shells, so only the emitted perimeters say whether a layer has shells.
static bool has_interlocking_perimeters(const ExtrusionEntityCollection &perimeters)
{
    for (const ExtrusionEntity *entity : perimeters.entities)
    {
        if (entity == nullptr)
            continue;
        if (entity->is_collection())
        {
            if (has_interlocking_perimeters(*static_cast<const ExtrusionEntityCollection *>(entity)))
                return true;
        }
        else if (entity->role() == ExtrusionRole::InterlockingPerimeter)
            return true;
    }
    return false;
}

// Centerlines of the region's interlocking shells on this layer.
static void collect_interlocking_polylines(const ExtrusionEntityCollection &perimeters, Polylines &out)
{
    for (const ExtrusionEntity *entity : perimeters.entities)
    {
        if (entity == nullptr)
            continue;
        if (entity->is_collection())
            collect_interlocking_polylines(*static_cast<const ExtrusionEntityCollection *>(entity), out);
        else if (entity->role() == ExtrusionRole::InterlockingPerimeter)
            append(out, entity->as_polylines());
    }
}

// This method applies bridge flow to the first internal solid layer above sparse infill.
void PrintObject::bridge_over_infill()
{
    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - Start" << log_memory_info();
    PF_TIMER_RESET();

    struct CandidateSurface
    {
        CandidateSurface(const Surface *original_surface, int layer_index, Polygons new_polys,
                         const LayerRegion *region, double bridge_angle)
            : original_surface(original_surface)
            , layer_index(layer_index)
            , new_polys(new_polys)
            , region(region)
            , bridge_angle(bridge_angle)
        {
        }
        const Surface *original_surface;
        int layer_index;
        Polygons new_polys;
        const LayerRegion *region;
        double bridge_angle;
    };

    std::map<size_t, std::vector<CandidateSurface>> surfaces_by_layer;

    // SECTION to gather and filter surfaces for expanding, and then cluster them by layer
    {
        // Each layer's candidate gathering is independent - parallelize across layers.
        tbb::concurrent_vector<CandidateSurface> candidate_surfaces;
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, this->layers().size()),
            [this, &candidate_surfaces](const tbb::blocked_range<size_t> &range)
            {
                for (size_t lidx = range.begin(); lidx < range.end(); ++lidx)
                {
                    const Layer *layer = this->get_layer(lidx);
                    if (layer->lower_layer == nullptr)
                    {
                        continue;
                    }
                    double spacing = layer->regions().front()->flow(frSolidInfill).scaled_spacing();
                    // unsupported area will serve as a filter for polygons worth bridging.
                    Polygons unsupported_area;
                    Polygons lower_layer_solids;
                    for (const LayerRegion *region : layer->lower_layer->regions())
                    {
                        Polygons fill_polys = to_polygons(region->fill_expolygons());
                        // initially consider the whole layer unsupported, but also gather solid layers to later cut off supported parts
                        unsupported_area.insert(unsupported_area.end(), fill_polys.begin(), fill_polys.end());
                        for (const Surface &surface : region->fill_surfaces())
                        {
                            if (surface.surface_type != stInternal ||
                                region->region().config().fill_density.value == 100)
                            {
                                Polygons p = to_polygons(surface.expolygon);
                                lower_layer_solids.insert(lower_layer_solids.end(), p.begin(), p.end());
                            }
                        }
                    }
                    unsupported_area = closing(unsupported_area, float(SCALED_EPSILON));
                    // By expanding the lower layer solids, we avoid making bridges from the tiny internal overhangs that are (very likely) supported by previous layer solids
                    // NOTE that we cannot filter out polygons worth bridging by their area, because sometimes there is a very small internal island that will grow into large hole
                    lower_layer_solids = shrink(lower_layer_solids,
                                                1 * spacing); // first remove thin regions that will not support anything
                    lower_layer_solids = expand(
                        lower_layer_solids,
                        (1 + 3) *
                            spacing); // then expand back (opening), and further for parts supported by internal solids
                    // By shrinking the unsupported area, we avoid making bridges from narrow ensuring region along perimeters.
                    unsupported_area = shrink(unsupported_area, 3 * spacing);
                    unsupported_area = diff(unsupported_area, lower_layer_solids);

                    // Collect solid infill from the grandparent layer (2 below current) to detect
                    // shallow sparse gaps. If the grandparent has solid coverage in the unsupported area,
                    // the sparse gap is only 1 layer deep - too shallow to warrant bridge treatment.
                    // The sparse infill lines still provide adequate support for a single-layer gap.
                    Polygons grandparent_solids;
                    const Layer *grandparent = layer->lower_layer ? layer->lower_layer->lower_layer : nullptr;
                    if (grandparent != nullptr)
                    {
                        for (const LayerRegion *gp_region : grandparent->regions())
                        {
                            for (const Surface &surface : gp_region->fill_surfaces())
                            {
                                if (surface.surface_type != stInternal ||
                                    gp_region->region().config().fill_density.value == 100)
                                {
                                    Polygons p = to_polygons(surface.expolygon);
                                    grandparent_solids.insert(grandparent_solids.end(), p.begin(), p.end());
                                }
                            }
                        }
                        if (!grandparent_solids.empty())
                            grandparent_solids = closing(grandparent_solids, float(SCALED_EPSILON));
                    }

                    for (const LayerRegion *region : layer->regions())
                    {
                        SurfacesPtr region_internal_solids = region->fill_surfaces().filter_by_types(
                            {stInternalSolid, stBridgeAnchor});
                        for (const Surface *s : region_internal_solids)
                        {
                            Polygons unsupported = intersection(to_polygons(s->expolygon), unsupported_area);

                            // Skip bridging when the sparse gap below is only 1 layer deep.
                            // If the grandparent layer (2 below) has solid covering >50% of the unsupported
                            // area, the sparse is a shallow gap and the infill lines provide adequate support.
                            if (!grandparent_solids.empty() && !unsupported.empty())
                            {
                                double shallow_coverage = area(intersection(unsupported, grandparent_solids));
                                if (shallow_coverage > area(unsupported) * 0.5)
                                {
                                    DBG_COUNT("BRIDGE_SHALLOW_GAP_SKIPPED");
                                    if (debug_enabled(DBG_FILL) && z_window_ok(layer->print_z))
                                    {
                                        const BoundingBox bb = get_extents(unsupported);
                                        dbg_log(DBG_FILL, layer->print_z, "FILL",
                                                "BRIDGE_SHALLOW_GAP_SKIPPED layer=%zu region=%d surface=%.4fmm2 "
                                                "unsupported=%.4fmm2 solid_below_gap=%.4fmm2 gap_z=%.3f "
                                                "depth=%.3fmm bbox=(%.2f,%.2f)-(%.2f,%.2f)",
                                                layer->id(), region->region().print_object_region_id(),
                                                s->expolygon.area() * SCALING_FACTOR * SCALING_FACTOR,
                                                area(unsupported) * SCALING_FACTOR * SCALING_FACTOR,
                                                shallow_coverage * SCALING_FACTOR * SCALING_FACTOR,
                                                layer->lower_layer->print_z, layer->lower_layer->height,
                                                unscaled<double>(bb.min.x()), unscaled<double>(bb.min.y()),
                                                unscaled<double>(bb.max.x()), unscaled<double>(bb.max.y()));
                                    }
                                    continue;
                                }
                            }

                            // The following flag marks those surfaces, which overlap with unuspported area, but at least part of them is supported.
                            // These regions can be filtered by area, because they for sure are touching solids on lower layers, and it does not make sense to bridge their tiny overhangs
                            bool partially_supported = area(unsupported) < area(to_polygons(s->expolygon)) - EPSILON;
                            if (!unsupported.empty() &&
                                (!partially_supported || area(unsupported) > 3 * 3 * spacing * spacing))
                            {
                                Polygons worth_bridging = intersection(to_polygons(s->expolygon),
                                                                       expand(unsupported, 4 * spacing));
                                // after we extracted the part worth briding, we go over the leftovers and merge the tiny ones back, to not brake the surface too much
                                for (const Polygon &p :
                                     diff(to_polygons(s->expolygon), expand(worth_bridging, spacing)))
                                {
                                    double area = p.area();
                                    if (area < spacing * scale_(12.0) && area > spacing * spacing)
                                    {
                                        worth_bridging.push_back(p);
                                    }
                                }
                                worth_bridging = intersection(closing(worth_bridging, float(SCALED_EPSILON)),
                                                              s->expolygon);
                                candidate_surfaces.push_back(CandidateSurface(s, lidx, worth_bridging, region, 0));

#ifdef DEBUG_BRIDGE_OVER_INFILL
                                debug_draw(std::to_string(lidx) + "_candidate_surface_" +
                                               std::to_string(area(s->expolygon)),
                                           to_lines(region->layer()->lslices), to_lines(s->expolygon),
                                           to_lines(worth_bridging), to_lines(unsupported_area));
#endif
#ifdef DEBUG_BRIDGE_OVER_INFILL
                                debug_draw(
                                    std::to_string(lidx) + "_candidate_processing_" + std::to_string(area(unsupported)),
                                    to_lines(unsupported),
                                    to_lines(intersection(to_polygons(s->expolygon), expand(unsupported, 5 * spacing))),
                                    to_lines(diff(to_polygons(s->expolygon), expand(worth_bridging, spacing))),
                                    to_lines(unsupported_area));
#endif
                            }
                        }
                    }
                }
            }); // tbb::parallel_for

        for (const CandidateSurface &c : candidate_surfaces)
        {
            surfaces_by_layer[c.layer_index].push_back(c);
        }
    }

    PF_TIMER_STAGE("  bridge: S1 candidate gathering");

    // Lightning infill: if lightning infill is used somewhere, the areas that are going to be bridges are checked, and those that rely on the
    // lightning infill under them get expanded. This somewhat helps to ensure that most of the extrusions are anchored to the lightning infill at the ends.
    // It requires modifying this instance of print object in a specific way, so that we do not invalidate the pointers in our surfaces_by_layer structure.
    bool has_lightning_infill = false;
    for (size_t i = 0; i < this->num_printing_regions(); i++)
    {
        if (this->printing_region(i).config().fill_pattern == ipLightning)
        {
            has_lightning_infill = true;
            break;
        }
    }
    if (has_lightning_infill)
    {
        // Prepare backup data for the Layer Region infills. Before modfiyng the layer region, we backup its fill surfaces by moving! them into this map.
        // then a copy is created, modifiyed and passed to lightning infill generator. After generator is created, we restore the original state of the fills
        // again by moving the data from this map back to the layer regions. This ensures that pointers to surfaces stay valid.
        std::map<size_t, std::map<const LayerRegion *, SurfaceCollection>> backup_surfaces;
        for (size_t lidx = 0; lidx < this->layer_count(); lidx++)
        {
            backup_surfaces[lidx] = {};
        }

        // Serial: each layer reads lower_layer->fill_surfaces() while potentially modifying
        // its own fill_surfaces via backup/restore, creating a cross-layer data race if parallelized.
        // Lightning infill is rare and candidate layers are few, so serial cost is negligible.
        for (size_t lidx = 0; lidx < this->layers().size(); ++lidx)
        {
            if (surfaces_by_layer.find(lidx) == surfaces_by_layer.end())
                continue;

            Layer *layer = this->get_layer(lidx);
            const Layer *lower_layer = layer->lower_layer;
            if (lower_layer == nullptr)
                continue;

            Polygons lightning_fill;
            for (const LayerRegion *region : lower_layer->regions())
            {
                if (region->region().config().fill_pattern == ipLightning)
                {
                    Polygons lf = to_polygons(region->fill_surfaces().filter_by_type(stInternal));
                    lightning_fill.insert(lightning_fill.end(), lf.begin(), lf.end());
                }
            }

            if (lightning_fill.empty())
                continue;

            for (LayerRegion *region : layer->regions())
            {
                backup_surfaces[lidx][region] = std::move(
                    region->m_fill_surfaces); // Make backup copy by move so that pointers in candidate surfaces stay valid
                // Copy the surfaces back, this will make copy, but we will later discard it anyway
                region->m_fill_surfaces = backup_surfaces[lidx][region];
            }

            for (LayerRegion *region : layer->regions())
            {
                ExPolygons sparse_infill = to_expolygons(region->fill_surfaces().filter_by_type(stInternal));
                ExPolygons solid_infill = to_expolygons(
                    region->fill_surfaces().filter_by_types({stInternalSolid, stBridgeAnchor}));

                if (sparse_infill.empty())
                {
                    break;
                }
                for (const auto &surface : surfaces_by_layer[lidx])
                {
                    if (surface.region != region)
                        continue;
                    ExPolygons expansion = intersection_ex(sparse_infill,
                                                           expand(surface.new_polys, scaled<float>(3.0)));
                    solid_infill.insert(solid_infill.end(), expansion.begin(), expansion.end());
                }

                solid_infill = union_safety_offset_ex(solid_infill);

                // The bridge anchors (a 3 mm expansion into the sparse infill) leave the sparse infill and print as
                // solid infill, with interlocking perimeters or without
                sparse_infill = diff_ex(sparse_infill, solid_infill);

                region->m_fill_surfaces.remove_types({stInternalSolid, stBridgeAnchor, stInternal});

                for (const ExPolygon &ep : solid_infill)
                {
                    region->m_fill_surfaces.surfaces.emplace_back(stInternalSolid, ep);
                }

                for (const ExPolygon &ep : sparse_infill)
                {
                    region->m_fill_surfaces.surfaces.emplace_back(stInternal, ep);
                }
            }
        }

        // Use the modified surfaces to generate expanded lightning anchors
        this->m_lightning_generator = this->prepare_lightning_infill_data();

        // And now restore carefully the original surfaces, again using move to avoid reallocation and preserving the validity of the
        // pointers in surface candidates
        for (size_t lidx = 0; lidx < this->layer_count(); lidx++)
        {
            Layer *layer = this->get_layer(lidx);
            for (LayerRegion *region : layer->regions())
            {
                if (backup_surfaces[lidx].find(region) != backup_surfaces[lidx].end())
                {
                    region->m_fill_surfaces = std::move(backup_surfaces[lidx][region]);
                }
            }
        }
    }

    std::map<size_t, Polylines> infill_lines;
    // SECTION to generate infill polylines
    {
        std::vector<std::pair<const Surface *, float>> surfaces_w_bottom_z;
        for (const auto &pair : surfaces_by_layer)
        {
            for (const CandidateSurface &c : pair.second)
            {
                surfaces_w_bottom_z.emplace_back(c.original_surface, c.region->m_layer->bottom_z());
            }
        }

        this->m_adaptive_fill_octrees = this->prepare_adaptive_infill_data(surfaces_w_bottom_z);

        std::vector<size_t> layers_to_generate_infill;
        for (const auto &pair : surfaces_by_layer)
        {
            assert(pair.first > 0);
            infill_lines[pair.first - 1] = {};
            layers_to_generate_infill.push_back(pair.first - 1);
        }

        // Each layer's infill polyline generation is independent - parallelize across layers.
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, layers_to_generate_infill.size()),
            [this, &layers_to_generate_infill, &infill_lines](const tbb::blocked_range<size_t> &range)
            {
                for (size_t job_idx = range.begin(); job_idx < range.end(); ++job_idx)
                {
                    size_t lidx = layers_to_generate_infill[job_idx];
                    infill_lines.at(lidx) = this->get_layer(lidx)->generate_sparse_infill_polylines_for_anchoring(
                        this->m_adaptive_fill_octrees.first.get(), this->m_adaptive_fill_octrees.second.get(),
                        this->m_lightning_generator.get());
                }
            });
#ifdef DEBUG_BRIDGE_OVER_INFILL
        for (const auto &il : infill_lines)
        {
            debug_draw(std::to_string(il.first) + "_infill_lines", to_lines(get_layer(il.first)->lslices),
                       to_lines(il.second), {}, {});
        }
#endif
    }

    PF_TIMER_STAGE("  bridge: S2 lightning + S3 infill lines + S4 clustering");

    // cluster layers by depth needed for bridge-over-infill expansion.
    // Use nozzle diameter as the depth reference - this determines how deep into sparse infill
    // we scan for gaps that bridges can span across.
    std::vector<std::vector<size_t>> clustered_layers_for_threads;
    float target_flow_height_factor = 0.9f;
    float bridge_depth = float(*std::min_element(this->print()->config().nozzle_diameter.values.begin(),
                                                 this->print()->config().nozzle_diameter.values.end()));
    {
        std::vector<size_t> layers_with_candidates;
        std::map<size_t, Polygons> layer_area_covered_by_candidates;
        for (const auto &pair : surfaces_by_layer)
        {
            layers_with_candidates.push_back(pair.first);
            layer_area_covered_by_candidates[pair.first] = {};
        }

        // prepare inflated filter for each candidate on each layer. layers will be put into single thread cluster if they are close to each other (z-axis-wise)
        // and if the inflated AABB polygons overlap somewhere
        // Each layer's AABB union is independent - parallelize across layers.
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, layers_with_candidates.size()),
            [&layers_with_candidates, &surfaces_by_layer,
             &layer_area_covered_by_candidates](const tbb::blocked_range<size_t> &range)
            {
                for (size_t job_idx = range.begin(); job_idx < range.end(); ++job_idx)
                {
                    size_t lidx = layers_with_candidates[job_idx];
                    for (const auto &candidate : surfaces_by_layer.at(lidx))
                    {
                        Polygon candiate_inflated_aabb = get_extents(candidate.new_polys).inflated(scale_(7)).polygon();
                        layer_area_covered_by_candidates.at(lidx) = union_(layer_area_covered_by_candidates.at(lidx),
                                                                           Polygons{candiate_inflated_aabb});
                    }
                }
            });

        // note: surfaces_by_layer is ordered map
        for (auto pair : surfaces_by_layer)
        {
            if (clustered_layers_for_threads.empty() ||
                this->get_layer(clustered_layers_for_threads.back().back())->print_z <
                    this->get_layer(pair.first)->print_z - bridge_depth * target_flow_height_factor - EPSILON ||
                intersection(layer_area_covered_by_candidates[clustered_layers_for_threads.back().back()],
                             layer_area_covered_by_candidates[pair.first])
                    .empty())
            {
                clustered_layers_for_threads.push_back({pair.first});
            }
            else
            {
                clustered_layers_for_threads.back().push_back(pair.first);
            }
        }

#ifdef DEBUG_BRIDGE_OVER_INFILL
        std::cout << "BRIDGE OVER INFILL CLUSTERED LAYERS FOR SINGLE THREAD" << std::endl;
        for (auto cluster : clustered_layers_for_threads)
        {
            std::cout << "CLUSTER: ";
            for (auto l : cluster)
            {
                std::cout << l << "  ";
            }
            std::cout << std::endl;
        }
#endif
    }

    // LAMBDA to gather areas with sparse infill deep enough that we can fit thick bridges there.
    auto gather_areas_w_depth = [target_flow_height_factor](const PrintObject *po, int lidx, float target_flow_height)
    {
        // Gather layers sparse infill areas, to depth defined by used bridge flow
        ExPolygons layers_sparse_infill{};
        ExPolygons not_sparse_infill{};
        double bottom_z = po->get_layer(lidx)->print_z - target_flow_height * target_flow_height_factor - EPSILON;
        for (int i = int(lidx) - 1; i >= 0; --i)
        {
            // Stop iterating if layer is lower than bottom_z and at least one iteration was made
            const Layer *layer = po->get_layer(i);
            if (layer->print_z < bottom_z && i < int(lidx) - 1)
                break;

            for (const LayerRegion *region : layer->regions())
            {
                bool has_low_density = region->region().config().fill_density.value < 100;
                for (const Surface &surface : region->fill_surfaces())
                {
                    if ((surface.surface_type == stInternal && has_low_density) ||
                        surface.surface_type == stInternalVoid)
                    {
                        layers_sparse_infill.push_back(surface.expolygon);
                    }
                    else
                    {
                        not_sparse_infill.push_back(surface.expolygon);
                    }
                }
            }
        }
        layers_sparse_infill = union_ex(layers_sparse_infill);
        layers_sparse_infill = closing_ex(layers_sparse_infill, float(SCALED_EPSILON));
        not_sparse_infill = union_ex(not_sparse_infill);
        not_sparse_infill = closing_ex(not_sparse_infill, float(SCALED_EPSILON));
        return diff(layers_sparse_infill, not_sparse_infill);
    };

    // LAMBDA do determine optimal bridging angle
    auto determine_bridging_angle =
        [](const Polygons &bridged_area, const Lines &anchors, InfillPattern dominant_pattern)
    {
        AABBTreeLines::LinesDistancer<Line> lines_tree(anchors);

        std::map<double, int> counted_directions;
        for (const Polygon &p : bridged_area)
        {
            double acc_distance = 0;
            for (int point_idx = 0; point_idx < int(p.points.size()) - 1; ++point_idx)
            {
                Vec2d start = p.points[point_idx].cast<double>();
                Vec2d next = p.points[point_idx + 1].cast<double>();
                Vec2d v = next - start; // vector from next to current
                double dist_to_next = v.norm();
                acc_distance += dist_to_next;
                if (acc_distance > scaled(2.0))
                {
                    acc_distance = 0.0;
                    v.normalize();
                    int lines_count = int(std::ceil(dist_to_next / scaled(2.0)));
                    float step_size = dist_to_next / lines_count;
                    for (int i = 0; i < lines_count; ++i)
                    {
                        Point a = (start + v * (i * step_size)).cast<coord_t>();
                        auto [distance, index, p] = lines_tree.distance_from_lines_extra<false>(a);
                        double angle = lines_tree.get_line(index).orientation();
                        if (angle > PI)
                        {
                            angle -= PI;
                        }
                        angle += PI * 0.5;
                        counted_directions[angle]++;
                    }
                }
            }
        }

        std::pair<double, int> best_dir{0, 0};
        // sliding window accumulation
        for (const auto &dir : counted_directions)
        {
            int score_acc = 0;
            double dir_acc = 0;
            double window_start_angle = dir.first - PI * 0.1;
            double window_end_angle = dir.first + PI * 0.1;
            for (auto dirs_window = counted_directions.lower_bound(window_start_angle);
                 dirs_window != counted_directions.upper_bound(window_end_angle); dirs_window++)
            {
                dir_acc += dirs_window->first * dirs_window->second;
                score_acc += dirs_window->second;
            }
            // current span of directions is 0.5 PI to 1.5 PI (due to the aproach.). Edge values should also account for the
            //  opposite direction.
            if (window_start_angle < 0.5 * PI)
            {
                for (auto dirs_window = counted_directions.lower_bound(1.5 * PI - (0.5 * PI - window_start_angle));
                     dirs_window != counted_directions.end(); dirs_window++)
                {
                    dir_acc += dirs_window->first * dirs_window->second;
                    score_acc += dirs_window->second;
                }
            }
            if (window_start_angle > 1.5 * PI)
            {
                for (auto dirs_window = counted_directions.begin();
                     dirs_window != counted_directions.upper_bound(window_start_angle - 1.5 * PI); dirs_window++)
                {
                    dir_acc += dirs_window->first * dirs_window->second;
                    score_acc += dirs_window->second;
                }
            }

            if (score_acc > best_dir.second)
            {
                best_dir = {dir_acc / score_acc, score_acc};
            }
        }
        double bridging_angle = best_dir.first;
        if (bridging_angle == 0)
        {
            bridging_angle = 0.001;
        }
        switch (dominant_pattern)
        {
        case ipHilbertCurve:
            bridging_angle += 0.25 * PI;
            break;
        case ipOctagramSpiral:
            bridging_angle += (1.0 / 16.0) * PI;
            break;
        default:
            break;
        }

        return bridging_angle;
    };

    // LAMBDA that will fill given polygons with lines, exapand the lines to the nearest anchor, and reconstruct polygons from the newly
    // generated lines
    auto construct_anchored_polygon =
        [](Polygons bridged_area, Lines anchors, const Flow &bridging_flow, double bridging_angle)
    {
        auto lines_rotate = [](Lines &lines, double cos_angle, double sin_angle)
        {
            for (Line &l : lines)
            {
                double ax = double(l.a.x());
                double ay = double(l.a.y());
                l.a.x() = coord_t(round(cos_angle * ax - sin_angle * ay));
                l.a.y() = coord_t(round(cos_angle * ay + sin_angle * ax));
                double bx = double(l.b.x());
                double by = double(l.b.y());
                l.b.x() = coord_t(round(cos_angle * bx - sin_angle * by));
                l.b.y() = coord_t(round(cos_angle * by + sin_angle * bx));
            }
        };

        auto segments_overlap = [](coord_t alow, coord_t ahigh, coord_t blow, coord_t bhigh)
        {
            return (alow >= blow && alow <= bhigh) || (ahigh >= blow && ahigh <= bhigh) ||
                   (blow >= alow && blow <= ahigh) || (bhigh >= alow && bhigh <= ahigh);
        };

        Polygons expanded_bridged_area{};
        double aligning_angle = -bridging_angle + PI * 0.5;
        {
            polygons_rotate(bridged_area, aligning_angle);
            lines_rotate(anchors, cos(aligning_angle), sin(aligning_angle));
            BoundingBox bb_x = get_extents(bridged_area);
            BoundingBox bb_y = get_extents(anchors);

            const size_t n_vlines = (bb_x.max.x() - bb_x.min.x() + bridging_flow.scaled_spacing() - 1) /
                                    bridging_flow.scaled_spacing();
            std::vector<Line> vertical_lines(n_vlines);
            for (size_t i = 0; i < n_vlines; i++)
            {
                coord_t x = bb_x.min.x() + i * bridging_flow.scaled_spacing();
                coord_t y_min = bb_y.min.y() - bridging_flow.scaled_spacing();
                coord_t y_max = bb_y.max.y() + bridging_flow.scaled_spacing();
                vertical_lines[i].a = Point{x, y_min};
                vertical_lines[i].b = Point{x, y_max};
            }

            auto anchors_and_walls_tree = AABBTreeLines::LinesDistancer<Line>{std::move(anchors)};
            auto bridged_area_tree = AABBTreeLines::LinesDistancer<Line>{to_lines(bridged_area)};

            std::vector<std::vector<Line>> polygon_sections(n_vlines);
            for (size_t i = 0; i < n_vlines; i++)
            {
                auto area_intersections = bridged_area_tree.intersections_with_line<true>(vertical_lines[i]);
                for (int intersection_idx = 0; intersection_idx < int(area_intersections.size()) - 1;
                     intersection_idx++)
                {
                    if (bridged_area_tree.outside((area_intersections[intersection_idx].first +
                                                   area_intersections[intersection_idx + 1].first) /
                                                  2) < 0)
                    {
                        polygon_sections[i].emplace_back(area_intersections[intersection_idx].first,
                                                         area_intersections[intersection_idx + 1].first);
                    }
                }
                auto anchors_intersections = anchors_and_walls_tree.intersections_with_line<true>(vertical_lines[i]);

                for (Line &section : polygon_sections[i])
                {
                    auto maybe_below_anchor = std::upper_bound(anchors_intersections.rbegin(),
                                                               anchors_intersections.rend(), section.a,
                                                               [](const Point &a, const std::pair<Point, size_t> &b)
                                                               { return a.y() > b.first.y(); });
                    if (maybe_below_anchor != anchors_intersections.rend())
                    {
                        section.a = maybe_below_anchor->first;
                        section.a.y() -= bridging_flow.scaled_width() * (0.5 + 0.5);
                    }

                    auto maybe_upper_anchor = std::upper_bound(anchors_intersections.begin(),
                                                               anchors_intersections.end(), section.b,
                                                               [](const Point &a, const std::pair<Point, size_t> &b)
                                                               { return a.y() < b.first.y(); });
                    if (maybe_upper_anchor != anchors_intersections.end())
                    {
                        section.b = maybe_upper_anchor->first;
                        section.b.y() += bridging_flow.scaled_width() * (0.5 + 0.5);
                    }
                }

                for (int section_idx = 0; section_idx < int(polygon_sections[i].size()) - 1; section_idx++)
                {
                    Line &section_a = polygon_sections[i][section_idx];
                    Line &section_b = polygon_sections[i][section_idx + 1];
                    if (segments_overlap(section_a.a.y(), section_a.b.y(), section_b.a.y(), section_b.b.y()))
                    {
                        section_b.a = section_a.a.y() < section_b.a.y() ? section_a.a : section_b.a;
                        section_b.b = section_a.b.y() < section_b.b.y() ? section_b.b : section_a.b;
                        section_a.a = section_a.b;
                    }
                }

                polygon_sections[i].erase(std::remove_if(polygon_sections[i].begin(), polygon_sections[i].end(),
                                                         [](const Line &s) { return s.a == s.b; }),
                                          polygon_sections[i].end());
                std::sort(polygon_sections[i].begin(), polygon_sections[i].end(),
                          [](const Line &a, const Line &b) { return a.a.y() < b.b.y(); });
            }

            // reconstruct polygon from polygon sections
            struct TracedPoly
            {
                Points lows;
                Points highs;
            };

            std::vector<TracedPoly> current_traced_polys;
            for (const auto &polygon_slice : polygon_sections)
            {
                std::unordered_set<const Line *> used_segments;
                for (TracedPoly &traced_poly : current_traced_polys)
                {
                    auto candidates_begin = std::upper_bound(polygon_slice.begin(), polygon_slice.end(),
                                                             traced_poly.lows.back(),
                                                             [](const Point &low, const Line &seg)
                                                             { return seg.b.y() > low.y(); });
                    auto candidates_end = std::upper_bound(polygon_slice.begin(), polygon_slice.end(),
                                                           traced_poly.highs.back(),
                                                           [](const Point &high, const Line &seg)
                                                           { return seg.a.y() > high.y(); });

                    bool segment_added = false;
                    for (auto candidate = candidates_begin; candidate != candidates_end && !segment_added; candidate++)
                    {
                        if (used_segments.find(&(*candidate)) != used_segments.end())
                        {
                            continue;
                        }

                        if ((traced_poly.lows.back() - candidate->a).cast<double>().squaredNorm() <
                            36.0 * double(bridging_flow.scaled_spacing()) * bridging_flow.scaled_spacing())
                        {
                            traced_poly.lows.push_back(candidate->a);
                        }
                        else
                        {
                            traced_poly.lows.push_back(traced_poly.lows.back() +
                                                       Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                            traced_poly.lows.push_back(candidate->a -
                                                       Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                            traced_poly.lows.push_back(candidate->a);
                        }

                        if ((traced_poly.highs.back() - candidate->b).cast<double>().squaredNorm() <
                            36.0 * double(bridging_flow.scaled_spacing()) * bridging_flow.scaled_spacing())
                        {
                            traced_poly.highs.push_back(candidate->b);
                        }
                        else
                        {
                            traced_poly.highs.push_back(traced_poly.highs.back() +
                                                        Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                            traced_poly.highs.push_back(candidate->b -
                                                        Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                            traced_poly.highs.push_back(candidate->b);
                        }
                        segment_added = true;
                        used_segments.insert(&(*candidate));
                    }

                    if (!segment_added)
                    {
                        // Zero overlapping segments, we just close this polygon
                        traced_poly.lows.push_back(traced_poly.lows.back() +
                                                   Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                        traced_poly.highs.push_back(traced_poly.highs.back() +
                                                    Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                        Polygon &new_poly = expanded_bridged_area.emplace_back(std::move(traced_poly.lows));
                        new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(),
                                               traced_poly.highs.rend());
                        traced_poly.lows.clear();
                        traced_poly.highs.clear();
                    }
                }

                current_traced_polys.erase(std::remove_if(current_traced_polys.begin(), current_traced_polys.end(),
                                                          [](const TracedPoly &tp) { return tp.lows.empty(); }),
                                           current_traced_polys.end());

                for (const auto &segment : polygon_slice)
                {
                    if (used_segments.find(&segment) == used_segments.end())
                    {
                        TracedPoly &new_tp = current_traced_polys.emplace_back();
                        new_tp.lows.push_back(segment.a - Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                        new_tp.lows.push_back(segment.a);
                        new_tp.highs.push_back(segment.b - Point(bridging_flow.scaled_spacing() / 2, coord_t(0)));
                        new_tp.highs.push_back(segment.b);
                    }
                }
            }

            // add not closed polys
            for (TracedPoly &traced_poly : current_traced_polys)
            {
                Polygon &new_poly = expanded_bridged_area.emplace_back(std::move(traced_poly.lows));
                new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(), traced_poly.highs.rend());
            }
            expanded_bridged_area = union_safety_offset(expanded_bridged_area);
        }

        polygons_rotate(expanded_bridged_area, -aligning_angle);
        return expanded_bridged_area;
    };

    // Clusters are independent by construction (non-overlapping layer sets) - parallelize across clusters.
    // Within each cluster, layers are processed sequentially to prevent bridge stacking.
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, clustered_layers_for_threads.size()),
        [po = static_cast<const PrintObject *>(this), target_flow_height_factor, bridge_depth, &surfaces_by_layer,
         &clustered_layers_for_threads, gather_areas_w_depth, &infill_lines, determine_bridging_angle,
         construct_anchored_polygon](const tbb::blocked_range<size_t> &range)
        {
            for (size_t cluster_idx = range.begin(); cluster_idx < range.end(); ++cluster_idx)
            {
                for (size_t job_idx = 0; job_idx < clustered_layers_for_threads[cluster_idx].size(); job_idx++)
                {
                    size_t lidx = clustered_layers_for_threads[cluster_idx][job_idx];
                    const Layer *layer = po->get_layer(lidx);
                    // this thread has exclusive access to all surfaces in layers enumerated in
                    // clustered_layers_for_threads[cluster_idx]

                    // Presort the candidate polygons. This will help choose the same angle for neighbournig surfaces, that
                    // would otherwise compete over anchoring sparse infill lines, leaving one area unachored
                    std::sort(surfaces_by_layer.at(lidx).begin(), surfaces_by_layer.at(lidx).end(),
                              [](const CandidateSurface &left, const CandidateSurface &right)
                              {
                                  auto a = get_extents(left.new_polys);
                                  auto b = get_extents(right.new_polys);

                                  if (a.min.x() != b.min.x())
                                      return a.min.x() < b.min.x();
                                  if (a.min.y() != b.min.y())
                                      return a.min.y() < b.min.y();
                                  return area(left.new_polys) < area(right.new_polys);
                              });
                    if (surfaces_by_layer.at(lidx).size() > 2)
                    {
                        Vec2d origin = get_extents(surfaces_by_layer.at(lidx).front().new_polys).max.cast<double>();
                        std::stable_sort(surfaces_by_layer.at(lidx).begin() + 1, surfaces_by_layer.at(lidx).end(),
                                         [origin](const CandidateSurface &left, const CandidateSurface &right)
                                         {
                                             auto a = get_extents(left.new_polys);
                                             auto b = get_extents(right.new_polys);

                                             return (origin - a.min.cast<double>()).squaredNorm() <
                                                    (origin - b.min.cast<double>()).squaredNorm();
                                         });
                    }

                    // Gather deep infill areas, where thick bridges fit
                    coordf_t spacing =
                        surfaces_by_layer.at(lidx).front().region->bridging_flow(frSolidInfill).scaled_spacing();
                    coordf_t target_flow_height = bridge_depth * target_flow_height_factor;
                    Polygons deep_infill_area = gather_areas_w_depth(po, lidx, target_flow_height);

                    {
                        // Now also remove area that has been already filled on lower layers by bridging expansion - For this
                        // reason we did the clustering of layers per thread.
                        Polygons filled_polyons_on_lower_layers;
                        double bottom_z = layer->print_z - target_flow_height - EPSILON;
                        if (job_idx > 0)
                        {
                            for (int lower_job_idx = job_idx - 1; lower_job_idx >= 0; lower_job_idx--)
                            {
                                size_t lower_layer_idx = clustered_layers_for_threads[cluster_idx][lower_job_idx];
                                const Layer *lower_layer = po->get_layer(lower_layer_idx);
                                if (lower_layer->print_z >= bottom_z)
                                {
                                    for (const auto &c : surfaces_by_layer.at(lower_layer_idx))
                                    {
                                        filled_polyons_on_lower_layers.insert(filled_polyons_on_lower_layers.end(),
                                                                              c.new_polys.begin(), c.new_polys.end());
                                    }
                                }
                                else
                                {
                                    break;
                                }
                            }
                        }
                        deep_infill_area = diff(deep_infill_area, filled_polyons_on_lower_layers);
                    }

                    deep_infill_area = expand(deep_infill_area, spacing * 1.5);

                    // Now gather expansion polygons - internal infill on current layer, from which we can cut off anchors
                    Polygons lightning_area;
                    Polygons expansion_area;
                    Polygons total_fill_area;
                    Polygons total_top_area;
                    for (const LayerRegion *region : layer->regions())
                    {
                        Polygons top_polys = to_polygons(region->fill_surfaces().filter_by_types({stTop}));
                        total_top_area.insert(total_top_area.end(), top_polys.begin(), top_polys.end());
                        Polygons internal_polys = to_polygons(
                            region->fill_surfaces().filter_by_types({stInternal, stInternalSolid, stBridgeAnchor}));
                        expansion_area.insert(expansion_area.end(), internal_polys.begin(), internal_polys.end());
                        Polygons fill_polys = to_polygons(region->fill_expolygons());
                        total_fill_area.insert(total_fill_area.end(), fill_polys.begin(), fill_polys.end());
                        if (region->region().config().fill_pattern == ipLightning)
                        {
                            Polygons l = to_polygons(region->fill_surfaces().filter_by_type(stInternal));
                            lightning_area.insert(lightning_area.end(), l.begin(), l.end());
                        }
                    }
                    total_fill_area = closing(total_fill_area, float(SCALED_EPSILON));
                    expansion_area = closing(expansion_area, float(SCALED_EPSILON));
                    expansion_area = intersection(expansion_area, deep_infill_area);
                    Polylines anchors = intersection_pl(infill_lines.at(lidx - 1), shrink(expansion_area, spacing));
                    Polygons internal_unsupported_area = shrink(deep_infill_area, spacing * 4.5);

#ifdef DEBUG_BRIDGE_OVER_INFILL
                    debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" +
                                   std::to_string(job_idx) + "_" + "_total_area",
                               to_lines(total_fill_area), to_lines(expansion_area), to_lines(deep_infill_area),
                               to_lines(anchors));
#endif

                    std::vector<CandidateSurface> expanded_surfaces;
                    expanded_surfaces.reserve(surfaces_by_layer.at(lidx).size());
                    for (const CandidateSurface &candidate : surfaces_by_layer.at(lidx))
                    {
                        const Flow &flow = candidate.region->bridging_flow(frSolidInfill);
                        Polygons area_to_be_bridge = expand(candidate.new_polys, flow.scaled_spacing());
                        area_to_be_bridge = intersection(area_to_be_bridge, deep_infill_area);

                        area_to_be_bridge.erase(
                            std::remove_if(area_to_be_bridge.begin(), area_to_be_bridge.end(),
                                           [&internal_unsupported_area](const Polygon &p)
                                           { return intersection({p}, internal_unsupported_area).empty(); }),
                            area_to_be_bridge.end());

                        Polygons limiting_area = union_(area_to_be_bridge, expansion_area);

                        if (area_to_be_bridge.empty())
                            continue;

                        Polylines boundary_plines = to_polylines(expand(total_fill_area, 1.3 * flow.scaled_spacing()));
                        {
                            Polylines limiting_plines = to_polylines(expand(limiting_area, 0.3 * flow.spacing()));
                            boundary_plines.insert(boundary_plines.end(), limiting_plines.begin(),
                                                   limiting_plines.end());
                        }

#ifdef DEBUG_BRIDGE_OVER_INFILL
                        int r = rand();
                        debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" +
                                       std::to_string(job_idx) + "_" + "_anchors_" + std::to_string(r),
                                   to_lines(area_to_be_bridge), to_lines(boundary_plines), to_lines(anchors),
                                   to_lines(expansion_area));
#endif

                        double bridging_angle = 0;
                        if (!anchors.empty())
                        {
                            bridging_angle =
                                determine_bridging_angle(area_to_be_bridge, to_lines(anchors),
                                                         candidate.region->region().config().fill_pattern.value);
                        }
                        else
                        {
                            // use expansion boundaries as anchors.
                            // Also, use Infill pattern that is neutral for angle determination, since there are no infill lines.
                            bridging_angle = determine_bridging_angle(area_to_be_bridge, to_lines(boundary_plines),
                                                                      InfillPattern::ipLine);
                        }

                        boundary_plines.insert(boundary_plines.end(), anchors.begin(), anchors.end());
                        if (!lightning_area.empty() && !intersection(area_to_be_bridge, lightning_area).empty())
                        {
                            boundary_plines = intersection_pl(boundary_plines, expand(area_to_be_bridge, scale_(10)));
                        }
                        Polygons bridging_area = construct_anchored_polygon(area_to_be_bridge,
                                                                            to_lines(boundary_plines), flow,
                                                                            bridging_angle);

                        // Check collision with other expanded surfaces
                        {
                            bool reconstruct = false;
                            Polygons tmp_expanded_area = expand(bridging_area, 3.0 * flow.scaled_spacing());
                            for (const CandidateSurface &s : expanded_surfaces)
                            {
                                if (!intersection(s.new_polys, tmp_expanded_area).empty())
                                {
                                    bridging_angle = s.bridge_angle;
                                    reconstruct = true;
                                    break;
                                }
                            }
                            if (reconstruct)
                            {
                                bridging_area = construct_anchored_polygon(area_to_be_bridge, to_lines(boundary_plines),
                                                                           flow, bridging_angle);
                            }
                        }

                        bridging_area = opening(bridging_area, flow.scaled_spacing());
                        bridging_area = closing(bridging_area, flow.scaled_spacing());
                        bridging_area = intersection(bridging_area, limiting_area);
                        bridging_area = intersection(bridging_area, total_fill_area);
                        bridging_area = diff(bridging_area, total_top_area);
                        expansion_area = diff(expansion_area, bridging_area);

#ifdef DEBUG_BRIDGE_OVER_INFILL
                        debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" +
                                       std::to_string(job_idx) + "_" + "_expanded_bridging" + std::to_string(r),
                                   to_lines(layer->lslices), to_lines(boundary_plines), to_lines(candidate.new_polys),
                                   to_lines(bridging_area));
#endif

                        expanded_surfaces.push_back(CandidateSurface(candidate.original_surface, candidate.layer_index,
                                                                     bridging_area, candidate.region, bridging_angle));
                    }
                    surfaces_by_layer.at(lidx).swap(expanded_surfaces);
                    expanded_surfaces.clear();
                }
            } // for cluster_idx
        }); // tbb::parallel_for

    PF_TIMER_STAGE("  bridge: S5 main expansion (parallel)");
    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - Directions and expanded surfaces computed" << log_memory_info();

    // Snapshot stInternalSolid surfaces per layer before parallel modification.
    // The parallel loop below modifies fill_surfaces; reading upper_layer->fill_surfaces()
    // concurrently would race with another thread modifying that layer.
    std::map<size_t, ExPolygons> solid_surfaces_by_layer;
    for (size_t lidx = 0; lidx < this->layers().size(); ++lidx)
    {
        if (surfaces_by_layer.find(lidx) == surfaces_by_layer.end())
            continue;
        const Layer *layer = this->get_layer(lidx);
        if (layer->upper_layer)
        {
            ExPolygons solids;
            for (const LayerRegion *layerm : layer->upper_layer->regions())
            {
                ExPolygons region_solids = to_expolygons(
                    layerm->fill_surfaces().filter_by_types({stInternalSolid, stBridgeAnchor}));
                solids.insert(solids.end(), region_solids.begin(), region_solids.end());
            }
            if (!solids.empty())
                solid_surfaces_by_layer[lidx] = std::move(solids);
        }
    }

    // Each layer's final surface update is independent - parallelize across layers.
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, this->layers().size()),
        [this, &surfaces_by_layer, &solid_surfaces_by_layer](const tbb::blocked_range<size_t> &range)
        {
            for (size_t lidx = range.begin(); lidx < range.end(); ++lidx)
            {
                if (surfaces_by_layer.find(lidx) == surfaces_by_layer.end() &&
                    surfaces_by_layer.find(lidx + 1) == surfaces_by_layer.end())
                    continue;
                Layer *layer = this->get_layer(lidx);

                Polygons cut_from_infill{};
                if (surfaces_by_layer.find(lidx) != surfaces_by_layer.end())
                {
                    for (const auto &surface : surfaces_by_layer.at(lidx))
                    {
                        cut_from_infill.insert(cut_from_infill.end(), surface.new_polys.begin(),
                                               surface.new_polys.end());
                    }
                }

                // Anchor rings (one solid-infill spacing inside each bridge outline above), split by
                // whether interlocking shells run along the bridge's own outline. A bridge without
                // shells reaches the perimeters and rests on this layer's shells, so it needs no ring
                // here; a bridge confined by shells has its edges over this layer's sparse core, and
                // the ring is its only support.
                Polygons additional_ensuring_areas{};
                Polygons additional_ensuring_areas_under_shelled_bridges{};
                // Bridges whose region carries shells somewhere on its layer while no shell runs
                // along the bridge's own outline are not confined by shells: their ring is
                // decided like an unshelled bridge's. Counted per layer.
                size_t shells_elsewhere = 0;
                if (surfaces_by_layer.find(lidx + 1) != surfaces_by_layer.end())
                {
                    for (const auto &surface : surfaces_by_layer.at(lidx + 1))
                    {
                        auto additional_area = diff(surface.new_polys,
                                                    shrink(surface.new_polys,
                                                           surface.region->flow(frSolidInfill).scaled_spacing()));
                        // Reading layer lidx+1's perimeters inside the parallel loop is safe:
                        // perimeters are complete before bridge_over_infill runs and nothing in
                        // this stage writes them. Only fill surfaces are written here, which is
                        // why those are snapshotted above and the perimeters need not be.
                        bool bridge_shelled = has_interlocking_perimeters(surface.region->perimeters());
                        if (bridge_shelled)
                        {
                            Polylines shells;
                            collect_interlocking_polylines(surface.region->perimeters(), shells);
                            const float reach = 1.5f * float(surface.region->flow(frPerimeter).scaled_width());
                            if (intersection_pl(shells, expand(surface.new_polys, reach)).empty())
                            {
                                bridge_shelled = false;
                                ++shells_elsewhere;
                            }
                        }
                        Polygons &target = bridge_shelled ? additional_ensuring_areas_under_shelled_bridges
                                                          : additional_ensuring_areas;
                        target.insert(target.end(), additional_area.begin(), additional_area.end());
                    }
                }
                if (shells_elsewhere > 0)
                {
                    DBG_COUNT("BRIDGE_ANCHOR_SHELLS_ELSEWHERE");
                    dbg_log(DBG_INTERLOCK, layer->print_z, "INTERLOCK",
                            "BRIDGE_ANCHOR_SHELLS_ELSEWHERE layer=%zu n=%zu", lidx, shells_elsewhere);
                }

                for (LayerRegion *region : layer->regions())
                {
                    Surfaces new_surfaces;

                    Polygons near_perimeters = to_polygons(
                        union_safety_offset_ex(to_polygons(region->fill_surfaces().surfaces)));
                    near_perimeters = diff(near_perimeters,
                                           shrink(near_perimeters, region->flow(frSolidInfill).scaled_spacing()));
                    // Rings under shelled bridges are always needed; rings under bridges that reach
                    // the perimeters are needed only when this layer has no shells of its own to
                    // carry them (the fill area already excludes this layer's shell band, so a kept
                    // ring never overlaps the shells).
                    ExPolygons additional_ensuring = intersection_ex(additional_ensuring_areas_under_shelled_bridges,
                                                                     near_perimeters);
                    const bool this_layer_has_shells = has_interlocking_perimeters(region->perimeters());
                    ExPolygons anchors_on_shells = intersection_ex(additional_ensuring_areas, near_perimeters);
                    if (!this_layer_has_shells)
                    {
                        if (region->region().config().interlock_perimeters_enabled && !anchors_on_shells.empty())
                        {
                            DBG_COUNT("BRIDGE_ANCHOR_NO_SHELLS_HERE");
                            dbg_log(DBG_INTERLOCK, layer->print_z, "INTERLOCK",
                                    "BRIDGE_ANCHOR_NO_SHELLS_HERE layer=%zu n=%zu", lidx, anchors_on_shells.size());
                        }
                        append(additional_ensuring, std::move(anchors_on_shells));
                    }
                    else if (!anchors_on_shells.empty())
                    {
                        DBG_COUNT("BRIDGE_ANCHOR_ON_SHELLS");
                        if (debug_enabled(DBG_INTERLOCK))
                        {
                            double cleared = 0.;
                            for (const ExPolygon &ep : anchors_on_shells)
                                cleared += std::abs(ep.area());
                            dbg_log(DBG_INTERLOCK, layer->print_z, "INTERLOCK",
                                    "BRIDGE_ANCHOR_ON_SHELLS layer=%zu cleared=%.4fmm2 kept=%zu", lidx, cleared * 1e-12,
                                    additional_ensuring.size());
                        }
                    }
                    if (this_layer_has_shells && !additional_ensuring.empty())
                    {
                        DBG_COUNT("BRIDGE_ANCHOR_UNDER_SHELLED_BRIDGE");
                        if (debug_enabled(DBG_INTERLOCK))
                        {
                            double kept = 0.;
                            for (const ExPolygon &ep : additional_ensuring)
                                kept += std::abs(ep.area());
                            dbg_log(DBG_INTERLOCK, layer->print_z, "INTERLOCK",
                                    "BRIDGE_ANCHOR_UNDER_SHELLED_BRIDGE layer=%zu n=%zu area=%.4fmm2", lidx,
                                    additional_ensuring.size(), kept * 1e-12);
                        }
                    }

                    // We'll collect the old and new bridge shapes to update stInternal holes
                    ExPolygons old_bridge_shapes;
                    ExPolygons new_bridge_shapes;

                    SurfacesPtr internal_infills = region->m_fill_surfaces.filter_by_type(stInternal);
                    ExPolygons new_internal_infills = diff_ex(internal_infills, cut_from_infill);
                    new_internal_infills = diff_ex(new_internal_infills, additional_ensuring);

                    for (const ExPolygon &ep : new_internal_infills)
                    {
                        new_surfaces.emplace_back(stInternal, ep);
                    }

                    SurfacesPtr internal_solids = region->m_fill_surfaces.filter_by_types(
                        {stInternalSolid, stBridgeAnchor});
                    if (surfaces_by_layer.find(lidx) != surfaces_by_layer.end())
                    {
                        // When interlocking is enabled, use pre-snapshotted solid infill from the layer above
                        const PrintRegionConfig &region_config = region->region().config();
                        ExPolygons solid_above_for_matching;
                        if (region_config.interlock_perimeters_enabled && region->num_interlocking_shells() > 0)
                        {
                            auto it = solid_surfaces_by_layer.find(lidx);
                            if (it != solid_surfaces_by_layer.end())
                                solid_above_for_matching = it->second;
                        }

                        for (const CandidateSurface &cs : surfaces_by_layer.at(lidx))
                        {
                            for (const Surface *surface : internal_solids)
                            {
                                if (cs.original_surface == surface)
                                {
                                    Surface tmp{*surface, {}};
                                    tmp.surface_type = stInternalBridge;
                                    tmp.bridge_angle = cs.bridge_angle;

                                    // If interlocking and we have solid above, intersect the bridge shape with it
                                    ExPolygons bridge_polys_original = union_ex(cs.new_polys);
                                    ExPolygons bridge_polys = bridge_polys_original;
                                    if (!solid_above_for_matching.empty())
                                    {
                                        ExPolygons matched_bridge = intersection_ex(bridge_polys,
                                                                                    solid_above_for_matching);
                                        if (!matched_bridge.empty())
                                        {
                                            // Track old and new bridge shapes for stInternal update
                                            append(old_bridge_shapes, bridge_polys_original);
                                            append(new_bridge_shapes, matched_bridge);
                                            bridge_polys = matched_bridge;
                                        }
                                    }

                                    for (const ExPolygon &ep : bridge_polys)
                                    {
                                        new_surfaces.emplace_back(tmp, ep);
                                    }
                                    break;
                                }
                            }
                        }
                    }

                    // When we changed the bridge shape to match solid above, stInternal still has holes matching the old bridge shape.
                    // We need to update stInternal to have holes matching the NEW bridge shape for clean interlocking edges.
                    if (!old_bridge_shapes.empty() && !new_bridge_shapes.empty())
                    {
                        // Collect updated stInternal surfaces (can't modify while iterating)
                        Surfaces updated_internal_surfaces;

                        for (Surface &surf : new_surfaces)
                        {
                            if (surf.surface_type == stInternal)
                            {
                                try
                                {
                                    // Convert single ExPolygon to ExPolygons for union_ex
                                    ExPolygons surf_as_expolygons;
                                    surf_as_expolygons.push_back(surf.expolygon);

                                    // Add back the old bridge area (fill in old holes)
                                    ExPolygons updated_internal = union_ex(surf_as_expolygons, old_bridge_shapes);
                                    // Subtract the new bridge area (create new clean holes)
                                    updated_internal = diff_ex(updated_internal, new_bridge_shapes);

                                    // Store updated surfaces
                                    if (!updated_internal.empty())
                                    {
                                        for (const ExPolygon &ep : updated_internal)
                                        {
                                            updated_internal_surfaces.emplace_back(stInternal, ep);
                                        }
                                    }
                                }
                                catch (const std::bad_alloc &)
                                {
                                    throw;
                                }
                                catch (...)
                                {
                                    // If geometry operations fail, keep original surface
                                    updated_internal_surfaces.push_back(surf);
                                }
                            }
                            else
                            {
                                // Keep non-stInternal surfaces as-is
                                updated_internal_surfaces.push_back(surf);
                            }
                        }

                        // Replace new_surfaces with updated version
                        if (!updated_internal_surfaces.empty())
                        {
                            new_surfaces = std::move(updated_internal_surfaces);
                        }
                    }

                    // Bridge anchor ring: emit as stBridgeAnchor before unioning
                    // with regular internal solids so the type is preserved.
                    ExPolygons bridge_anchors;
                    if (!additional_ensuring.empty())
                    {
                        bridge_anchors = diff_ex(additional_ensuring, cut_from_infill);
                        bridge_anchors = union_safety_offset_ex(bridge_anchors);
                        for (const ExPolygon &ep : bridge_anchors)
                            new_surfaces.emplace_back(stBridgeAnchor, ep);
                    }

                    ExPolygons new_internal_solids = to_expolygons(internal_solids);
                    new_internal_solids = diff_ex(new_internal_solids, cut_from_infill);
                    if (!bridge_anchors.empty())
                        new_internal_solids = diff_ex(new_internal_solids, bridge_anchors);
                    new_internal_solids = union_safety_offset_ex(new_internal_solids);

                    for (const ExPolygon &ep : new_internal_solids)
                        new_surfaces.emplace_back(stInternalSolid, ep);

#ifdef DEBUG_BRIDGE_OVER_INFILL
                    debug_draw("Aensuring_" + std::to_string(reinterpret_cast<uint64_t>(&region)),
                               to_polylines(additional_ensuring), to_polylines(near_perimeters),
                               to_polylines(to_polygons(internal_infills)), to_polylines(to_polygons(internal_solids)));
                    debug_draw("Aensuring_" + std::to_string(reinterpret_cast<uint64_t>(&region)) + "_new",
                               to_polylines(additional_ensuring), to_polylines(near_perimeters),
                               to_polylines(to_polygons(new_internal_infills)),
                               to_polylines(to_polygons(new_internal_solids)));
#endif

                    region->m_fill_surfaces.remove_types({stInternalSolid, stBridgeAnchor, stInternal});
                    region->m_fill_surfaces.append(new_surfaces);
                }
            } // for lidx
        }); // tbb::parallel_for

    PF_TIMER_STAGE("  bridge: S6 final surface update (parallel)");
    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - End" << log_memory_info();

} // void PrintObject::bridge_over_infill()

static void clamp_exturder_to_default(ConfigOptionInt &opt, size_t num_extruders)
{
    if (opt.value > (int) num_extruders)
        // assign the default extruder
        opt.value = 1;
}

PrintObjectConfig PrintObject::object_config_from_model_object(const PrintObjectConfig &default_object_config,
                                                               const ModelObject &object, size_t num_extruders)
{
    PrintObjectConfig config = default_object_config;
    {
        DynamicPrintConfig src_normalized(object.config.get());
        src_normalized.normalize_fdm();
        // An object's assignment above the printer's count is "default": the print's value stays
        if (src_normalized.erase_extruders_above(num_extruders) > 0)
            DBG_COUNT_LOAD("EXTRUDER_ABOVE_COUNT_AS_DEFAULT");
        config.apply(src_normalized, true);
    }
    // Clamp invalid extruders to the default extruder (with index 1).
    clamp_exturder_to_default(config.support_material_extruder, num_extruders);
    clamp_exturder_to_default(config.support_material_interface_extruder, num_extruders);
    return config;
}

const std::string key_extruder{"extruder"};
static constexpr const std::initializer_list<const std::string_view> keys_extruders{"infill_extruder"sv,
                                                                                    "solid_infill_extruder"sv,
                                                                                    "perimeter_extruder"sv};

// An extruder above the printer's count is "default" as 0 is, so the value comes from the level below
// (a part's from its object's, an object's from the print's), as the GUI shows it
static void apply_to_print_region_config(PrintRegionConfig &out, const DynamicPrintConfig &in, size_t num_extruders)
{
    // 1) Copy the "extruder key to infill_extruder and perimeter_extruder.
    auto *opt_extruder = in.opt<ConfigOptionInt>(key_extruder);
    if (opt_extruder)
    {
        if (int extruder = opt_extruder->value; extruder > int(num_extruders))
            DBG_COUNT_LOAD("EXTRUDER_ABOVE_COUNT_AS_DEFAULT");
        else if (extruder != 0)
        {
            // Not a default extruder.
            out.infill_extruder.value = extruder;
            out.solid_infill_extruder.value = extruder;
            out.perimeter_extruder.value = extruder;
        }
    }
    // 2) Copy the rest of the values.
    for (auto it = in.cbegin(); it != in.cend(); ++it)
        if (it->first != key_extruder)
            if (ConfigOption *my_opt = out.option(it->first, false); my_opt != nullptr)
            {
                if (one_of(it->first, keys_extruders))
                {
                    // Ignore "default" extruders.
                    int extruder = static_cast<const ConfigOptionInt *>(it->second.get())->value;
                    if (extruder > int(num_extruders))
                        DBG_COUNT_LOAD("EXTRUDER_ABOVE_COUNT_AS_DEFAULT");
                    else if (extruder > 0)
                        my_opt->setInt(extruder);
                }
                else
                    my_opt->set(it->second.get());
            }
}

PrintRegionConfig region_config_from_model_volume(const PrintRegionConfig &default_or_parent_region_config,
                                                  const DynamicPrintConfig *layer_range_config,
                                                  const ModelVolume &volume, size_t num_extruders)
{
    PrintRegionConfig config = default_or_parent_region_config;
    if (volume.is_model_part())
    {
        // default_or_parent_region_config contains the Print's PrintRegionConfig.
        // Override with ModelObject's PrintRegionConfig values.
        apply_to_print_region_config(config, volume.get_object()->config.get(), num_extruders);
    }
    else
    {
        // default_or_parent_region_config contains parent PrintRegion config, which already contains ModelVolume's config.
    }
    if (layer_range_config != nullptr)
    {
        // Not applicable to modifiers.
        assert(volume.is_model_part());
        apply_to_print_region_config(config, *layer_range_config, num_extruders);
    }
    apply_to_print_region_config(config, volume.config.get(), num_extruders);
    if (!volume.material_id().empty())
        apply_to_print_region_config(config, volume.material()->config.get(), num_extruders);
    // Clamp invalid extruders to the default extruder (with index 1).
    clamp_exturder_to_default(config.infill_extruder, num_extruders);
    clamp_exturder_to_default(config.perimeter_extruder, num_extruders);
    clamp_exturder_to_default(config.solid_infill_extruder, num_extruders);
    if (config.fill_density.value < 0.00011f)
        // Switch off infill for very low infill rates, which also avoids a division by zero in the infill generator.
        config.fill_density.value = 0;
    else
        config.fill_density.value = std::min(config.fill_density.value, 100.);
    if (config.fuzzy_skin.value != FuzzySkinType::None &&
        !Feature::FuzzySkin::fuzzy_skin_values_reach_minimum(config.fuzzy_skin_point_dist.value,
                                                             config.fuzzy_skin_thickness.value))
        config.fuzzy_skin.value = FuzzySkinType::None;
    return config;
}

void PrintObject::update_slicing_parameters()
{
    if (!m_slicing_params.valid)
    {
        m_slicing_params = SlicingParameters::create_from_config(this->print()->config(), m_config,
                                                                 this->model_object()->max_z(),
                                                                 this->object_extruders(),
                                                                 this->print()->shrinkage_compensation());
    }
}

SlicingParameters PrintObject::slicing_parameters(const DynamicPrintConfig &full_config,
                                                  const ModelObject &model_object, float object_max_z,
                                                  const Vec3d &object_shrinkage_compensation)
{
    PrintConfig print_config;
    PrintObjectConfig object_config;
    PrintRegionConfig default_region_config;
    print_config.apply(full_config, true);
    object_config.apply(full_config, true);
    default_region_config.apply(full_config, true);
    size_t num_extruders = print_config.nozzle_diameter.size();
    object_config = object_config_from_model_object(object_config, model_object, num_extruders);

    std::vector<unsigned int> object_extruders;
    for (const ModelVolume *model_volume : model_object.volumes)
        if (model_volume->is_model_part())
        {
            PrintRegion::collect_object_printing_extruders(
                print_config,
                region_config_from_model_volume(default_region_config, nullptr, *model_volume, num_extruders),
                object_config.brim_type == btPainted || object_config.brim_width > 0., object_extruders);
            for (const std::pair<const t_layer_height_range, ModelConfig> &range_and_config :
                 model_object.layer_config_ranges)
                if (range_and_config.second.has("perimeter_extruder") ||
                    range_and_config.second.has("infill_extruder") ||
                    range_and_config.second.has("solid_infill_extruder"))
                    PrintRegion::collect_object_printing_extruders(
                        print_config,
                        region_config_from_model_volume(default_region_config, &range_and_config.second.get(),
                                                        *model_volume, num_extruders),
                        object_config.brim_type == btPainted || object_config.brim_width > 0., object_extruders);
        }
    sort_remove_duplicates(object_extruders);
    // Extruders that reach the object only through painting are not collected here.

    if (object_max_z <= 0.f)
        object_max_z = (float) model_object.raw_bounding_box().size().z();

    return SlicingParameters::create_from_config(print_config, object_config, object_max_z, object_extruders,
                                                 object_shrinkage_compensation);
}

// returns 0-based indices of extruders used to print the object (without brim, support and other helper extrusions)
std::vector<unsigned int> PrintObject::object_extruders() const
{
    std::vector<unsigned int> extruders;
    extruders.reserve(this->all_regions().size() * 3);
    for (const PrintRegion &region : this->all_regions())
        region.collect_object_printing_extruders(*this->print(), extruders);
    sort_remove_duplicates(extruders);
    return extruders;
}

bool PrintObject::update_layer_height_profile(const ModelObject &model_object,
                                              const SlicingParameters &slicing_parameters,
                                              std::vector<coordf_t> &layer_height_profile)
{
    bool updated = false;

    if (layer_height_profile.empty())
    {
        // use the constructor because the assignement is crashing on ASAN OsX
        layer_height_profile = model_object.layer_height_profile.get();
        // The layer height returned is sampled with high density for the UI layer height painting
        // and smoothing tool to work.
        updated = true;
    }

    // Verify the layer_height_profile.
    if (!layer_height_profile.empty() &&
        // Must not be of even length.
        ((layer_height_profile.size() & 1) != 0 ||
         // Last entry must be at the top of the object.
         std::abs(layer_height_profile[layer_height_profile.size() - 2] -
                  slicing_parameters.object_print_z_uncompensated_max + slicing_parameters.object_print_z_min) > 1e-3 ||
         // A height that is not finite or too small to advance the layers would never reach the top.
         !layer_height_profile_heights_usable(layer_height_profile)))
    {
        // A painted or imported profile that no longer matches the object, or holds a height no layer
        // can print, is replaced by the one derived from the layer ranges.
        DBG_COUNT("LAYER_PROFILE_DISCARDED");
        BOOST_LOG_TRIVIAL(warning) << "Layer height profile of object \"" << model_object.name
                                   << "\" does not match the object and was regenerated from the layer ranges";
        layer_height_profile.clear();
    }

    if (layer_height_profile.empty())
    {
        //layer_height_profile = layer_height_profile_adaptive(slicing_parameters, model_object.layer_config_ranges, model_object.volumes);
        layer_height_profile = layer_height_profile_from_ranges(slicing_parameters, model_object.layer_config_ranges);
        // The layer height profile is already compressed.
        updated = true;
    }
    return updated;
}

void PrintObject::discover_horizontal_shells()
{
    BOOST_LOG_TRIVIAL(trace) << "discover_horizontal_shells()";

    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (size_t i = 0; i < m_layers.size(); ++i)
        {
            m_print->throw_if_canceled();
            Layer *layer = m_layers[i];
            LayerRegion *layerm = layer->regions()[region_id];
            const PrintRegionConfig &region_config = layerm->region().config();

            if (region_config.solid_infill_every_layers.value > 0 && region_config.fill_density.value > 0 &&
                (i % region_config.solid_infill_every_layers) == 0)
            {
                // Insert a solid internal layer. Mark stInternal surfaces as stInternalSolid or stInternalBridge.
                SurfaceType type = (region_config.fill_density == 100 || region_config.solid_infill_every_layers == 1)
                                       ? stInternalSolid
                                       : stInternalBridge;
                for (Surface &surface : layerm->m_fill_surfaces.surfaces)
                    if (surface.surface_type == stInternal)
                        surface.surface_type = type;
            }

            // If ensure_vertical_shell_thickness, then the rest has already been performed by discover_vertical_shells().
            if (region_config.ensure_vertical_shell_thickness.value != EnsureVerticalShellThickness::Disabled)
                continue;

            assert(region_config.ensure_vertical_shell_thickness.value == EnsureVerticalShellThickness::Disabled);

            coordf_t print_z = layer->print_z;
            coordf_t bottom_z = layer->bottom_z();
            for (size_t idx_surface_type = 0; idx_surface_type < 3; ++idx_surface_type)
            {
                m_print->throw_if_canceled();
                SurfaceType type = (idx_surface_type == 0)   ? stTop
                                   : (idx_surface_type == 1) ? stBottom
                                                             : stBottomBridge;
                int num_solid_layers = (type == stTop) ? region_config.top_solid_layers.value
                                                       : region_config.bottom_solid_layers.value;
                if (num_solid_layers == 0)
                    continue;
                // Find slices of current type for current layer.
                // Use slices instead of fill_surfaces, because they also include the perimeter area,
                // which needs to be propagated in shells; we need to grow slices like we did for
                // fill_surfaces though. Using both ungrown slices and grown fill_surfaces will
                // not work in some situations, as there won't be any grown region in the perimeter
                // area (this was seen in a model where the top layer had one extra perimeter, thus
                // its fill_surfaces were thinner than the lower layer's infill), however it's the best
                // solution so far. Growing the external slices by EXTERNAL_INFILL_MARGIN will put
                // too much solid infill inside nearly-vertical slopes.

                // Surfaces including the area of perimeters. Everything, that is visible from the top / bottom
                // (not covered by a layer above / below).
                // This does not contain the areas covered by perimeters!
                Polygons solid;
                for (const Surface &surface : layerm->slices())
                    if (surface.surface_type == type)
                        polygons_append(solid, to_polygons(surface.expolygon));
                // Infill areas (slices without the perimeters).
                for (const Surface &surface : layerm->fill_surfaces())
                    if (surface.surface_type == type)
                        polygons_append(solid, to_polygons(surface.expolygon));
                if (solid.empty())
                    continue;

                // Scatter top / bottom regions to other layers. Scattering process is inherently serial, it is difficult to parallelize without locking.
                for (int n = (type == stTop) ? int(i) - 1 : int(i) + 1;
                     (type == stTop)
                         ? (n >= 0 &&
                            (int(i) - n < num_solid_layers ||
                             print_z - m_layers[n]->print_z < region_config.top_solid_min_thickness.value - EPSILON))
                         : (n < int(m_layers.size()) && (n - int(i) < num_solid_layers ||
                                                         m_layers[n]->bottom_z() - bottom_z <
                                                             region_config.bottom_solid_min_thickness.value - EPSILON));
                     (type == stTop) ? --n : ++n)
                {
                    // Reference to the lower layer of a TOP surface, or an upper layer of a BOTTOM surface.
                    LayerRegion *neighbor_layerm = m_layers[n]->regions()[region_id];

                    // find intersection between neighbor and current layer's surfaces
                    // intersections have contours and holes
                    // we update $solid so that we limit the next neighbor layer to the areas that were
                    // found on this one - in other words, solid shells on one layer (for a given external surface)
                    // are always a subset of the shells found on the previous shell layer
                    // this approach allows for DWIM in hollow sloping vases, where we want bottom
                    // shells to be generated in the base but not in the walls (where there are many
                    // narrow bottom surfaces): reassigning $solid will consider the 'shadow' of the
                    // upper perimeter as an obstacle and shell will not be propagated to more upper layers
                    // Only internal and internal solid neighbours count here; an internal bridge area does
                    // not carry the shell further.
                    Polygons new_internal_solid;
                    {
                        Polygons internal;
                        for (const Surface &surface : neighbor_layerm->fill_surfaces())
                            if (surface.surface_type == stInternal || surface.surface_type == stInternalSolid)
                                polygons_append(internal, to_polygons(surface.expolygon));
                        new_internal_solid = intersection(solid, internal, ApplySafetyOffset::Yes);
                    }
                    if (new_internal_solid.empty())
                    {
                        // No internal solid needed on this layer. In order to decide whether to continue
                        // searching on the next neighbor (thus enforcing the configured number of solid
                        // layers, use different strategies according to configured infill density:
                        if (region_config.fill_density.value == 0 ||
                            region_config.ensure_vertical_shell_thickness.value ==
                                EnsureVerticalShellThickness::Disabled)
                        {
                            // If user expects the object to be void (for example a hollow sloping vase),
                            // don't continue the search. In this case, we only generate the external solid
                            // shell if the object would otherwise show a hole (gap between perimeters of
                            // the two layers), and internal solid shells are a subset of the shells found
                            // on each previous layer.
                            goto EXTERNAL;
                        }
                        else
                        {
                            // If we have internal infill, we can generate internal solid shells freely.
                            continue;
                        }
                    }

                    const float factor = (region_config.fill_density.value == 0) ? 1.f : 0.5f;
                    if (factor > 0.0f)
                    {
                        // if we're printing a hollow object we discard any solid shell thinner
                        // than a perimeter width, since it's probably just crossing a sloping wall
                        // and it's not wanted in a hollow print even if it would make sense when
                        // obeying the solid shell count option strictly (DWIM!)

                        // Also use the same strategy if the user has selected to reduce
                        // the amount of solid infill on walls. However reduce the margin to 20% overhang
                        // as we want to generate infill on sloped vertical surfaces but still keep a small amount of
                        // filtering. This is an arbitrary value to make this option safe
                        // by ensuring that top surfaces, especially slanted ones dont go **completely** unsupported
                        // especially when using single perimeter top layers.
                        float margin = float(neighbor_layerm->flow(frExternalPerimeter).scaled_width()) * factor;
                        Polygons too_narrow = diff(new_internal_solid,
                                                   opening(new_internal_solid, margin, margin + ClipperSafetyOffset,
                                                           JoinType::Miter, 5));
                        // Trim the regularized region by the original region.
                        // Only update new_internal_solid (this layer's classification), not solid
                        // (the propagation source). Propagating erosion causes edge gaps on flat
                        // bottom/top solid layers where each iteration accumulates slivers removed
                        // by the too_narrow filter. The intersection(solid, internal) above already
                        // constrains each layer's solid to its actual fill area.
                        if (!too_narrow.empty())
                            new_internal_solid = diff(new_internal_solid, too_narrow);
                    }

                    // make sure the new internal solid is wide enough, as it might get collapsed
                    // when spacing is added in Fill.pm
                    {
                        // Without this widening the bottom solid layers break up into slivers.
                        float margin = layerm->flow(frSolidInfill).scaled_width(); // require at least this size
                        // we use a higher miterLimit here to handle areas with acute angles
                        // in those cases, the default miterLimit would cut the corner and we'd
                        // get a triangle in $too_narrow; if we grow it below then the shell
                        // would have a different shape from the external surface and we'd still
                        // have the same angle, so the next shell would be grown even more and so on.
                        Polygons too_narrow = diff(new_internal_solid,
                                                   opening(new_internal_solid, margin, margin + ClipperSafetyOffset,
                                                           JoinType::Miter, 5));
                        if (!too_narrow.empty())
                        {
                            // grow the collapsing parts and add the extra area to  the neighbor layer
                            // as well as to our original surfaces so that we support this
                            // additional area in the next shell too
                            // make sure our grown surfaces don't exceed the fill area
                            Polygons internal;
                            for (const Surface &surface : neighbor_layerm->fill_surfaces())
                                if (surface.is_internal() && !surface.is_bridge())
                                    polygons_append(internal, to_polygons(surface.expolygon));
                            polygons_append(
                                new_internal_solid,
                                intersection(expand(too_narrow, +margin),
                                             // Discard bridges as they are grown for anchoring and we can't
                                             // remove such anchors. (This may happen when a bridge is being
                                             // anchored onto a wall where little space remains after the bridge
                                             // is grown, and that little space is an internal solid shell so
                                             // it triggers this too_narrow logic.)
                                             internal));
                            // Fix for contact surface detection
                            // solid = new_internal_solid;
                        }
                    }

                    // internal-solid are the union of the existing internal-solid surfaces
                    // and new ones
                    SurfaceCollection backup = std::move(neighbor_layerm->m_fill_surfaces);
                    polygons_append(new_internal_solid, to_polygons(backup.filter_by_type(stInternalSolid)));
                    ExPolygons internal_solid = union_ex(new_internal_solid);
                    // assign new internal-solid surfaces to layer
                    neighbor_layerm->m_fill_surfaces.set(internal_solid, stInternalSolid);
                    // subtract intersections from layer surfaces to get resulting internal surfaces
                    Polygons polygons_internal = to_polygons(std::move(internal_solid));
                    ExPolygons internal = diff_ex(backup.filter_by_type(stInternal), polygons_internal,
                                                  ApplySafetyOffset::Yes);
                    // assign resulting internal surfaces to layer
                    neighbor_layerm->m_fill_surfaces.append(internal, stInternal);
                    polygons_append(polygons_internal, to_polygons(std::move(internal)));
                    // assign top and bottom surfaces to layer
                    backup.keep_types({stTop, stBottom, stBottomBridge});
                    std::vector<SurfacesPtr> top_bottom_groups;
                    backup.group(&top_bottom_groups);
                    for (SurfacesPtr &group : top_bottom_groups)
                        neighbor_layerm->m_fill_surfaces.append(
                            diff_ex(group, polygons_internal),
                            // Use an existing surface as a template, it carries the bridge angle etc.
                            *group.front());
                }
            EXTERNAL:;
            } // foreach type (stTop, stBottom, stBottomBridge)
        } // for each layer
    } // for each region

#ifdef PREFLIGHT_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        for (const Layer *layer : m_layers)
        {
            const LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("5_discover_horizontal_shells");
            layerm->export_region_fill_surfaces_to_svg_debug("5_discover_horizontal_shells");
        } // for each layer
    } // for each region
#endif /* PREFLIGHT_DEBUG_SLICE_PROCESSING */
} // void PrintObject::discover_horizontal_shells()

// combine fill surfaces across layers to honor the "infill every N layers" option
// Idempotence of this method is guaranteed by the fact that we don't remove things from
// fill_surfaces but we only turn them into VOID surfaces, thus preserving the boundaries.
void PrintObject::combine_infill()
{
    // Work on each region separately.
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
    {
        const PrintRegion &region = this->printing_region(region_id);
        const size_t combine_infill_every_n_layers = region.config().infill_every_layers.value;
        const bool automatic_infill_combination = region.config().automatic_infill_combination;
        const bool enable_combine_infill = automatic_infill_combination || combine_infill_every_n_layers >= 2;

        if (!enable_combine_infill || region.config().fill_density == 0.)
        {
            continue;
        }

        // Limit the number of combined layers to the maximum height allowed by this regions' nozzle.
        // The combined height is capped by the nozzle diameter, not by the printer's max_layer_height.
        const double nozzle_diameter =
            std::min(this->print()->config().nozzle_diameter.get_at(region.config().infill_extruder.value - 1),
                     this->print()->config().nozzle_diameter.get_at(region.config().solid_infill_extruder.value - 1));

        const double automatic_infill_combination_max_layer_height =
            region.config().automatic_infill_combination_max_layer_height.get_abs_value(nozzle_diameter);
        const double max_combine_layer_height = automatic_infill_combination
                                                    ? std::min(automatic_infill_combination_max_layer_height,
                                                               nozzle_diameter)
                                                    : nozzle_diameter;

        // define the combinations
        std::vector<size_t> combine(m_layers.size(), 0);
        {
            double current_height = 0.;
            size_t num_layers = 0;
            for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++layer_idx)
            {
                m_print->throw_if_canceled();
                const Layer &layer = *m_layers[layer_idx];
                if (layer.id() == 0)
                    // Skip first print layer (which may not be first layer in array because of raft).
                    continue;

                // Check whether the combination of this layer with the lower layers' buffer
                // would exceed max layer height or max combined layer count.
                if (current_height + layer.height >= max_combine_layer_height + EPSILON ||
                    (!automatic_infill_combination && num_layers >= combine_infill_every_n_layers))
                {
                    // Append combination to lower layer.
                    combine[layer_idx - 1] = num_layers;
                    current_height = 0.;
                    num_layers = 0;
                }

                current_height += layer.height;
                ++num_layers;
            }

            // Append lower layers (if any) to uppermost layer.
            combine[m_layers.size() - 1] = num_layers;
        }

        // loop through layers to which we have assigned layers to combine
        for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++layer_idx)
        {
            m_print->throw_if_canceled();
            size_t num_layers = combine[layer_idx];
            if (num_layers <= 1)
                continue;
            // Get all the LayerRegion objects to be combined.
            std::vector<LayerRegion *> layerms;
            layerms.reserve(num_layers);
            for (size_t i = layer_idx + 1 - num_layers; i <= layer_idx; ++i)
                layerms.emplace_back(m_layers[i]->regions()[region_id]);
            // We need to perform a multi-layer intersection, so let's split it in pairs.
            // Initialize the intersection with the candidates of the lowest layer.
            ExPolygons intersection = to_expolygons(layerms.front()->fill_surfaces().filter_by_type(stInternal));
            // Start looping from the second layer and intersect the current intersection with it.
            for (size_t i = 1; i < layerms.size(); ++i)
                intersection = intersection_ex(layerms[i]->fill_surfaces().filter_by_type(stInternal), intersection);
            double area_threshold = layerms.front()->infill_area_threshold();
            if (!intersection.empty() && area_threshold > 0.)
                intersection.erase(std::remove_if(intersection.begin(), intersection.end(),
                                                  [area_threshold](const ExPolygon &expoly)
                                                  { return expoly.area() <= area_threshold; }),
                                   intersection.end());
            if (intersection.empty())
                continue;
            //            Luminary::debugf "  combining %d %s regions from layers %d-%d\n",
            //                scalar(@$intersection),
            //                ($type == stInternal ? 'internal' : 'internal-solid'),
            //                $layer_idx-($every-1), $layer_idx;
            // intersection now contains the regions that can be combined across the full amount of layers,
            // so let's remove those areas from all layers.
            Polygons intersection_with_clearance;
            intersection_with_clearance.reserve(intersection.size());
            float clearance_offset = 0.5f * layerms.back()->flow(frPerimeter).scaled_width() +
                                     // Because fill areas for rectilinear and honeycomb are grown
                                     // later to overlap perimeters, we need to counteract that too.
                                     ((region.config().fill_pattern == ipRectilinear ||
                                       region.config().fill_pattern == ipMonotonic ||
                                       region.config().fill_pattern == ipGrid ||
                                       region.config().fill_pattern == ipLine ||
                                       region.config().fill_pattern == ipHoneycomb)
                                          ? 1.5f
                                          : 0.5f) *
                                         layerms.back()->flow(frSolidInfill).scaled_width();
            for (ExPolygon &expoly : intersection)
                polygons_append(intersection_with_clearance, offset(expoly, clearance_offset));
            for (LayerRegion *layerm : layerms)
            {
                Polygons internal = to_polygons(std::move(layerm->fill_surfaces().filter_by_type(stInternal)));
                layerm->m_fill_surfaces.remove_type(stInternal);
                layerm->m_fill_surfaces.append(diff_ex(internal, intersection_with_clearance), stInternal);
                if (layerm == layerms.back())
                {
                    // Apply surfaces back with adjusted depth to the uppermost layer.
                    Surface templ(stInternal, ExPolygon());
                    templ.thickness = 0.;
                    for (LayerRegion *layerm2 : layerms)
                        templ.thickness += layerm2->layer()->height;
                    templ.thickness_layers = (unsigned short) layerms.size();
                    layerm->m_fill_surfaces.append(intersection, templ);
                }
                else
                {
                    // Save void surfaces.
                    layerm->m_fill_surfaces.append(intersection_ex(internal, intersection_with_clearance),
                                                   stInternalVoid);
                }
            }
        }
    }
} // void PrintObject::combine_infill()

// Centerlines of the extrusions, nested collections included. A multi-path gives one polyline per
// sub-path: after a clip its sub-paths may not continue each other.
static void collect_extrusion_lines(const ExtrusionEntitiesPtr &entities, Polylines &out)
{
    for (const ExtrusionEntity *entity : entities)
    {
        if (entity->is_collection())
        {
            collect_extrusion_lines(static_cast<const ExtrusionEntityCollection *>(entity)->entities, out);
        }
        else if (const ExtrusionMultiPath *multipath = dynamic_cast<const ExtrusionMultiPath *>(entity))
        {
            for (const ExtrusionPath &path : multipath->paths)
                path.collect_polylines(out);
        }
        else
        {
            entity->collect_polylines(out);
        }
    }
}

// Run after the last pass of an object with more than one support pass, while the support layers
// are still in the order the passes installed them. Settles the sparse base of an earlier pass
// against what the later passes print in the same place, in two steps.
// First, a layer of an earlier pass that recorded a sparse base gives way to what the later passes
// print over its z span other than base: their contacts and interfaces there are claimed, except
// where the earlier layer prints something other than sparse base. The earlier layer's extrusions
// are clipped by the claimed region, and its islands, its sparse base and the region its lines
// were drawn in lose it.
// Then every layer of a later pass is welded to one layer of an earlier pass that has a sparse
// base: its base paths are cut where they enter what that layer prints, and each cut end runs on
// to the first line of that layer. The sparse base keeps its lines, and the later base prints
// outside it and ends on them. The later layer's islands stay as they are.
// Where the two layers share a print z, the pieces kept of cut wall loops are then spliced into
// the earlier layer's base paths: a base path runs to the joint, round the piece and on as one
// extrusion, and the piece leaves the later layer. A piece that cannot be spliced stays in the
// later layer and prints as an extrusion of its own. A third pass's layer is welded to the earlier
// layer as the splice left it.
// pass_begins[i] is the index of the first layer pass i installed; a pass that installed nothing
// has the same begin as the next pass.
void PrintObject::settle_sparse_support_bases(const std::vector<size_t> &pass_begins)
{
    const coord_t fuse = FFFTreeSupport::tree_base_fuse;
    const size_t num_layers = m_support_layers.size();
    const bool dbg = debug_enabled(DBG_SUPPORT);
    // Serial, in installation order: deterministic. The last pass has no later pass to give way to.
    for (size_t pass = 0; pass + 1 < pass_begins.size(); ++pass)
    {
        const size_t later_begin = std::min(pass_begins[pass + 1], num_layers);
        for (size_t idx = pass_begins[pass]; idx < later_begin; ++idx)
        {
            // Between two layers no entity list is half rebuilt.
            m_print->throw_if_canceled();
            SupportLayer *earlier = m_support_layers[idx];
            if (earlier == nullptr || earlier->sparse_base_islands.empty())
                continue;

            // What every later pass's layer whose z span intersects this layer's prints other than
            // base. The same print z is the common case; a layer off the grid on either side
            // counts too.
            Polygons later;
            size_t later_layers = 0;
            bool same_z = false;
            for (size_t k = later_begin; k < num_layers; ++k)
            {
                const SupportLayer *l = m_support_layers[k];
                if (l == nullptr || l->interface_islands.empty() || l->print_z <= earlier->bottom_z() + EPSILON ||
                    l->bottom_z() >= earlier->print_z - EPSILON)
                    continue;
                polygons_append(later, l->interface_islands);
                ++later_layers;
                same_z = same_z || std::abs(l->print_z - earlier->print_z) < EPSILON;
            }
            if (later.empty())
                continue;

            // Only what the later passes print over this layer's footprint can take from it: its
            // islands and the region its sparse base was drawn in, grown by the fuse distance. A
            // layer the later passes print nothing over keeps its extrusions as they are.
            const Polygons footprint = offset(union_ex(earlier->support_islands, earlier->sparse_base_filled),
                                              float(fuse));
            later = intersection(later, footprint);
            if (later.empty())
                continue;

            const ExPolygons claimed = FFFSupport::sparse_base_claim(earlier->support_islands,
                                                                     earlier->sparse_base_islands, later, fuse);
            if (claimed.empty())
                continue;

            const double len_before = FFFSupport::extrusion_entities_length_mm(earlier->support_fills.entities);
            const double area_before = dbg ? area(earlier->support_islands) : 0.;
            FFFSupport::clip_extrusion_entities(earlier->support_fills.entities, claimed);
            earlier->support_islands = diff_ex(earlier->support_islands, claimed);
            earlier->support_islands_bboxes.clear();
            earlier->support_islands_bboxes.reserve(earlier->support_islands.size());
            for (const ExPolygon &expoly : earlier->support_islands)
                earlier->support_islands_bboxes.emplace_back(get_extents(expoly).inflated(SCALED_EPSILON));
            earlier->sparse_base_islands = diff_ex(earlier->sparse_base_islands, claimed);
            earlier->sparse_base_filled = diff_ex(earlier->sparse_base_filled, claimed);

            // A layer that lost extrusion to a contact or interface of a later pass. Off the grid:
            // no claiming layer shares its print z, so the layer merge would not have paired the
            // two.
            const double yielded_len = len_before -
                                       FFFSupport::extrusion_entities_length_mm(earlier->support_fills.entities);
            if (yielded_len > 0.01)
            {
                DBG_COUNT("SUPPORT_BASE_YIELDED");
                if (!same_z)
                    DBG_COUNT("SUPPORT_BASE_YIELDED_OFF_GRID");
                if (dbg)
                    dbg_log(DBG_SUPPORT, earlier->print_z, "SUPPORT-YIELD",
                            "later_layers=%zu same_z=%d area=%.2f yielded_len=%.1f", later_layers, int(same_z),
                            (area_before - area(earlier->support_islands)) * SCALING_FACTOR * SCALING_FACTOR,
                            yielded_len);
            }
        }
    }

    // Serial, in installation order: deterministic. The first pass has no earlier pass to be
    // welded to.
    for (size_t pass = 1; pass < pass_begins.size(); ++pass)
    {
        const size_t pass_begin = std::min(pass_begins[pass], num_layers);
        const size_t pass_end = pass + 1 < pass_begins.size() ? std::min(pass_begins[pass + 1], num_layers)
                                                              : num_layers;
        for (size_t idx = pass_begin; idx < pass_end; ++idx)
        {
            // Between two layers no entity list is half rebuilt.
            m_print->throw_if_canceled();
            SupportLayer *later = m_support_layers[idx];
            if (later == nullptr || later->support_fills.empty())
                continue;

            // The one earlier layer this layer is welded to: among the earlier passes' layers with
            // a sparse base whose z span intersects this layer's, the one that overlaps it the
            // most in z. A tie goes to the layer that shares this layer's print z, then to the
            // one installed first.
            SupportLayer *block = nullptr;
            double block_overlap = 0.;
            bool same_z = false;
            for (size_t k = 0; k < pass_begin; ++k)
            {
                SupportLayer *e = m_support_layers[k];
                if (e == nullptr || e->sparse_base_islands.empty() || later->print_z <= e->bottom_z() + EPSILON ||
                    later->bottom_z() >= e->print_z - EPSILON)
                    continue;
                const double overlap = std::min(later->print_z, e->print_z) -
                                       std::max(later->bottom_z(), e->bottom_z());
                const bool e_same_z = std::abs(e->print_z - later->print_z) < EPSILON;
                if (block == nullptr || overlap > block_overlap + EPSILON ||
                    (overlap > block_overlap - EPSILON && e_same_z && !same_z))
                {
                    block = e;
                    block_overlap = overlap;
                    same_z = e_same_z;
                }
            }
            if (block == nullptr)
                continue;

            // The block is everything the earlier layer prints, so a base path that leaves the
            // sparse base into a contact or interface of that layer is still inside. Its lines are
            // all of that layer's extrusions. The guard is the sparse base shrunk by the fuse
            // distance, so an interface that only touches its outline is not counted.
            const ExPolygons region = union_ex(block->sparse_base_filled, block->support_islands);
            Polylines lines;
            collect_extrusion_lines(block->support_fills.entities, lines);
            FFFSupport::BlockWeldTotals totals;
            // The kept pieces of this layer's cut wall loops.
            std::vector<FFFSupport::WeldPiece> loop_pieces;
            FFFSupport::weld_extrusion_entities(later->support_fills.entities, region, lines,
                                                offset_ex(block->sparse_base_islands, -float(fuse)),
                                                FFFSupport::support_weld_reach, totals, &loop_pieces);

            if (totals.paths_cut > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_CUT", totals.paths_cut);
            if (totals.paths_dropped > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_DROPPED", totals.paths_dropped);
            // Cut base paths that were not wall loops: their pieces print as extrusions of their own.
            if (totals.open_cut > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_OPEN_CUT", totals.open_cut);
            // Cut ends left at the block's outline with no line of the block in reach.
            if (totals.no_line > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_NO_LINE", totals.no_line);
            // Kept pieces left out for being shorter than their path is wide.
            if (totals.slivers > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_SLIVERS", totals.slivers);
            // An interface inside the block's sparse base: the first step did not clear it.
            if (totals.interface_in_block > 0)
                DBG_COUNT_ADD("SUPPORT_WELD_INTERFACE_IN_BLOCK", totals.interface_in_block);
            // Off the grid: the two layers share a z span and no print z.
            const bool changed = totals.paths_cut + totals.paths_dropped > 0;
            if (changed && !same_z)
                DBG_COUNT("SUPPORT_WELD_OFF_GRID");
            if (dbg && (changed || totals.interface_in_block > 0))
                dbg_log(DBG_SUPPORT, later->print_z, "SUPPORT-WELD",
                        "block_z=%.3f cut=%zu dropped=%zu ends=%zu joined=%zu through=%zu no_line=%zu slivers=%zu "
                        "interface_in_block=%zu len_before=%.1f len_after=%.1f open_cut=%zu",
                        block->print_z, totals.paths_cut, totals.paths_dropped, totals.cut_ends, totals.joined,
                        totals.through, totals.no_line, totals.slivers, totals.interface_in_block,
                        totals.length_before_mm, totals.length_after_mm, totals.open_cut);

            if (loop_pieces.empty())
                continue;

            // The pieces move into the earlier layer's paths only when the two layers share a print
            // z: a piece moved into a layer at another z would print at that z. They stay out of
            // what the layer merge clips this layer by, the earlier layer's islands other than its
            // sparse base.
            FFFSupport::BlockSpliceTotals splice;
            if (same_z)
            {
                FFFSupport::splice_extrusion_entities(
                    block->support_fills.entities, later->support_fills.entities, loop_pieces,
                    block->sparse_base_filled,
                    union_ex(FFFSupport::support_exclusion(block->support_islands, block->sparse_base_islands, fuse)),
                    fuse, splice);
            }
            else
            {
                splice.pieces = loop_pieces.size();
                splice.left = loop_pieces.size();
                DBG_COUNT_ADD("SUPPORT_SPLICE_OFF_GRID", loop_pieces.size());
            }

            if (splice.spliced > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_SPLICED", splice.spliced);
            if (splice.nested > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_NESTED", splice.nested);
            if (splice.bridged > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_BRIDGED", splice.bridged);
            if (splice.tailed > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_TAILED", splice.tailed);
            if (splice.kept_apart > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_KEPT_APART", splice.kept_apart);
            // Block path the splice left unprinted on this layer, to the nearest whole mm.
            const long long edge_dropped = std::llround(splice.edge_dropped_mm);
            if (edge_dropped > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_EDGE_DROPPED_MM", edge_dropped);
            // Pieces of cut wall loops that print as extrusions of their own, whatever the reason.
            if (splice.left > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_LEFT", splice.left);
            // Strokes that were not built because their parts did not meet.
            if (splice.broken > 0)
                DBG_COUNT_ADD("SUPPORT_SPLICE_BROKEN", splice.broken);
            if (dbg)
                dbg_log(DBG_SUPPORT, later->print_z, "SUPPORT-SPLICE",
                        "block_z=%.3f pieces=%zu spliced=%zu nested=%zu bridged=%zu tailed=%zu kept_apart=%zu "
                        "left=%zu broken=%zu edge_dropped=%.1f",
                        block->print_z, splice.pieces, splice.spliced, splice.nested, splice.bridged, splice.tailed,
                        splice.kept_apart, splice.left, splice.broken, splice.edge_dropped_mm);
        }
    }
}

// After running both Snug/Grid and Organic generators, support layers may exist at the same
// print_z height. This function merges them by unioning geometry and clipping overlapping toolpaths.
void PrintObject::merge_duplicate_support_layers()
{
    if (m_support_layers.size() < 2)
        return;

    // Sort the support layers by print_z. Layers whose print_z lie within EPSILON of each other keep
    // the order they were installed in: the earliest pass's layer comes first and is the "base" when
    // merging.
    {
        std::vector<coordf_t> print_zs;
        print_zs.reserve(m_support_layers.size());
        for (const SupportLayer *layer : m_support_layers)
            print_zs.emplace_back(layer->print_z);
        SupportLayerPtrs sorted;
        sorted.reserve(m_support_layers.size());
        for (const size_t idx : FFFSupport::support_layer_merge_order(print_zs))
            sorted.emplace_back(m_support_layers[idx]);
        m_support_layers = std::move(sorted);
    }

    // Find and merge layers with same print_z (within EPSILON)
    SupportLayerPtrs merged_layers;
    merged_layers.reserve(m_support_layers.size());

    size_t i = 0;
    while (i < m_support_layers.size())
    {
        SupportLayer *base_layer = m_support_layers[i];
        size_t j = i + 1;
        // Extrusion length the clip removed from the layers merged into base_layer, mm.
        double clipped_len = 0.;

        // Find all layers with the same print_z
        while (j < m_support_layers.size() && std::abs(m_support_layers[j]->print_z - base_layer->print_z) < EPSILON)
        {
            SupportLayer *dup_layer = m_support_layers[j];

            // Before appending fills from duplicate layer, clip them by base layer's islands.
            // This prevents duplicate extrusions when both layers have fills in overlapping areas.
            if (!dup_layer->support_fills.empty())
            {
                if (!base_layer->support_islands.empty())
                {
                    // Clip dup_layer fills by base_layer islands to remove overlapping extrusions.
                    // The sparse base of base_layer is left out of them: the base paths of a later
                    // pass are cut at it before the merge and end on its lines.
                    const double len_before = FFFSupport::extrusion_entities_length_mm(
                        dup_layer->support_fills.entities);
                    if (base_layer->sparse_base_islands.empty())
                        FFFSupport::clip_extrusion_entities(dup_layer->support_fills.entities,
                                                            base_layer->support_islands);
                    else
                        FFFSupport::clip_extrusion_entities(
                            dup_layer->support_fills.entities,
                            union_ex(FFFSupport::support_exclusion(base_layer->support_islands,
                                                                   base_layer->sparse_base_islands,
                                                                   FFFTreeSupport::tree_base_fuse)));
                    clipped_len += len_before -
                                   FFFSupport::extrusion_entities_length_mm(dup_layer->support_fills.entities);
                }
                // Only append if there's anything left after clipping
                if (!dup_layer->support_fills.empty())
                {
                    base_layer->support_fills.append(std::move(dup_layer->support_fills.entities));
                }
                dup_layer->support_fills.entities.clear();
            }
            if (!dup_layer->support_islands.empty())
            {
                append(base_layer->support_islands, dup_layer->support_islands);
                base_layer->support_islands = union_ex(base_layer->support_islands);
                dup_layer->support_islands.clear();
            }
            // The merged layer keeps the sparse base both layers recorded, the regions its lines
            // were drawn in, and what both layers print other than base.
            append(base_layer->sparse_base_islands, dup_layer->sparse_base_islands);
            append(base_layer->sparse_base_filled, dup_layer->sparse_base_filled);
            append(base_layer->interface_islands, dup_layer->interface_islands);

            // Recalculate bounding boxes for the unioned islands
            base_layer->support_islands_bboxes.clear();
            base_layer->support_islands_bboxes.reserve(base_layer->support_islands.size());
            for (const ExPolygon &expoly : base_layer->support_islands)
            {
                base_layer->support_islands_bboxes.emplace_back(get_extents(expoly).inflated(SCALED_EPSILON));
            }

            // Delete the duplicate layer
            delete dup_layer;
            m_support_layers[j] = nullptr;

            j++;
        }

        // A layer where a later pass's extrusions ran over an earlier pass's islands.
        if (clipped_len > 0.01)
        {
            DBG_COUNT("SUPPORT_MERGE_CLIPPED");
            dbg_log(DBG_SUPPORT, base_layer->print_z, "SUPPORT-MERGE", "clipped_len=%.1f", clipped_len);
        }

        merged_layers.push_back(base_layer);
        i = j;
    }

    // Replace the support layers vector with merged result
    m_support_layers = std::move(merged_layers);

    // Reassign sequential IDs to all layers - critical for downstream code that
    // may use layer IDs to size arrays or index into data structures
    for (size_t idx = 0; idx < m_support_layers.size(); ++idx)
    {
        m_support_layers[idx]->set_id(idx);
    }
}

void PrintObject::_generate_support_material()
{
    PF_TIMER_RESET();

    // Painted regions are the MASTER - they determine support style, not the UI setting
    bool has_snug_paint = this->has_snug_enforcers();
    bool has_grid_paint = this->has_grid_enforcers();
    bool has_organic_paint = this->has_organic_enforcers();
    bool has_baobab_paint = this->has_baobab_enforcers();

    // An edit compared while this step runs reads the object's own style and automatic supports from
    // here, not the values the passes below write over them. Declared before every guard that puts
    // them back, so it outlives them.
    const FFFSupport::SupportOwnSettingsScope own_settings_scope(*this);

    // Each enforcer type is processed with its native style in fill_contact_layer(). The style is
    // forced only when a single type is painted, for the non-enforcer regions, and the override has
    // to happen before global_organic is calculated.
    SupportMaterialStyle original_style = m_config.support_material_style.value;

    // Restores the original style on every exit, including a cancel or error thrown mid-pass.
    struct StyleRestore
    {
        SupportMaterialStyle &style;
        const SupportMaterialStyle original;
        ~StyleRestore() { style = original; }
    } style_restore{const_cast<PrintObjectConfig &>(m_config).support_material_style.value, original_style};

    // The regions the passes record on the support layers are read only while the passes of this
    // object run. They are cleared on every exit, including a cancel or error thrown mid-pass.
    struct RecordedRegionsClear
    {
        SupportLayerPtrs &layers;
        ~RecordedRegionsClear()
        {
            for (SupportLayer *layer : layers)
                if (layer != nullptr)
                {
                    layer->tree_base_islands.clear();
                    layer->sparse_base_islands.clear();
                    layer->sparse_base_filled.clear();
                    layer->interface_islands.clear();
                    layer->raft_filled.clear();
                }
        }
    } recorded_regions_clear{m_support_layers};

    // Baobab work exists when painted or when it is the auto style. On a multi-type object
    // it runs as the last engine pass, avoiding every support built before it.
    const bool wants_baobab = has_baobab_paint || original_style == smsBaobab;

    // An object with a raft leaves here with at least one support layer below its first layer that
    // prints something; when it does not, the pass that ran is logged and counted.
    auto count_missing_raft = [this](const char *pass)
    {
        if (!this->has_raft())
            return;
        size_t raft_layers_printed = 0;
        for (const SupportLayer *sl : m_support_layers)
            if (sl != nullptr && sl->print_z < m_slicing_params.object_print_z_min + EPSILON && sl->has_extrusions())
                ++raft_layers_printed;
        if (raft_layers_printed == 0)
        {
            DBG_COUNT("SUPPORT_RAFT_MISSING");
            dbg_log(DBG_SUPPORT, 0., "SUPPORT-RAFT", "missing pass=%s raft_layers=%zu support_layers=%zu", pass,
                    m_slicing_params.raft_layers(), m_support_layers.size());
        }
    };

    // Pure Baobab (no foreign support paint): a single tree pass. The style reads Baobab for
    // the duration of the run - the tree pipeline treats it as organic-like wherever it
    // branches on style - so is_baobab_object() holds under the rewrite for paint- and
    // style-triggered objects alike.
    if (this->has_support() && wants_baobab && !has_snug_paint && !has_grid_paint && !has_organic_paint)
    {
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsBaobab;
        fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }), {},
                                  /* record_regions */ false);
        PF_TIMER_STAGE("support: baobab generate (total)");
        count_missing_raft("baobab");
        return;
    }

    // Foreign support paint is present (or a raft-only object): the classic branches below
    // know the Baobab style only as organic-like, and a raft-only Baobab object gets the raft
    // of an Organic one. wants_baobab remembers the intent; the Baobab pass re-pins smsBaobab
    // when its turn comes. style_restore restores the original style on exit.
    if (m_config.support_material_style.value == smsBaobab)
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsOrganic;

    if (has_grid_paint && !has_snug_paint && !has_organic_paint)
    {
        // Only Grid painted - force Grid style for auto-detected overhangs too
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsGrid;
    }
    else if (has_snug_paint && !has_grid_paint && !has_organic_paint)
    {
        // Only Snug painted - force Snug style for auto-detected overhangs too
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsSnug;
    }
    else if (has_snug_paint && has_grid_paint && !has_organic_paint)
    {
        // Both Snug and Grid painted - each enforcer region uses its native style
        // Use Snug for auto-detected overhangs (more conservative default)
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsSnug;
    }
    else if ((has_snug_paint || has_grid_paint) && has_organic_paint)
    {
        // Mixed Snug/Grid with Organic - force non-organic style for PrintObjectSupportMaterial
        // Organic is handled separately by TreeSupport after snug/grid generation
        // Use Grid if grid is painted, otherwise Snug (both have proper infill)
        const_cast<PrintObjectConfig &>(m_config).support_material_style.value = has_grid_paint ? smsGrid : smsSnug;
    }

    // Calculate global_organic AFTER style override so painted regions take precedence
    bool global_organic = (m_config.support_material_style == smsOrganic);

    PF_TIMER_STAGE("support: style detection + override");

    // Supports already generated, bucketed onto the support layer grid: the consuming pass
    // indexes these with raft-inclusive support layer indices, so each support layer lands
    // in every grid slot its z span covers instead of being matched to an object layer it may
    // not share a height with. A later tree pass subtracts these from the layers it assembles
    // so nothing extrudes twice. The sparse base of an earlier layer is left out: a later pass
    // draws its base whole over it, and that base is cut at the earlier layer's lines before the
    // layers are merged.
    auto collect_prior_supports = [this]()
    {
        const std::vector<coordf_t> grid = generate_support_layer_zs(m_slicing_params);
        const size_t num_raft = m_slicing_params.raft_layers();
        std::vector<Polygons> out(grid.size() + num_raft);
        size_t dbg_layers = 0, dbg_raft_skipped = 0, dbg_slots = 0;
        for (const SupportLayer *sl : this->support_layers())
        {
            if (sl == nullptr || sl->support_islands.empty())
                continue;
            // Raft layers below the object are not exclusions; the tree pass builds above them.
            if (sl->print_z < m_slicing_params.object_print_z_min + EPSILON)
            {
                ++dbg_raft_skipped;
                continue;
            }
            ++dbg_layers;
            const Polygons exclusion = FFFSupport::support_exclusion(sl->support_islands, sl->sparse_base_islands,
                                                                     FFFTreeSupport::tree_base_fuse);
            // Every grid slot whose span intersects (bottom_z, print_z]; conservative in both
            // directions so the exclusion never lands short of the printed material.
            size_t i = std::upper_bound(grid.begin(), grid.end(), sl->bottom_z() + EPSILON) - grid.begin();
            for (; i < grid.size() && (i == 0 || grid[i - 1] < sl->print_z - EPSILON); ++i)
            {
                append(out[i + num_raft], exclusion);
                ++dbg_slots;
            }
        }
        dbg_log(DBG_SUPPORT, 0., "PRIOR-SUPPORTS", "layers=%zu grid_slots=%zu raft_skipped=%zu", dbg_layers, dbg_slots,
                dbg_raft_skipped);
        return out;
    };

    // On an object with more than one support pass, one pass supports the automatic overhangs and
    // every other pass supports its own paint only. The owner is the pass of the object's own
    // style when that pass runs, otherwise the first pass that runs. The passes run in the order
    // classic (Snug and Grid), Organic, Baobab.
    enum class SupportPass
    {
        Classic,
        Organic,
        Baobab
    };
    auto auto_overhang_owner = [original_style](bool classic, bool organic, bool baobab)
    {
        if (classic && (original_style == smsSnug || original_style == smsGrid))
            return SupportPass::Classic;
        if (organic && original_style == smsOrganic)
            return SupportPass::Organic;
        if (baobab && original_style == smsBaobab)
            return SupportPass::Baobab;
        return classic ? SupportPass::Classic : organic ? SupportPass::Organic : SupportPass::Baobab;
    };
    // To be called before the first pass, while the object's own setting is still in place.
    auto log_support_passes = [this](bool classic, bool organic, bool baobab, SupportPass owner)
    {
        dbg_log(DBG_SUPPORT, 0., "SUPPORT-PASSES", "classic=%d organic=%d baobab=%d owner=%s auto=%d", int(classic),
                int(organic), int(baobab),
                owner == SupportPass::Classic   ? "classic"
                : owner == SupportPass::Organic ? "organic"
                                                : "baobab",
                int(m_config.support_material_auto.value));
    };
    // Switches automatic supports off for a pass that does not own the automatic overhangs. The
    // object's own setting is put back when the pass ends, by return, cancel or error.
    struct AutoSupportsOff
    {
        bool &setting;
        const bool original;
        AutoSupportsOff(bool &setting_in, bool off) : setting(setting_in), original(setting_in)
        {
            if (off)
                setting = false;
        }
        ~AutoSupportsOff() { setting = original; }
        AutoSupportsOff(const AutoSupportsOff &) = delete;
        AutoSupportsOff &operator=(const AutoSupportsOff &) = delete;
    };
    bool &support_auto_setting = const_cast<PrintObjectConfig &>(m_config).support_material_auto.value;

    // Case 1: Snug/Grid paint mixed with tree-engine work (Organic paint and/or Baobab) -
    // run Snug/Grid first, then each tree engine with the earlier supports as collision
    if ((has_snug_paint || has_grid_paint) && (has_organic_paint || wants_baobab))
    {
        const SupportPass auto_owner = auto_overhang_owner(true, has_organic_paint, wants_baobab);
        log_support_passes(true, has_organic_paint, wants_baobab, auto_owner);
        // Where the support layers of each pass begin, in the order the passes install them.
        std::vector<size_t> pass_begins;

        // Step 1: Generate Snug/Grid supports
        pass_begins.emplace_back(m_support_layers.size());
        {
            // With automatic supports on and a tree pass supporting the automatic overhangs, this
            // pass's paint is still projected as it is with automatic supports on.
            const bool auto_supports_elsewhere = support_auto_setting && auto_owner != SupportPass::Classic;
            AutoSupportsOff auto_off(support_auto_setting, auto_owner != SupportPass::Classic);
            PrintObjectSupportMaterial support_material(this, m_slicing_params);
            support_material.generate(*this, /* record_regions */ true, auto_supports_elsewhere);
        }
        PF_TIMER_STAGE("support: mixed snug/grid generate");

        // Step 2: Extract the generated support polygons for clipping the tree passes
        std::vector<Polygons> prior_support_polygons = collect_prior_supports();
        PF_TIMER_STAGE("support: mixed extract snug polygons");

        if (has_organic_paint)
        {
            // PrintObjectSupportMaterial::generate() is done, snug/grid layers have their fills.
            // Restore organic style so TreeSupport generates proper solid tree paths (not sparse infill).
            const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsOrganic;

            // Step 3: Run Organic with Snug/Grid supports as collision
            // Note: This will ADD to existing support layers, not replace them
            pass_begins.emplace_back(m_support_layers.size());
            AutoSupportsOff auto_off(support_auto_setting, auto_owner != SupportPass::Organic);
            fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }),
                                      prior_support_polygons);
            PF_TIMER_STAGE("support: mixed organic generate");
        }

        if (wants_baobab)
        {
            // Baobab runs last, avoiding every support built before it; when an organic pass
            // just ran, re-collect so its structures are part of the collision too.
            if (has_organic_paint)
                prior_support_polygons = collect_prior_supports();
            const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsBaobab;
            pass_begins.emplace_back(m_support_layers.size());
            AutoSupportsOff auto_off(support_auto_setting, auto_owner != SupportPass::Baobab);
            fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }),
                                      prior_support_polygons);
            PF_TIMER_STAGE("support: mixed baobab generate");
        }

        // Step 4: Merge support layers at same print_z to avoid duplicate Z heights
        // Note: the first layers are already combined. Each tree pass unions the first layer islands
        // of the earlier passes into its own first layer before it generates toolpaths, and empties
        // those earlier first layers. Before the merge, the sparse base of an earlier pass and the
        // later passes are settled against each other.
        this->settle_sparse_support_bases(pass_begins);
        this->merge_duplicate_support_layers();
        PF_TIMER_STAGE("support: mixed merge layers");
        count_missing_raft("mixed");
    }
    // Case 2: Only organic paint OR global style is Organic with no snug/grid paint, supports on.
    // Note: has_grid_paint check is technically redundant since global_organic is calculated
    // AFTER style override, but added for clarity and defense-in-depth
    else if (this->has_support() && (has_organic_paint || (global_organic && !has_snug_paint && !has_grid_paint)))
    {
        if (!wants_baobab)
        {
            // The Organic pass draws tree loops whatever the object's own style is.
            const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsOrganic;
            fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }), {},
                                      /* record_regions */ false);
            PF_TIMER_STAGE("support: organic generate (total)");
        }
        else
        {
            // Organic and Baobab share the object: the organic pass runs first, Baobab runs
            // second with the organic supports as collision.
            const SupportPass auto_owner = auto_overhang_owner(false, true, true);
            log_support_passes(false, true, true, auto_owner);
            // Where the support layers of each pass begin, in the order the passes install them.
            std::vector<size_t> pass_begins;

            // The Organic pass draws tree loops whatever the object's own style is.
            const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsOrganic;
            pass_begins.emplace_back(m_support_layers.size());
            {
                AutoSupportsOff auto_off(support_auto_setting, auto_owner != SupportPass::Organic);
                fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }));
            }
            PF_TIMER_STAGE("support: organic generate (total)");

            std::vector<Polygons> prior_support_polygons = collect_prior_supports();
            const_cast<PrintObjectConfig &>(m_config).support_material_style.value = smsBaobab;
            pass_begins.emplace_back(m_support_layers.size());
            {
                AutoSupportsOff auto_off(support_auto_setting, auto_owner != SupportPass::Baobab);
                fff_tree_support_generate(*this, std::function<void()>([this]() { this->throw_if_canceled(); }),
                                          prior_support_polygons);
            }
            PF_TIMER_STAGE("support: mixed baobab generate");
            this->settle_sparse_support_bases(pass_begins);
            this->merge_duplicate_support_layers();
        }
        count_missing_raft("tree");
    }
    // Case 3: Only snug paint OR global style is Snug/Grid, or an object with a raft and supports off.
    else
    {
        // With supports off the generator builds the raft alone and leaves painted enforcers unprinted,
        // under the style in place here (an Organic or Baobab object reads Organic).
        PrintObjectSupportMaterial support_material(this, m_slicing_params);
        support_material.generate(*this, /* record_regions */ false);
        PF_TIMER_STAGE("support: snug/grid generate (total)");
        count_missing_raft("classic");
    }
}

static void project_triangles_to_slabs(SpanOfConstPtrs<Layer> layers, const indexed_triangle_set &custom_facets,
                                       const Transform3f &tr, bool seam, std::vector<Polygons> &out)
{
    if (custom_facets.indices.empty())
        return;

    const float tr_det_sign = (tr.matrix().determinant() > 0. ? 1.f : -1.f);

    // The projection will be at most a pentagon. Let's minimize heap
    // reallocations by saving in in the following struct.
    // Points are used so that scaling can be done in parallel
    // and they can be moved from to create an ExPolygon later.
    struct LightPolygon
    {
        LightPolygon() { pts.reserve(5); }
        LightPolygon(const std::array<Vec2f, 3> &tri)
        {
            pts.reserve(3);
            pts.emplace_back(scaled<coord_t>(tri.front()));
            pts.emplace_back(scaled<coord_t>(tri[1]));
            pts.emplace_back(scaled<coord_t>(tri.back()));
        }

        Points pts;

        void add(const Vec2f &pt)
        {
            pts.emplace_back(scaled<coord_t>(pt));
            assert(pts.size() <= 5);
        }
    };

    // Structure to collect projected polygons. One element for each triangle.
    // Saves vector of polygons and layer_id of the first one.
    struct TriangleProjections
    {
        size_t first_layer_id;
        std::vector<LightPolygon> polygons;
    };

    // Vector to collect resulting projections from each triangle.
    std::vector<TriangleProjections> projections_of_triangles(custom_facets.indices.size());

    // Iterate over all triangles.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, custom_facets.indices.size()),
                      [&custom_facets, &tr, tr_det_sign, seam, layers,
                       &projections_of_triangles](const tbb::blocked_range<size_t> &range)
                      {
                          for (size_t idx = range.begin(); idx < range.end(); ++idx)
                          {
                              PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
                              std::array<Vec3f, 3> facet;

                              // Transform the triangle into worlds coords.
                              for (int i = 0; i < 3; ++i)
                                  facet[i] = tr * custom_facets.vertices[custom_facets.indices[idx](i)];

                              // Ignore triangles with upward-pointing normal. Don't forget about mirroring.
                              float z_comp = (facet[1] - facet[0]).cross(facet[2] - facet[0]).z();
                              if (!seam && tr_det_sign * z_comp > 0.)
                                  continue;

                              // The algorithm does not process vertical triangles, but it should for seam.
                              // In that case, tilt the triangle a bit so the projection does not degenerate.
                              if (seam && z_comp == 0.f)
                                  facet[0].x() += float(EPSILON);

                              // Sort the three vertices according to z-coordinate.
                              std::sort(facet.begin(), facet.end(),
                                        [](const Vec3f &pt1, const Vec3f &pt2) { return pt1.z() < pt2.z(); });

                              std::array<Vec2f, 3> trianglef;
                              for (int i = 0; i < 3; ++i)
                                  trianglef[i] = to_2d(facet[i]);

                              // Find lowest slice not below the triangle.
                              auto it = std::lower_bound(layers.begin(), layers.end(), facet[0].z() + EPSILON,
                                                         [](const Layer *l1, float z) { return l1->slice_z < z; });

                              // Count how many projections will be generated for this triangle
                              // and allocate respective amount in projections_of_triangles.
                              size_t first_layer_id = projections_of_triangles[idx].first_layer_id = it -
                                                                                                     layers.begin();
                              size_t last_layer_id = first_layer_id;
                              // The cast in the condition below is important. The comparison must
                              // be an exact opposite of the one lower in the code where
                              // the polygons are appended. And that one is on floats.
                              while (last_layer_id + 1 < layers.size() &&
                                     float(layers[last_layer_id]->slice_z) <= facet[2].z())
                                  ++last_layer_id;

                              if (first_layer_id == last_layer_id)
                              {
                                  // The triangle fits just a single slab, just project it. This also avoids division by zero for horizontal triangles.
                                  float dz = facet[2].z() - facet[0].z();
                                  assert(dz >= 0);
                                  // The face is nearly horizontal and it crosses the slicing plane at first_layer_id - 1.
                                  // Rather add this face to both the planes.
                                  bool add_below = dz < float(2. * EPSILON) && first_layer_id > 0 &&
                                                   layers[first_layer_id - 1]->slice_z > facet[0].z() - EPSILON;
                                  projections_of_triangles[idx].polygons.reserve(add_below ? 2 : 1);
                                  projections_of_triangles[idx].polygons.emplace_back(trianglef);
                                  if (add_below)
                                  {
                                      --projections_of_triangles[idx].first_layer_id;
                                      projections_of_triangles[idx].polygons.emplace_back(trianglef);
                                  }
                                  continue;
                              }

                              projections_of_triangles[idx].polygons.resize(last_layer_id - first_layer_id + 1);

                              // Calculate how to move points on triangle sides per unit z increment.
                              Vec2f ta(trianglef[1] - trianglef[0]);
                              Vec2f tb(trianglef[2] - trianglef[0]);
                              ta *= 1.f / (facet[1].z() - facet[0].z());
                              tb *= 1.f / (facet[2].z() - facet[0].z());

                              // Projection on current slice will be built directly in place.
                              LightPolygon *proj = &projections_of_triangles[idx].polygons[0];
                              proj->add(trianglef[0]);

                              bool passed_first = false;
                              bool stop = false;

                              // Project a sub-polygon on all slices intersecting the triangle.
                              while (it != layers.end())
                              {
                                  const float z = float((*it)->slice_z);

                                  // Projections of triangle sides intersections with slices.
                                  // a moves along one side, b tracks the other.
                                  Vec2f a;
                                  Vec2f b;

                                  // If the middle vertex was already passed, append the vertex
                                  // and use ta for tracking the remaining side.
                                  if (z > facet[1].z() && !passed_first)
                                  {
                                      proj->add(trianglef[1]);
                                      ta = trianglef[2] - trianglef[1];
                                      ta *= 1.f / (facet[2].z() - facet[1].z());
                                      passed_first = true;
                                  }

                                  // This slice is above the triangle already.
                                  if (z > facet[2].z() || it + 1 == layers.end())
                                  {
                                      proj->add(trianglef[2]);
                                      stop = true;
                                  }
                                  else
                                  {
                                      // Move a, b along the side it currently tracks to get
                                      // projected intersection with current slice.
                                      a = passed_first ? (trianglef[1] + ta * (z - facet[1].z()))
                                                       : (trianglef[0] + ta * (z - facet[0].z()));
                                      b = trianglef[0] + tb * (z - facet[0].z());
                                      proj->add(a);
                                      proj->add(b);
                                  }

                                  if (stop)
                                      break;

                                  // Advance to the next layer.
                                  ++it;
                                  ++proj;
                                  assert(proj <= &projections_of_triangles[idx].polygons.back());

                                  // a, b are first two points of the polygon for the next layer.
                                  proj->add(b);
                                  proj->add(a);
                              }
                          }
                      }); // end of parallel_for

    // Make sure that the output vector can be used.
    out.resize(layers.size());

    // Now append the collected polygons to respective layers.
    for (auto &trg : projections_of_triangles)
    {
        int layer_id = int(trg.first_layer_id);
        for (LightPolygon &poly : trg.polygons)
        {
            if (layer_id >= int(out.size()))
                break; // part of triangle could be projected above top layer
            assert(!poly.pts.empty());
            // The resulting triangles are fed to the Clipper library, which seem to handle flipped triangles well.
            //                if (cross2(Vec2d((poly.pts[1] - poly.pts[0]).cast<double>()), Vec2d((poly.pts[2] - poly.pts[1]).cast<double>())) < 0)
            //                    std::swap(poly.pts.front(), poly.pts.back());

            out[layer_id].emplace_back(std::move(poly.pts));
            ++layer_id;
        }
    }
}

void PrintObject::project_and_append_custom_facets(bool seam, TriangleStateType type, std::vector<Polygons> &out) const
{
    for (const ModelVolume *mv : this->model_object()->volumes)
        if (mv->is_model_part())
        {
            const indexed_triangle_set custom_facets = seam ? mv->seam_facets.get_facets_strict(*mv, type)
                                                            : mv->supported_facets.get_facets_strict(*mv, type);
            if (!custom_facets.indices.empty())
            {
                if (seam)
                    project_triangles_to_slabs(this->layers(), custom_facets,
                                               (this->trafo_centered() * mv->get_matrix()).cast<float>(), seam, out);
                else
                {
                    std::vector<Polygons> projected;
                    // Support blockers or enforcers. Project downward facing painted areas upwards to their respective slicing plane.
                    slice_mesh_slabs(custom_facets, zs_from_layers(this->layers()),
                                     this->trafo_centered() * mv->get_matrix(), nullptr, &projected, []() {});
                    // Merge these projections with the output, layer by layer.
                    assert(!projected.empty());
                    assert(out.empty() || out.size() == projected.size());
                    if (out.empty())
                        out = std::move(projected);
                    else
                        for (size_t i = 0; i < out.size(); ++i)
                            append(out[i], std::move(projected[i]));
                }
            }
        }
}

bool PrintObject::has_painted_enforcers(TriangleStateType type) const
{
    // Blob-only check; building the facet set via get_facets_strict would construct a
    // TriangleSelector over the whole mesh just to answer yes or no.
    for (const ModelVolume *mv : this->model_object()->volumes)
        if (mv->is_model_part() && mv->supported_facets.has_facets(*mv, type))
            return true;
    return false;
}

const Layer *PrintObject::get_layer_at_printz(coordf_t print_z) const
{
    auto it = Luminary::lower_bound_by_predicate(m_layers.begin(), m_layers.end(),
                                                 [print_z](const Layer *layer) { return layer->print_z < print_z; });
    return (it == m_layers.end() || (*it)->print_z != print_z) ? nullptr : *it;
}

Layer *PrintObject::get_layer_at_printz(coordf_t print_z)
{
    return const_cast<Layer *>(std::as_const(*this).get_layer_at_printz(print_z));
}

// Get a layer approximately at print_z.
const Layer *PrintObject::get_layer_at_printz(coordf_t print_z, coordf_t epsilon) const
{
    coordf_t limit = print_z - epsilon;
    auto it = Luminary::lower_bound_by_predicate(m_layers.begin(), m_layers.end(),
                                                 [limit](const Layer *layer) { return layer->print_z < limit; });
    return (it == m_layers.end() || (*it)->print_z > print_z + epsilon) ? nullptr : *it;
}

Layer *PrintObject::get_layer_at_printz(coordf_t print_z, coordf_t epsilon)
{
    return const_cast<Layer *>(std::as_const(*this).get_layer_at_printz(print_z, epsilon));
}

const Layer *PrintObject::get_first_layer_bellow_printz(coordf_t print_z, coordf_t epsilon) const
{
    coordf_t limit = print_z + epsilon;
    auto it = Luminary::lower_bound_by_predicate(m_layers.begin(), m_layers.end(),
                                                 [limit](const Layer *layer) { return layer->print_z < limit; });
    return (it == m_layers.begin()) ? nullptr : *(--it);
}

} // namespace Luminary
