///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Lukáš Matěna @lukasmatena, Enrico Turri @enricoturri1966, Vojtěch Bubník @bubnikv, Tomáš Mészáros @tamasmeszaros, Pavel Mikuš @Godrak, Lukáš Hejl @hejllukas, Filip Sykala @Jony01, Oleksandra Iushchenko @YuSanka, Vojtěch Král @vojtechkral
///|/ Copyright (c) BambuStudio 2023 manch1n @manch1n
///|/ Copyright (c) SuperSlicer 2022 Remi Durand @supermerill
///|/ Copyright (c) 2019 Bryan Smith
///|/ Copyright (c) 2017 Eyal Soha @eyal0
///|/ Copyright (c) Slic3r 2013 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2017 Joseph Lenox @lordofhyphens
///|/
///|/ Copyright (c) Prusa Research 2016 - 2018 Vojtěch Bubník @bubnikv, Tomáš Mészáros @tamasmeszaros
///|/ Copyright (c) Slic3r 2011 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2012 - 2013 Mark Hindess
///|/ Copyright (c) 2013 Devin Grady
///|/ Copyright (c) 2012 - 2013 Mike Sheldrake @mesheldrake
///|/ Copyright (c) 2012 Henrik Brix Andersen @henrikbrixandersen
///|/ Copyright (c) 2012 Michael Moon
///|/ Copyright (c) 2011 Richard Goodwin
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>

#include "PrintBase.hpp"
#include "PrintTypes.hpp"

#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp"
#include "luminary/toolpath/flow/Flow.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/layer/support_spots/SupportSpotsGenerator.hpp"
#include "luminary/layer/tool_ordering/ToolOrdering.hpp"
#include "luminary/layer/wipe_tower/WipeTower.hpp"
#include "luminary/config/thumbnails/ThumbnailData.hpp"
#include "luminary/calibration/CalibrationCause.hpp"

#include "luminary/core/Prelude.hpp"

#include <Eigen/Geometry>

#include <functional>
#include <optional>
#include <set>
#include <tcbspan/span.hpp>

namespace Luminary
{

class GCodeGenerator;
class Layer;
class ModelObject;
namespace ModelInfo
{
struct Visibility;
}
class Print;
class PrintObject;
class SupportLayer;
struct GCodeProcessorResult;
struct DrawnPattern;

// Print step IDs for keeping track of the print state.
// The Print steps are applied in this order.
enum PrintStep : unsigned int
{
    psWipeTower,
    // Ordering of the tools on PrintObjects for a multi-material print.
    // psToolOrdering is a synonym to psWipeTower, as the Wipe Tower calculates and modifies the ToolOrdering,
    // while if printing without the Wipe Tower, the ToolOrdering is calculated as well.
    psToolOrdering = psWipeTower,
    psAlertWhenSupportsNeeded,
    psSkirtBrim,
    // Last step before G-code export, after this step is finished, the initial extrusion path preview
    // should be refreshed.
    psSlicingFinished = psSkirtBrim,
    psGCodeExport,
    psCount,
};

enum PrintObjectStep : unsigned int
{
    posSlice,
    posPerimeters,
    posPrepareInfill,
    // Bridging over sparse infill, infill combination and the infill-above-bridges split:
    // the fill-surface stages that read the fill parameters, re-run from the surfaces
    // posPrepareInfill stored.
    posBridgeOverInfill,
    posInfill,
    posIroning,
    posSupportSpotsSearch,
    posSupportMaterial,
    posEstimateCurledExtrusions,
    posCalculateOverhangingPerimeters,
    posCount,
};

// The crash report's pipeline note for a step transition: one string literal per step and phase,
// indexed by the step enum. Found by argument-dependent lookup from the state machine in PrintBase.
inline const char *crash_step_name(PrintStep step, bool done)
{
    static constexpr const char *started[] = {"wipe_tower started", "alert_when_supports_needed started",
                                              "skirt_brim started", "gcode_export started"};
    static constexpr const char *finished[] = {"wipe_tower done", "alert_when_supports_needed done", "skirt_brim done",
                                               "gcode_export done"};
    static_assert(sizeof(started) / sizeof(started[0]) == psCount, "one started name per PrintStep");
    static_assert(sizeof(finished) / sizeof(finished[0]) == psCount, "one done name per PrintStep");
    if (step >= psCount)
        return done ? "print step done" : "print step started";
    return done ? finished[step] : started[step];
}

inline const char *crash_step_name(PrintObjectStep step, bool done)
{
    static constexpr const char *started[] = {"slice started",
                                              "make_perimeters started",
                                              "prepare_infill started",
                                              "bridge_over_infill started",
                                              "infill started",
                                              "ironing started",
                                              "generate_support_spots started",
                                              "generate_support_material started",
                                              "estimate_curled_extrusions started",
                                              "calculate_overhanging_perimeters started"};
    static constexpr const char *finished[] = {"slice done",
                                               "make_perimeters done",
                                               "prepare_infill done",
                                               "bridge_over_infill done",
                                               "infill done",
                                               "ironing done",
                                               "generate_support_spots done",
                                               "generate_support_material done",
                                               "estimate_curled_extrusions done",
                                               "calculate_overhanging_perimeters done"};
    static_assert(sizeof(started) / sizeof(started[0]) == posCount, "one started name per PrintObjectStep");
    static_assert(sizeof(finished) / sizeof(finished[0]) == posCount, "one done name per PrintObjectStep");
    if (step >= posCount)
        return done ? "object step done" : "object step started";
    return done ? finished[step] : started[step];
}

// A PrintRegion object represents a group of volumes to print
// sharing the same config (including the same assigned extruder(s))
class PrintRegion
{
public:
    PrintRegion() = default;
    PrintRegion(const PrintRegionConfig &config);
    PrintRegion(const PrintRegionConfig &config, const size_t config_hash, int print_object_region_id = -1)
        : m_config(config), m_config_hash(config_hash), m_print_object_region_id(print_object_region_id)
    {
    }
    PrintRegion(PrintRegionConfig &&config);
    PrintRegion(PrintRegionConfig &&config, const size_t config_hash, int print_object_region_id = -1)
        : m_config(std::move(config)), m_config_hash(config_hash), m_print_object_region_id(print_object_region_id)
    {
    }
    ~PrintRegion() = default;

