///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2023 Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <algorithm>
#include <utility>
#include <vector>

#include "luminary/layer/model/Layer.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/supports/baobab/BaobabSupport.hpp"
#include "luminary/supports/model/SupportLayer.hpp"
#include "luminary/supports/model/SupportParameters.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/toolpath/diagnostics/DebugFingerprint.hpp"

namespace Luminary
{

class PrintObject;
class SupportLayer;
class Layer;
class LayerRegion;
struct SlicingParameters;

namespace FFFSupport
{

// Remove bridges from support contact areas.
// To be called if PrintObjectConfig::dont_support_bridges.
void remove_bridges_from_contacts(const PrintConfig &print_config, const Layer &lower_layer, const LayerRegion &layerm,
                                  float fw, Polygons &contact_polygons);

// Turn some of the base layers into base interface layers.
// For soluble interfaces with non-soluble bases, print maximum two first interface layers with the base
// extruder to improve adhesion of the soluble filament to the base.
// For Organic supports, merge top_interface_layers & top_base_interface_layers with the interfaces
// produced by this function.
std::pair<SupportGeneratorLayersPtr, SupportGeneratorLayersPtr> generate_interface_layers(
    const PrintObjectConfig &config, const SupportParameters &support_params,
    const SupportGeneratorLayersPtr &bottom_contacts, const SupportGeneratorLayersPtr &top_contacts,
    // Input / output, will be merged with output
    SupportGeneratorLayersPtr &top_interface_layers, SupportGeneratorLayersPtr &top_base_interface_layers,
    // Input, will be trimmed with the newly created interface layers.
    SupportGeneratorLayersPtr &intermediate_layers, SupportGeneratorLayerStorage &layer_storage);

// Generate raft layers, also expand the 1st support layer
// in case there is no raft layer to improve support adhesion.
SupportGeneratorLayersPtr generate_raft_base(const PrintObject &object, const SupportParameters &support_params,
                                             const SlicingParameters &slicing_params,
                                             const SupportGeneratorLayersPtr &top_contacts,
                                             const SupportGeneratorLayersPtr &interface_layers,
                                             const SupportGeneratorLayersPtr &base_interface_layers,
                                             const SupportGeneratorLayersPtr &base_layers,
                                             SupportGeneratorLayerStorage &layer_storage);

// returns sorted layers
SupportGeneratorLayersPtr generate_support_layers(PrintObject &object, const SupportGeneratorLayersPtr &raft_layers,
                                                  const SupportGeneratorLayersPtr &bottom_contacts,
                                                  const SupportGeneratorLayersPtr &top_contacts,
                                                  const SupportGeneratorLayersPtr &intermediate_layers,
                                                  const SupportGeneratorLayersPtr &interface_layers,
                                                  const SupportGeneratorLayersPtr &base_interface_layers);

// Produce the support G-code.
// Used by both classic and tree supports.
void generate_support_toolpaths(SupportLayerPtrs &support_layers, const PrintObjectConfig &config,
                                const SupportParameters &support_params, const SlicingParameters &slicing_params,
                                const SupportGeneratorLayersPtr &raft_layers,
                                const SupportGeneratorLayersPtr &bottom_contacts,
                                const SupportGeneratorLayersPtr &top_contacts,
                                const SupportGeneratorLayersPtr &intermediate_layers,
                                const SupportGeneratorLayersPtr &interface_layers,
                                const SupportGeneratorLayersPtr &base_interface_layers, bool baobab = false,
                                // Per-layer canopy ring footprints (print z in microns): the fill
                                // grows only inside canopies, so trunk bores stay empty.
                                const BaobabCanopyFootprints *baobab_canopy_footprints = nullptr,
                                // Records on each support layer the regions the other passes of an
                                // object with more than one support pass read. Off for an object
                                // with one pass, where nothing reads them.
                                bool record_regions = true);

// Removes the parts of the extrusions that lie inside the clip regions, nested collections
// included; an entity with nothing left is deleted. Two support passes that share a layer use
// it: the layer merge clips the later pass's extrusions by the earlier pass's islands, and a
// tree pass clips an earlier layer's extrusions by the islands it absorbed into its own base.
void clip_extrusion_entities(ExtrusionEntitiesPtr &entities, const ExPolygons &clip_regions);

// What weld_extrusion_entities() did, summed over the paths it looked at.
struct BlockWeldTotals
{
    size_t paths_cut = 0, paths_dropped = 0, cut_ends = 0, joined = 0, through = 0, no_line = 0, slivers = 0;
    size_t interface_in_block = 0;                      // paths of another role found inside `guard`
    size_t open_cut = 0;                                // cut paths that were not wall loops
    double length_before_mm = 0., length_after_mm = 0.; // of the paths cut or dropped
};

// A kept piece of a cut wall loop, and the entity list it sits in.
struct WeldPiece
{
    ExtrusionEntitiesPtr *container = nullptr;
    ExtrusionPath *path = nullptr;
};

// What splice_extrusion_entities() did. `pieces` counts the pieces it was given and `left` the
// ones that stay in the later layer, whatever the reason. `spliced`, `nested`, `bridged`,
// `tailed`, `kept_apart` and `edge_dropped_mm` are the counts of splice_into_block(). `broken`
// counts the strokes that could not be built because their parts did not meet.
struct BlockSpliceTotals
{
    size_t pieces = 0, spliced = 0, nested = 0, bridged = 0, tailed = 0, kept_apart = 0, left = 0, broken = 0;
    double edge_dropped_mm = 0.;
};

// Welds the support base paths of a later pass's layer to the layer of an earlier pass they share
// a z span with, nested collections included. A base path is cut where it enters `region`, what
// the earlier layer prints, and each cut end runs on inside it, at most `reach`, to the first of
// `lines`, the earlier layer's extrusions; a path wholly inside is removed. Only paths of the
// support base role are welded. A path of another role is left as it is, and counted when more
// than its width lies inside `guard`, the earlier layer's sparse base: the earlier layer gives
// way to an interface, so none is expected there.
// A path the weld leaves alone keeps its entity. A kept piece is a copy of its source path with
// the polyline replaced, so a path that may not be reversed stays one. A loop and a multi-path
// are welded sub-path by sub-path and what is kept of them becomes paths, with consecutive pieces
// where one starts at the end of the other together in one multi-path. A collection left empty is
// deleted; the order of what is kept and a collection's no_sort stand.
// A base path that is an entity of its own may be a wall loop: one opened by a seam gap, or one
// that starts with an anchor hook. A cut anchored loop is welded from the first vertex of its
// loop on, so nothing of the hook is kept and a kept piece runs over the seam gap. With
// `loop_pieces` given, every kept piece of a cut wall loop is added to it with the list it was put
// in; both pointers hold until that list or the piece is changed. Every other cut path, the
// sub-paths of loops and multi-paths included, is counted in `open_cut`.
void weld_extrusion_entities(ExtrusionEntitiesPtr &entities, const ExPolygons &region, const Polylines &lines,
                             const ExPolygons &guard, coord_t reach, BlockWeldTotals &totals,
                             std::vector<WeldPiece> *loop_pieces = nullptr);

// Moves the kept pieces of cut wall loops out of a later pass's layer into the sparse base paths
// of the earlier layer they were welded to, so a base path runs to the joint, round the piece and
// on as one extrusion. `pieces` are the ones weld_extrusion_entities() reported for
// `later_entities`. A piece that enters `keep_out`, what the layer merge clips the later layer by,
// is left where it is. Spliced into are the base-role paths of `block_entities` that lie in
// `sparse_base_filled` grown by `fuse`, and the multi-paths of base-role paths meeting end to end
// of which at least one does; no other multi-path and no loop.
// A block path the splice does not touch keeps its entity. Every other stroke becomes a
// multi-path of plain paths, one per part, each with the attributes of the block path or the
// piece it came from; it takes the place of its block path in that path's own list. A spliced
// piece is deleted from the later layer, and so is a collection this empties. On return `pieces`
// holds the pieces that were left.
void splice_extrusion_entities(ExtrusionEntitiesPtr &block_entities, ExtrusionEntitiesPtr &later_entities,
                               std::vector<WeldPiece> &pieces, const ExPolygons &sparse_base_filled,
                               const ExPolygons &keep_out, coord_t fuse, BlockSpliceTotals &totals);

// Total length of the extrusions in mm, nested collections included.
double extrusion_entities_length_mm(const ExtrusionEntitiesPtr &entities);

// The order in which the support layers of an object with more than one support pass are merged,
// as indices into `print_zs`, the layers' print z in the order the passes installed them. A layer
// belongs to the group of the lowest layer it is no more than EPSILON above. The groups come in
// rising print z and the layers of a group in the order they were installed, so the earliest
// pass's layer comes first.
std::vector<size_t> support_layer_merge_order(const std::vector<coordf_t> &print_zs);

// The object's own values of the two settings its support step writes over in the object's config
// while a pass runs: automatic supports, off for a pass that does not support the automatic
// overhangs, and the style of the pass.
struct SupportOwnSettings
{
    bool support_material_auto = false;
    SupportMaterialStyle support_material_style = smsGrid;
};

// Keeps the object's own support settings while its support step runs. To be made before the step
// first writes over them and destroyed after it has put them back.
class SupportOwnSettingsScope
{
public:
    explicit SupportOwnSettingsScope(const PrintObject &object);
    ~SupportOwnSettingsScope();
    SupportOwnSettingsScope(const SupportOwnSettingsScope &) = delete;
    SupportOwnSettingsScope &operator=(const SupportOwnSettingsScope &) = delete;

private:
    const PrintObject &m_object;
};

// The keys in which `config` differs from `new_config`. With `own` given, its values are compared
// for the two support settings instead of the ones in `config`, which are not read.
t_config_option_keys support_config_diff(const PrintObjectConfig &config, const PrintObjectConfig &new_config,
                                         const SupportOwnSettings *own);

// The keys in which the object's config differs from `new_config`, safe to call while the object's
// support step runs: the object's own support settings are compared, not the values a pass wrote
// over them for its length.
t_config_option_keys object_config_diff(const PrintObject &object, const PrintObjectConfig &new_config);

// The object's own support style, safe to call while the object's support step runs. A pass writes its own style
// over the object's for its length, so while the step runs this returns the style kept when the step began.
SupportMaterialStyle object_support_style(const PrintObject &object);

// Debug census for --debug baobab: hole counts of a layer category's polygons as they stand at
// `tag`'s pipeline stage, with one detail line per holed layer (hole centroids and, when the
// object is supplied, how many small object islands exist at the same z - a feature protruding
// into the support zone registers there). No-op unless the baobab debug category is active.
void baobab_debug_layer_census(const char *tag, const char *cat, const SupportGeneratorLayersPtr &layers,
                               const PrintObject *print_object = nullptr);

// Same census under the generic support debug category, for the passes that are not Baobab.
void support_debug_layer_census(const char *tag, const char *cat, const SupportGeneratorLayersPtr &layers,
                                const PrintObject *print_object = nullptr);

// FN_HIGHER_EQUAL: the provided object pointer has a Z value >= of an internal threshold.
// Find the first item with Z value >= of an internal threshold of fn_higher_equal.
// If no vec item with Z value >= of an internal threshold of fn_higher_equal is found, return vec.size()
// If the initial idx is size_t(-1), then use binary search.
// Otherwise search linearly upwards.
template<typename IteratorType, typename IndexType, typename FN_HIGHER_EQUAL>
IndexType idx_higher_or_equal(IteratorType begin, IteratorType end, IndexType idx, FN_HIGHER_EQUAL fn_higher_equal)
{
    auto size = int(end - begin);
    if (size == 0)
    {
        idx = 0;
    }
    else if (idx == IndexType(-1))
    {
        // First of the batch of layers per thread pool invocation. Use binary search.
        int idx_low = 0;
        int idx_high = std::max(0, size - 1);
        while (idx_low + 1 < idx_high)
        {
            int idx_mid = (idx_low + idx_high) / 2;
            if (fn_higher_equal(begin[idx_mid]))
                idx_high = idx_mid;
            else
                idx_low = idx_mid;
        }
        idx = fn_higher_equal(begin[idx_low]) ? idx_low : (fn_higher_equal(begin[idx_high]) ? idx_high : size);
    }
    else
    {
        // For the other layers of this batch of layers, search incrementally, which is cheaper than the binary search.
        while (int(idx) < size && !fn_higher_equal(begin[idx]))
            ++idx;
    }
    return idx;
}
template<typename T, typename IndexType, typename FN_HIGHER_EQUAL>
IndexType idx_higher_or_equal(const std::vector<T> &vec, IndexType idx, FN_HIGHER_EQUAL fn_higher_equal)
{
    return idx_higher_or_equal(vec.begin(), vec.end(), idx, fn_higher_equal);
}

// FN_LOWER_EQUAL: the provided object pointer has a Z value <= of an internal threshold.
// Find the first item with Z value <= of an internal threshold of fn_lower_equal.
// If no vec item with Z value <= of an internal threshold of fn_lower_equal is found, return -1.
// If the initial idx is < -1, then use binary search.
// Otherwise search linearly downwards.
template<typename IT, typename FN_LOWER_EQUAL>
int idx_lower_or_equal(IT begin, IT end, int idx, FN_LOWER_EQUAL fn_lower_equal)
{
    auto size = int(end - begin);
    if (size == 0)
    {
        idx = -1;
    }
    else if (idx < -1)
    {
        // First of the batch of layers per thread pool invocation. Use binary search.
        int idx_low = 0;
        int idx_high = std::max(0, size - 1);
        while (idx_low + 1 < idx_high)
        {
            int idx_mid = (idx_low + idx_high) / 2;
            if (fn_lower_equal(begin[idx_mid]))
                idx_low = idx_mid;
            else
                idx_high = idx_mid;
        }
        idx = fn_lower_equal(begin[idx_high]) ? idx_high : (fn_lower_equal(begin[idx_low]) ? idx_low : -1);
    }
    else
    {
        // For the other layers of this batch of layers, search incrementally, which is cheaper than the binary search.
        while (idx >= 0 && !fn_lower_equal(begin[idx]))
            --idx;
    }
    return idx;
}
template<typename T, typename FN_LOWER_EQUAL>
int idx_lower_or_equal(const std::vector<T *> &vec, int idx, FN_LOWER_EQUAL fn_lower_equal)
{
    return idx_lower_or_equal(vec.begin(), vec.end(), idx, fn_lower_equal);
}

} // namespace FFFSupport

// One [DETERM] fingerprint line per non-empty layer of a support layer list, stamped with its
// print z.
inline void determ_fp_layers(uint32_t cat, const char *tag, const char *kind,
                             const FFFSupport::SupportGeneratorLayersPtr &layers)
{
    if (!debug_enabled(cat))
        return;
    for (const FFFSupport::SupportGeneratorLayer *layer : layers)
        if (layer != nullptr && !layer->polygons.empty())
        {
            DetermFingerprint fp;
            fp.add(layer->polygons);
            dbg_log(cat, layer->print_z, "DETERM",
                    "%s kind=%s bz=%.4f polys=%zu pts=%zu area=%.4fmm2 hash=%016llx ord=%016llx", tag, kind,
                    layer->bottom_z, fp.count, fp.points, fp.area_mm2(), (unsigned long long) fp.hash,
                    (unsigned long long) fp.ordered);
        }
}

} // namespace Luminary