    // Methods NOT modifying the PrintRegion's state:
public:
    const PrintRegionConfig &config() const throw() { return m_config; }
    size_t config_hash() const throw() { return m_config_hash; }
    // Identifier of this PrintRegion in the list of Print::m_print_regions.
    int print_region_id() const throw() { return m_print_region_id; }
    int print_object_region_id() const throw() { return m_print_object_region_id; }
    // 1-based extruder identifier for this region and role.
    unsigned int extruder(FlowRole role) const;
    Flow flow(const PrintObject &object, FlowRole role, double layer_height, bool first_layer = false) const;
    // Average diameter of nozzles participating on extruding this region.
    coordf_t nozzle_dmr_avg(const PrintConfig &print_config) const;

    // Collect 0-based extruder indices used to print this region's object.
    void collect_object_printing_extruders(const Print &print, std::vector<unsigned int> &object_extruders) const;
    static void collect_object_printing_extruders(const PrintConfig &print_config,
                                                  const PrintRegionConfig &region_config, const bool has_brim,
                                                  std::vector<unsigned int> &object_extruders);

    // Methods modifying the PrintRegion's state:
public:
    void set_config(const PrintRegionConfig &config)
    {
        m_config = config;
        m_config_hash = m_config.hash();
    }
    void set_config(PrintRegionConfig &&config)
    {
        m_config = std::move(config);
        m_config_hash = m_config.hash();
    }
    void config_apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false)
    {
        m_config.apply_only(other, keys, ignore_nonexistent);
        m_config_hash = m_config.hash();
    }

private:
    friend Print;
    friend void print_region_ref_inc(PrintRegion &);
    friend void print_region_ref_reset(PrintRegion &);
    friend int print_region_ref_cnt(const PrintRegion &);

    PrintRegionConfig m_config;
    size_t m_config_hash;
    int m_print_region_id{-1};
    int m_print_object_region_id{-1};
    int m_ref_cnt{0};
};

inline bool operator==(const PrintRegion &lhs, const PrintRegion &rhs)
{
    return lhs.config_hash() == rhs.config_hash() && lhs.config() == rhs.config();
}
inline bool operator!=(const PrintRegion &lhs, const PrintRegion &rhs)
{
    return !(lhs == rhs);
}

// For const correctness: Wrapping a vector of non-const pointers as a span of const pointers.
template<class T>
using SpanOfConstPtrs = tcb::span<const T *const>;

using LayerPtrs = std::vector<Layer *>;
using SupportLayerPtrs = std::vector<SupportLayer *>;

// Single instance of a PrintObject.
// As multiple PrintObjects may be generated for a single ModelObject (their instances differ in rotation around Z),
// ModelObject's instancess will be distributed among these multiple PrintObjects.
struct PrintInstance
{
    // Parent PrintObject
    PrintObject *print_object;
    // Source ModelInstance of a ModelObject, for which this print_object was created.
    const ModelInstance *model_instance;
    // Shift of this instance's center into the world coordinates.
    Point shift;
};

typedef std::vector<PrintInstance> PrintInstances;

class PrintObjectRegions
{
public:
    // Bounding box of a ModelVolume transformed into the working space of a PrintObject, possibly
    // clipped by a layer range modifier.
    // Only Eigen types of Nx16 size are vectorized. This bounding box will not be vectorized.
    static_assert(sizeof(Eigen::AlignedBox<float, 3>) == 24,
                  "Eigen::AlignedBox<float, 3> is not being vectorized, thus it does not need to be aligned");
    using BoundingBox = Eigen::AlignedBox<float, 3>;
    struct VolumeExtents
    {
        ObjectID volume_id;
        BoundingBox bbox;
    };

    struct VolumeRegion
    {
        // ID of the associated ModelVolume.
        const ModelVolume *model_volume{nullptr};
        // Index of a parent VolumeRegion.
        int parent{-1};
        // Pointer to PrintObjectRegions::all_regions, null for a negative volume.
        PrintRegion *region{nullptr};
        // Pointer to VolumeExtents::bbox.
        const BoundingBox *bbox{nullptr};
        // To speed up merging of same regions.
        const VolumeRegion *prev_same_region{nullptr};
    };

    struct PaintedRegion
    {
        // 1-based extruder identifier.
        unsigned int extruder_id;
        // Index of a parent VolumeRegion.
        int parent{-1};
        // Pointer to PrintObjectRegions::all_regions.
        PrintRegion *region{nullptr};
    };

    struct LayerRangeRegions;

    struct FuzzySkinPaintedRegion
    {
        enum class ParentType
        {
            VolumeRegion,
            PaintedRegion
        };

        ParentType parent_type{ParentType::VolumeRegion};
        // Index of a parent VolumeRegion or PaintedRegion.
        int parent{-1};
        // Pointer to PrintObjectRegions::all_regions.
        PrintRegion *region{nullptr};

        PrintRegion *parent_print_object_region(const LayerRangeRegions &layer_range) const;
        int parent_print_object_region_id(const LayerRangeRegions &layer_range) const;
    };

    // One slice over the PrintObject (possibly the whole PrintObject) and a list of ModelVolumes and their bounding boxes
    // possibly clipped by the layer_height_range.
    struct LayerRangeRegions
    {
        t_layer_height_range layer_height_range;
        // Config of the layer range, null if there is just a single range with no config override.
        // Config is owned by the associated ModelObject.
        const DynamicPrintConfig *config{nullptr};
        // Volumes sorted by ModelVolume::id().
        std::vector<VolumeExtents> volumes;

        // Sorted in the order of their source ModelVolumes, thus reflecting the order of region clipping, modifier overrides etc.
        std::vector<VolumeRegion> volume_regions;
        std::vector<PaintedRegion> painted_regions;
        std::vector<FuzzySkinPaintedRegion> fuzzy_skin_painted_regions;

        bool has_volume(const ObjectID id) const
        {
            auto it = lower_bound_by_predicate(this->volumes.begin(), this->volumes.end(),
                                               [id](const VolumeExtents &l) { return l.volume_id < id; });
            return it != this->volumes.end() && it->volume_id == id;
        }
    };

    struct GeneratedSupportPoints
    {
        Transform3d object_transform; // for frontend object mapping
        SupportSpotsGenerator::SupportPoints support_points;
        SupportSpotsGenerator::PartialObjects partial_objects;
    };

    std::vector<std::unique_ptr<PrintRegion>> all_regions;
    std::vector<LayerRangeRegions> layer_ranges;
    // Transformation of this ModelObject into one of the associated PrintObjects (all PrintObjects derived from a single modelObject differ by a Z rotation only).
    // This transformation is used to calculate VolumeExtents.
    Transform3d trafo_bboxes;
    std::vector<ObjectID> cached_volume_ids;

    std::optional<GeneratedSupportPoints> generated_support_points;

    void ref_cnt_inc() { ++m_ref_cnt; }
    void ref_cnt_dec()
    {
        if (--m_ref_cnt == 0)
            delete this;
    }
    void clear()
    {
        all_regions.clear();
        layer_ranges.clear();
        cached_volume_ids.clear();
    }

private:
    friend class PrintObject;
    // Number of PrintObjects generated from the same ModelObject and sharing the regions.
    // ref_cnt could only be modified by the main thread, thus it does not need to be atomic.
    size_t m_ref_cnt{0};
};

class PrintObject : public PrintObjectBaseWithState<Print, PrintObjectStep, posCount>
{
private: // Prevents erroneous use by other classes.
    typedef PrintObjectBaseWithState<Print, PrintObjectStep, posCount> Inherited;

public:
    // Size of an object: XYZ in scaled coordinates. The size might not be quite snug in XY plane.
    const Vec3crd &size() const { return m_size; }
    const PrintObjectConfig &config() const { return m_config; }

    // Real-time check of generated extrusion widths against the width warning maximum. Fires
    // one notification per slicing run across all objects, at the first path that trips the
    // limit. Thread safe; called from the layer generation loops. The latch lives on the Print.
    void warn_on_width_overrun(float width_mm, double nozzle_diameter, double warn_max_pct, double print_z);
    bool width_overrun_tripped() const;
    // True where the print's calibration is a flow test and this object is one of its objects: the test widens its
    // outer wall past Width warning max on purpose, so that wall is not reported above the first layer
    bool calibration_owns_wall_width() const;
    // Islands that left the Serpentine pattern for ordinary walls, counted from the parallel
    // perimeter pass; make_perimeters() turns the total into one notification per object.
    void record_serpentine_wall_fallback() const
    {
        m_serpentine_wall_fallbacks.fetch_add(1, std::memory_order_relaxed);
    }
    auto layers() const
    {
        return SpanOfConstPtrs<Layer>(const_cast<const Layer *const *const>(m_layers.data()), m_layers.size());
    }
    auto support_layers() const
    {
        return SpanOfConstPtrs<SupportLayer>(const_cast<const SupportLayer *const *const>(m_support_layers.data()),
                                             m_support_layers.size());
    }
    const Transform3d &trafo() const { return m_trafo; }
    // Trafo with the center_offset() applied after the transformation, to center the object in XY before slicing.
    Transform3d trafo_centered() const
    {
        Transform3d t = this->trafo();
        t.pretranslate(Vec3d(-unscale<double>(m_center_offset.x()), -unscale<double>(m_center_offset.y()), 0));
        return t;
    }
    const PrintInstances &instances() const { return m_instances; }

    // The seam placer's mesh visibility for aligned seams, kept across exports: it depends on
    // the mesh, the object transformation and the raycasting parameters only. Reset when the
    // slicing is invalidated; the seam placer compares the transformation and the parameters.
    struct SeamVisibilityCache
    {
        std::shared_ptr<const ModelInfo::Visibility> visibility;
        Transform3d trafo = Transform3d::Identity();
        size_t samples_count = 0;
        size_t decimation_target = 0;
        size_t sqr_rays = 0;
    };
    SeamVisibilityCache &seam_visibility_cache() const { return m_seam_visibility_cache; }

    // Whoever will get a non-const pointer to PrintObject will be able to modify its layers.
    LayerPtrs &layers() { return m_layers; }
    SupportLayerPtrs &support_layers() { return m_support_layers; }

    // Bounding box is used to align the object infill patterns, and to calculate attractor for the rear seam.
    // The bounding box may not be quite snug.
    BoundingBox bounding_box() const
    {
        return BoundingBox(Point(-m_size.x() / coord_t(2), -m_size.y() / coord_t(2)),
                           Point(m_size.x() / coord_t(2), m_size.y() / coord_t(2)));
    }
    // Height is used for slicing, for sorting the objects by height for sequential printing and for checking vertical clearence in sequential print mode.
    // The height is snug.
    coord_t height() const { return m_size.z(); }
    // Centering offset of the sliced mesh from the scaled and rotated mesh of the model.
    const Point &center_offset() const { return m_center_offset; }

    bool has_brim() const
    {
        if (this->has_raft())
            return false;
        // Painted mouse ears don't use brim_width - each point has its own radius; without a
        // painted point there is nothing to generate.
        if (this->config().brim_type == btPainted)
            return !this->model_object()->brim_points.empty();
        return this->config().brim_width.value > 0.;
    }

    // This is the *total* layer count (including support layers)
    // this value is not supposed to be compared with Layer::id
    // since they have different semantics.
    size_t total_layer_count() const { return this->layer_count() + this->support_layer_count(); }
    size_t layer_count() const { return m_layers.size(); }
    void clear_layers();
    const Layer *get_layer(int idx) const { return m_layers[idx]; }
    Layer *get_layer(int idx) { return m_layers[idx]; }
    // Get a layer exactly at print_z.
    const Layer *get_layer_at_printz(coordf_t print_z) const;
    Layer *get_layer_at_printz(coordf_t print_z);
    // Get a layer approximately at print_z.
    const Layer *get_layer_at_printz(coordf_t print_z, coordf_t epsilon) const;
    Layer *get_layer_at_printz(coordf_t print_z, coordf_t epsilon);
    // Get the first layer approximately bellow print_z.
    const Layer *get_first_layer_bellow_printz(coordf_t print_z, coordf_t epsilon) const;

    // print_z: top of the layer; slice_z: center of the layer.
    Layer *add_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z);

    size_t support_layer_count() const { return m_support_layers.size(); }
    void clear_support_layers();
    // Removes the empty support layers the wipe tower inserted for its layers above every
    // object and support layer (id size_t(-1)); the tool ordering derives has_support from
    // non-empty fills, so they must not survive into the next wipe-tower step.
    void remove_synthetic_support_layers();
    // Settles the sparse base of an earlier support pass against the later passes: it gives way to
    // their contacts and interfaces, and their base paths are cut at it and end on its lines.
    // pass_begins[i] is the index of the first support layer pass i installed.
    void settle_sparse_support_bases(const std::vector<size_t> &pass_begins);
    void merge_duplicate_support_layers();
    SupportLayer *get_support_layer(int idx) { return m_support_layers[idx]; }
    SupportLayer *add_support_layer(int id, int interface_id, coordf_t height, coordf_t print_z);
    SupportLayerPtrs::iterator insert_support_layer(SupportLayerPtrs::iterator pos, size_t id, size_t interface_id,
                                                    coordf_t height, coordf_t print_z, coordf_t slice_z);
    void delete_support_layer(int idx);

    // Initialize the layer_height_profile from the model_object's layer_height_profile, from model_object's layer height table, or from slicing parameters.
    // Returns true, if the layer_height_profile was changed.
    static bool update_layer_height_profile(const ModelObject &model_object,
                                            const SlicingParameters &slicing_parameters,
                                            std::vector<coordf_t> &layer_height_profile);

    // Collect the slicing parameters, to be used by variable layer thickness algorithm,
    // by the interactive layer height editor and by the printing process itself.
    // The slicing parameters are dependent on various configuration values
    // (layer height, first layer height, raft settings, print nozzle diameter etc).
    const SlicingParameters &slicing_parameters() const { return m_slicing_params; }
    static SlicingParameters slicing_parameters(const DynamicPrintConfig &full_config, const ModelObject &model_object,
                                                float object_max_z, const Vec3d &object_shrinkage_compensation);

    size_t num_printing_regions() const throw() { return m_shared_regions->all_regions.size(); }
    const PrintRegion &printing_region(size_t idx) const throw() { return *m_shared_regions->all_regions[idx].get(); }
    // Every region the config can produce for this object; slicing may leave some of them empty.
    std::vector<std::reference_wrapper<const PrintRegion>> all_regions() const;
    const PrintObjectRegions *shared_regions() const throw() { return m_shared_regions; }

    bool has_support() const { return m_config.support_material; }
    bool has_raft() const { return m_config.raft_layers > 0; }
    bool has_support_material() const { return this->has_support() || this->has_raft(); }
    // Supports generate everywhere with no user placement: master switch plus automatic
    // placement. The stability alert skips only these objects. Painted enforcers and enforced
    // first layers cover just parts of the object, so those objects are analyzed too and the
    // covered trouble spots are filtered at the alert step.
    bool has_automatic_support() const { return this->has_support() && m_config.support_material_auto; }
    // Checks if the model object is painted using the multi-material painting gizmo.
    bool is_mm_painted() const { return this->model_object()->is_mm_painted(); }
    // Checks if the model object is painted using the fuzzy skin painting gizmo.
    bool is_fuzzy_skin_painted() const { return this->model_object()->is_fuzzy_skin_painted(); }
    bool is_counterbore_bridge_painted() const { return this->model_object()->is_counterbore_bridge_painted(); }

    // returns 0-based indices of extruders used to print the object (without brim, support and other helper extrusions)
    std::vector<unsigned int> object_extruders() const;

    // Called by make_perimeters()
    void slice();

    // Helpers to slice support enforcer / blocker meshes by the support generator.
    std::vector<Polygons> slice_support_volumes(const ModelVolumeType model_volume_type) const;
    std::vector<Polygons> slice_support_blockers() const
    {
        return this->slice_support_volumes(ModelVolumeType::SUPPORT_BLOCKER);
    }
    std::vector<Polygons> slice_support_enforcers() const
    {
        return this->slice_support_volumes(ModelVolumeType::SUPPORT_ENFORCER);
    }

    // Helpers to project custom facets on slices
    void project_and_append_custom_facets(bool seam, TriangleStateType type, std::vector<Polygons> &expolys) const;

    bool has_painted_enforcers(TriangleStateType type) const;
    bool has_snug_enforcers() const { return has_painted_enforcers(TriangleStateType::ENFORCER); }
    bool has_grid_enforcers() const { return has_painted_enforcers(TriangleStateType::GRID_ENFORCER); }
    bool has_organic_enforcers() const { return has_painted_enforcers(TriangleStateType::ORGANIC_ENFORCER); }
    bool has_baobab_enforcers() const { return has_painted_enforcers(TriangleStateType::BAOBAB_ENFORCER); }

private:
    // to be called from Print only.
    friend class Print;
    friend class PrintBaseWithState<PrintStep, psCount>;

    PrintObject(Print *print, ModelObject *model_object, const Transform3d &trafo, PrintInstances &&instances);
    ~PrintObject() override
    {
        if (m_shared_regions && --m_shared_regions->m_ref_cnt == 0)
            delete m_shared_regions;
        clear_layers();
        clear_support_layers();
    }

    void config_apply(const ConfigBase &other, bool ignore_nonexistent = false)
    {
        m_config.apply(other, ignore_nonexistent);
    }
    void config_apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false)
    {
        m_config.apply_only(other, keys, ignore_nonexistent);
    }
    PrintBase::ApplyStatus set_instances(PrintInstances &&instances);
    // Invalidates the step, and its depending steps in PrintObject and Print.
    bool invalidate_step(PrintObjectStep step);
    // Invalidates all PrintObject and Print steps.
    bool invalidate_all_steps();
    // Invalidate steps based on a set of parameters changed.
    // It may be called for both the PrintObjectConfig and PrintRegionConfig.
    bool invalidate_state_by_config_options(const ConfigOptionResolver &old_config,
                                            const ConfigOptionResolver &new_config,
                                            const std::vector<t_config_option_key> &opt_keys);
    // If ! m_slicing_params.valid, recalculate.
    void update_slicing_parameters();

    // Called on main thread with stopped or paused background processing to let PrintObject release data for its milestones that were invalidated or canceled.
    void cleanup();

    static PrintObjectConfig object_config_from_model_object(const PrintObjectConfig &default_object_config,
                                                             const ModelObject &object, size_t num_extruders);

private:
    void make_perimeters();
    // The steps a changed object or region key invalidates, from the invalidation table.
    bool table_invalidation_steps_for_key(const ConfigOptionResolver &old_config,
                                          const ConfigOptionResolver &new_config, const t_config_option_key &opt_key,
                                          std::vector<PrintObjectStep> &steps,
                                          std::vector<PrintStep> &print_steps) const;
    void prepare_infill();
    void prepare_bridge_over_infill();
    // Whether any region of any layer has a fill surface left after the surface typing.
    bool has_fill_surfaces() const;
    void clear_fills();
    void clear_fill_structures();
    void infill();
    // Replaces this object's fills with the paths of a drawn pattern: one collection per layer that keeps the pattern's
    // order, placed around the centre of the first layer's slices. No layer is filled if the pattern was refused, has a
    // path on a layer it does not have or with fewer than two points, or has a different number of layers than the
    // object. A layer gets no fill if its height differs from the pattern's, it has no island (true of every layer when
    // the first layer has no slice to centre on), it has more than one region, it has walls or thin fill of its own, or
    // its region prints walls and infill with different extruders. Each layer left without fill is counted. Returns the
    // number of layers filled; infill() refuses the slice when that is fewer than the object's layers.
    size_t install_drawn_paths(const DrawnPattern &pattern);
    void ironing();
    void generate_support_spots();
    void generate_support_material();
    void estimate_curled_extrusions();
    void calculate_overhanging_perimeters();

    void slice_volumes();
    // Has any support (not counting the raft).
    void detect_surfaces_type();
    void process_external_surfaces();
    void discover_vertical_shells();
    void bridge_over_infill();
    void discover_horizontal_shells();
    void combine_infill();
    void _generate_support_material();
    std::pair<FillAdaptive::OctreePtr, FillAdaptive::OctreePtr> prepare_adaptive_infill_data(
        const std::vector<std::pair<const Surface *, float>> &surfaces_w_bottom_z) const;
    FillLightning::GeneratorPtr prepare_lightning_infill_data();

    // XYZ in scaled coordinates
    Vec3crd m_size;
    PrintObjectConfig m_config;
    // Translation in Z + Rotation + Scaling / Mirroring.
    Transform3d m_trafo = Transform3d::Identity();
    // Luminary::Point objects in scaled G-code coordinates
    std::vector<PrintInstance> m_instances;
    // The mesh is being centered before thrown to Clipper, so that the Clipper's fixed coordinates require less bits.
    // This is the adjustment of the  the Object's coordinate system towards PrintObject's coordinate system.
    Point m_center_offset;

    // Object split into layer ranges and regions with their associated configurations.
    // Shared among PrintObjects created for the same ModelObject.
    PrintObjectRegions *m_shared_regions{nullptr};

    SlicingParameters m_slicing_params;
    LayerPtrs m_layers;
    SupportLayerPtrs m_support_layers;

    // this is set to true when LayerRegion->slices is split in top/internal/bottom
    // so that next call to make_perimeters() performs a union() before computing loops
    bool m_typed_slices = false;

    mutable std::atomic<size_t> m_serpentine_wall_fallbacks{0};

    std::pair<FillAdaptive::OctreePtr, FillAdaptive::OctreePtr> m_adaptive_fill_octrees;
    FillLightning::GeneratorPtr m_lightning_generator;
    mutable SeamVisibilityCache m_seam_visibility_cache;
};

struct WipeTowerData
{
    // Following section will be consumed by the GCodeGenerator.
    // Tool ordering of a non-sequential print has to be known to calculate the wipe tower.
    // Cache it here, so it does not need to be recalculated during the G-code generation.
    ToolOrdering &tool_ordering;
    // Cache of tool changes per print layer.
    std::unique_ptr<std::vector<WipeTower::ToolChangeResult>> priming;
    std::vector<std::vector<WipeTower::ToolChangeResult>> tool_changes;
    std::unique_ptr<WipeTower::ToolChangeResult> final_purge;
    std::vector<std::pair<float, std::vector<float>>> used_filament_until_layer;
    int number_of_toolchanges;

    // Depth of the wipe tower to pass to GLCanvas3D for exact bounding box:
    float depth;
    std::vector<std::pair<float, float>> z_and_depth_pairs;
    float brim_width;
    float height;

    // Data needed to generate fake extrusions for conflict checking.
    float width;
    float first_layer_height;
    float cone_angle;
    Vec2d position;
    float rotation_angle;

    void clear()
    {
        priming.reset(nullptr);
        tool_changes.clear();
        final_purge.reset(nullptr);
        used_filament_until_layer.clear();
        number_of_toolchanges = -1;
        depth = 0.f;
        z_and_depth_pairs.clear();
        brim_width = 0.f;
        height = 0.f;
        width = 0.f;
        first_layer_height = 0.f;
        cone_angle = 0.f;
        position = Vec2d::Zero();
        rotation_angle = 0.f;
    }

private:
    // Only allow the WipeTowerData to be instantiated internally by Print,
    // as this WipeTowerData shares reference to Print::m_tool_ordering.
    friend class Print;
    WipeTowerData(ToolOrdering &tool_ordering) : tool_ordering(tool_ordering) { clear(); }
    WipeTowerData(const WipeTowerData & /* rhs */) = delete;
    WipeTowerData &operator=(const WipeTowerData & /* rhs */) = delete;
};

bool is_toolchange_required(const bool first_layer, const unsigned last_extruder_id, const unsigned extruder_id,
                            const unsigned current_extruder_id);

struct PrintStatistics
{
    PrintStatistics() { clear(); }
    float normal_print_time_seconds;
    float silent_print_time_seconds;
    std::string estimated_normal_print_time;
    std::string estimated_silent_print_time;
    double total_used_filament;
    double total_extruded_volume;
    double total_cost;
    int total_toolchanges;
    double total_weight;
    double total_wipe_tower_cost;
    double total_wipe_tower_filament;
    double total_wipe_tower_filament_weight;
    std::vector<unsigned int> printing_extruders;
    unsigned int initial_extruder_id;
    std::string initial_filament_type;
    std::string printing_filament_types;
    std::map<size_t, double> filament_stats;

    // Config with the filled in print statistics.
    DynamicConfig config() const;
    // Config with the statistics keys populated with placeholder strings.
    static DynamicConfig placeholders();
    // Replace the print statistics placeholders in the path.
    std::string finalize_output_path(const std::string &path_in) const;

    void clear()
    {
        total_used_filament = 0.;
        total_extruded_volume = 0.;
        total_cost = 0.;
        total_toolchanges = 0;
        total_weight = 0.;
        total_wipe_tower_cost = 0.;
        total_wipe_tower_filament = 0.;
        total_wipe_tower_filament_weight = 0.;
        initial_extruder_id = 0;
        initial_filament_type.clear();
        printing_filament_types.clear();
        filament_stats.clear();
        printing_extruders.clear();
    }

    static const std::string FilamentUsedG;
    static const std::string FilamentUsedGMask;
    static const std::string TotalFilamentUsedG;
    static const std::string TotalFilamentUsedGMask;
    static const std::string TotalFilamentUsedGValueMask;
    static const std::string FilamentUsedCm3;
    static const std::string FilamentUsedCm3Mask;
    static const std::string FilamentUsedMm;
    static const std::string FilamentUsedMmMask;
    static const std::string FilamentCost;
    static const std::string FilamentCostMask;
    static const std::string TotalFilamentCost;
    static const std::string TotalFilamentCostMask;
    static const std::string TotalFilamentCostValueMask;
    static const std::string TotalFilamentUsedWipeTower;
    static const std::string TotalFilamentUsedWipeTowerValueMask;
};

using PrintObjectPtrs = std::vector<PrintObject *>;
using ConstPrintObjectPtrs = std::vector<const PrintObject *>;

using PrintRegionPtrs = std::vector<PrintRegion *>;

// °C: Print::validate warns when the build plate temperatures of two extruders in the print differ by more than this,
// and the warning's sentence shows the same number
inline constexpr int BED_TEMPERATURE_SPREAD_LIMIT_C = 15;

// The complete print tray with possibly multiple objects.
class Print : public PrintBaseWithState<PrintStep, psCount>
{
private: // Prevents erroneous use by other classes.
    typedef PrintBaseWithState<PrintStep, psCount> Inherited;
    // Bool indicates if supports of PrintObject are top-level contour.
    typedef std::pair<PrintObject *, bool> PrintObjectInfo;

public:
    Print() = default;
    virtual ~Print() { this->clear(); }

    // The G-code export step is driven from outside the class (the generator starts and finishes
    // it, the processor reports warnings against it, both poll for cancellation), so the state
    // machine's protected entry points are exposed here instead of through friendship.
    bool set_gcode_export_started() { return this->set_started(psGCodeExport); }
    void set_gcode_export_done() { this->set_done(psGCodeExport); }
    using PrintBase::throw_if_canceled;
    using PrintBase::update_object_placeholders;
    using PrintBaseWithState<PrintStep, psCount>::active_step_add_warning;

    PrinterTechnology technology() const noexcept override { return ptFFF; }

    // First-trip latch for the generated-width warning, one per slicing run across all objects.
    // trip returns true only for the call that wins the latch. Reset at process() entry.
    bool trip_width_overrun() { return !m_width_warning_tripped.exchange(true, std::memory_order_relaxed); }
    bool width_overrun_tripped() const { return m_width_warning_tripped.load(std::memory_order_relaxed); }

    // Methods, which change the state of Print / PrintObject / PrintRegion.
    // The following methods are synchronized with process() and export_gcode(),
    // so that process() and export_gcode() may be called from a background thread.
    // In case the following methods need to modify data processed by process() or export_gcode(),
    // a cancellation callback is executed to stop the background processing before the operation.
    void clear() override;
    bool empty() const override { return m_objects.empty(); }
    // List of existing PrintObject IDs, to remove notifications for non-existent IDs.
    std::vector<ObjectID> print_object_ids() const override;

    ApplyStatus apply(const Model &model, DynamicPrintConfig config,
                      std::vector<std::string> *warnings = nullptr) override;
    void set_task(const TaskParams &params) override
    {
        PrintBaseWithState<PrintStep, psCount>::set_task_impl(params, m_objects);
    }
    void process() override;
    void finalize() override { PrintBaseWithState<PrintStep, psCount>::finalize_impl(m_objects); }
    void cleanup() override;

    // Exports G-code into a file name based on the path_template, returns the file path of the generated G-code file.
    // If preview_data is not null, the preview_data is filled in for the G-code visualization (not used on the command line).
    std::string export_gcode(const std::string &path_template, GCodeProcessorResult *result,
                             ThumbnailsGeneratorCallback thumbnail_cb = nullptr);

    void set_preview_detail_threshold(size_t t) { m_preview_detail_threshold = t; }
    size_t preview_detail_threshold() const { return m_preview_detail_threshold; }

    // methods for handling state
    bool is_step_done(PrintStep step) const { return Inherited::is_step_done(step); }
    // Returns true if an object step is done on all objects and there's at least one object.
    bool is_step_done(PrintObjectStep step) const;
    // Returns true if the last step was finished with success.
    bool finished() const override { return this->is_step_done(psGCodeExport); }

    bool has_infinite_skirt() const;
    bool has_skirt() const;
    bool has_brim() const;

    // Returns an empty string if valid, otherwise returns an error message.
    std::string validate(std::vector<std::string> *warnings = nullptr) const override;
    // The calibration check on this print as it was last applied: check_calibration with this
    // print's configuration, objects and extruders. Empty when the print carries no calibration.
    std::vector<CalibrationCause> calibration_causes() const;
    // What the realised-value check of the last G-code export warned of; none before an export and for a
    // print with no calibration. Read only while psGCodeExport is done.
    const std::optional<CalibrationCause> &calibration_realised_warning() const
    {
        return m_calibration_realised_warning;
    }
    void set_calibration_realised_warning(std::optional<CalibrationCause> warning)
    {
        m_calibration_realised_warning = std::move(warning);
    }
    double skirt_first_layer_height() const;
    Flow brim_flow() const;
    Flow skirt_flow() const;

    std::vector<unsigned int> object_extruders() const;
    std::vector<unsigned int> support_material_extruders() const;
    std::vector<unsigned int> extruders() const;
    double max_allowed_layer_height() const;
    bool has_support_material() const;
    // Make sure the background processing has no access to this model_object during this call!
    void auto_assign_extruders(ModelObject *model_object) const;

    const PrintConfig &config() const { return m_config; }
    const PrintObjectConfig &default_object_config() const { return m_default_object_config; }
    const PrintRegionConfig &default_region_config() const { return m_default_region_config; }
    SpanOfConstPtrs<PrintObject> objects() const
    {
        return SpanOfConstPtrs<PrintObject>(const_cast<const PrintObject *const *const>(m_objects.data()),
                                            m_objects.size());
    }
    PrintObject *get_object(size_t idx) { return const_cast<PrintObject *>(m_objects[idx]); }
    const PrintObject *get_object(size_t idx) const { return m_objects[idx]; }
    const PrintObject *get_print_object_by_model_object_id(ObjectID object_id) const
    {
        auto it = std::find_if(m_objects.begin(), m_objects.end(),
                               [object_id](const PrintObject *obj) { return obj->model_object()->id() == object_id; });
        return (it == m_objects.end()) ? nullptr : *it;
    }
    // PrintObject by its ObjectID, to be used to uniquely bind slicing warnings to their source PrintObjects
    // in the notification center.
    const PrintObject *get_object(ObjectID object_id) const
    {
        auto it = std::find_if(m_objects.begin(), m_objects.end(),
                               [object_id](const PrintObject *obj) { return obj->id() == object_id; });
        return (it == m_objects.end()) ? nullptr : *it;
    }
    // How many of PrintObject::copies() over all print objects are there?
    // If zero, then the print is empty and the print shall not be executed.
    unsigned int num_object_instances() const;

    const ExtrusionEntityCollection &skirt() const { return m_skirt; }
    const ExtrusionEntityCollection &brim() const { return m_brim; }
    // Convex hull of the 1st layer extrusions, for bed leveling and placing the initial purge line.
    // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
    // It does NOT encompass user extrusions generated by custom G-code,
    // therefore it does NOT encompass the initial purge line.
    // It does NOT encompass MMU/MMU2 starting (wipe) areas.
    const Polygon &first_layer_convex_hull() const { return m_first_layer_convex_hull; }

    const PrintStatistics &print_statistics() const { return m_print_statistics; }
    PrintStatistics &print_statistics() { return m_print_statistics; }

    // Wipe tower support.
    bool has_wipe_tower() const;
    const WipeTowerData &wipe_tower_data(size_t extruders_cnt = 0) const;
    const ToolOrdering &tool_ordering() const { return m_tool_ordering; }

    std::string output_filename(const std::string &filename_base = std::string()) const override;

    size_t num_print_regions() const throw() { return m_print_regions.size(); }
    const PrintRegion &get_print_region(size_t idx) const { return *m_print_regions[idx]; }
    const ToolOrdering &get_tool_ordering() const { return m_wipe_tower_data.tool_ordering; }

    // Returns if all used filaments have same shrinkage compensations.
    bool has_same_shrinkage_compensations() const;

    // Returns scaling for each axis representing shrinkage compensations in each axis.
    Vec3d shrinkage_compensation() const;

    // The steps a changed print-level key invalidates, from the invalidation table.
    bool table_invalidation_steps_for_key(const t_config_option_key &opt_key, std::vector<PrintStep> &steps,
                                          std::vector<PrintObjectStep> &object_steps) const;

#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
    // Set by the GUI (UI thread) before slicing; read by background thread during export.
    void set_preprocessing_consent(bool v) { m_preprocessing_consent.store(v, std::memory_order_relaxed); }
    bool preprocessing_consent() const { return m_preprocessing_consent.load(std::memory_order_relaxed); }
    void set_preprocessing_category_order(const std::string &v)
    {
        std::lock_guard<std::mutex> lock(m_preprocessing_mutex);
        m_preprocessing_category_order = v;
    }
    std::string preprocessing_category_order() const
    {
        std::lock_guard<std::mutex> lock(m_preprocessing_mutex);
        return m_preprocessing_category_order;
    }
    // Directory of the loaded project file; used to resolve relative script paths
    void set_project_dir(const std::string &v)
    {
        std::lock_guard<std::mutex> lock(m_preprocessing_mutex);
        m_project_dir = v;
    }
    std::string project_dir() const
    {
        std::lock_guard<std::mutex> lock(m_preprocessing_mutex);
        return m_project_dir;
    }
    // Wall-clock limit for one script call (preprocessing or export); 0 disables it.
    void set_preprocessing_timeout_seconds(double v) { m_preprocessing_timeout_s.store(v, std::memory_order_relaxed); }
    double preprocessing_timeout_seconds() const { return m_preprocessing_timeout_s.load(std::memory_order_relaxed); }
#endif

    // Drops only the G-code export, so the next run regenerates the G-code and its preview data from
    // the cached slicing steps.
    bool invalidate_gcode_export() { return this->invalidate_step(psGCodeExport); }

protected:
    // Invalidates the step, and its depending steps in Print.
    bool invalidate_step(PrintStep step);

private:
    bool invalidate_state_by_config_options(const ConfigOptionResolver &new_config,
                                            const std::vector<t_config_option_key> &opt_keys);

    void _make_skirt();
    void _make_wipe_tower();
    void finalize_first_layer_convex_hull();
    void alert_when_supports_needed();

    // Islands of objects and their supports extruded at the 1st layer.
    Polygons first_layer_islands() const;
    // Return 4 wipe tower corners in the world coordinates (shifted and rotated), including the wipe tower brim.
    Points first_layer_wipe_tower_corners() const;

    // Returns true if any of the print_objects has print_object_step valid.
    // That means data shared by all print objects of the print_objects span may still use the shared data.
    // Otherwise the shared data shall be released.
    // Unguarded variant, thus it shall only be called from main thread with background processing stopped.
    static bool is_shared_print_object_step_valid_unguarded(SpanOfConstPtrs<PrintObject> print_objects,
                                                            PrintObjectStep print_object_step);

    PrintConfig m_config;
    PrintObjectConfig m_default_object_config;
    PrintRegionConfig m_default_region_config;
    // One synchronization pass of apply(); reports the shrinkage compensation the object
    // transformations were built with.
    ApplyStatus apply_once(const Model &model, DynamicPrintConfig new_full_config, std::vector<std::string> *warnings,
                           Vec3d &shrinkage_applied);
    PrintObjectPtrs m_objects;
    PrintRegionPtrs m_print_regions;

    // Ordered collections of extrusion paths to build skirt loops and brim.
    ExtrusionEntityCollection m_skirt;
    ExtrusionEntityCollection m_brim;
    // Convex hull of the 1st layer extrusions.
    // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
    // It does NOT encompass user extrusions generated by custom G-code,
    // therefore it does NOT encompass the initial purge line.
    // It does NOT encompass MMU/MMU2 starting (wipe) areas.
    Polygon m_first_layer_convex_hull;
    Points m_skirt_convex_hull;

    // Following section will be consumed by the GCodeGenerator.
    ToolOrdering m_tool_ordering;
    WipeTowerData m_wipe_tower_data{m_tool_ordering};

    // Estimated print time, filament consumed.
    PrintStatistics m_print_statistics;

    // First-trip latch for the generated-width warning; reset when a slicing run starts.
    std::atomic<bool> m_width_warning_tripped{false};

    std::optional<CalibrationCause> m_calibration_realised_warning;

    // Allow PrintObject to access m_mutex and m_cancel_callback.
    friend class PrintObject;

#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
    std::atomic<bool> m_preprocessing_consent{false};
    mutable std::mutex m_preprocessing_mutex;
    std::string m_preprocessing_category_order{"print,filament,printer"};
    std::string m_project_dir;
    std::atomic<double> m_preprocessing_timeout_s{300.0};
#endif

    ConflictResultOpt m_conflict_result;
    size_t m_preview_detail_threshold{10'000'000};
    std::optional<std::pair<std::string, std::string>>
        m_sequential_collision_detected; // names of objects (hit first when printing second)
};

// The keys that have a row in the print-key and object-key invalidation tables, for the
// settings-spec check: a key without a row would fall on a catch-all.
std::vector<std::string> print_key_invalidation_keys();
std::vector<std::string> object_key_invalidation_keys();

// A key's row of the object-key invalidation table: its unconditional steps and whether a rule adds
// further ones. Empty when the key has no row.
struct ObjectKeyInvalidationRow
{
    std::vector<PrintObjectStep> object_steps;
    std::vector<PrintStep> print_steps;
    bool conditional{false};
};
std::optional<ObjectKeyInvalidationRow> object_key_invalidation_row(const std::string &key);

} // namespace Luminary
