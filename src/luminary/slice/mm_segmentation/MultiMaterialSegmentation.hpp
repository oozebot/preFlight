///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2021 Lukáš Hejl @hejllukas, Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <utility>
#include <vector>
#include <functional>

#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/primitives/ColoredLine.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/core/Prelude.hpp"

struct indexed_triangle_set;

namespace Luminary
{

class ExPolygon;
class ModelVolume;
class PrintObject;
class FacetsAnnotation;

using ExPolygons = std::vector<ExPolygon>;

enum class IncludeTopAndBottomLayers
{
    Yes,
    No
};

struct ModelVolumeFacetsInfo
{
    const FacetsAnnotation &facets_annotation;
    // Indicate if model volume is painted.
    const bool is_painted;
    // Indicate if the default extruder (TriangleStateType::NONE) should be replaced with the volume extruder.
    const bool replace_default_extruder;
};

BoundingBox get_extents(const std::vector<ColoredLines> &colored_polygons);

// Top and bottom slabs of a painted mesh that reaches below the bed. The mesh is cut at z 0 and at every
// layer; the slab under the first layer is dropped and the cut at the first layer joins the first bottom
// slab. A side that is not asked for (nullptr) is not computed. zs must not be empty.
void slice_sinking_mesh_slabs(const indexed_triangle_set &mesh, const std::vector<float> &zs, const Transform3d &trafo,
                              std::vector<Polygons> *top, std::vector<Polygons> *bottom,
                              const std::function<void()> &throw_on_cancel);

// Returns segmentation based on painting in segmentation gizmos.
std::vector<std::vector<ExPolygons>> segmentation_by_painting(
    const PrintObject &print_object,
    const std::function<ModelVolumeFacetsInfo(const ModelVolume &)> &extract_facets_info, size_t num_facets_states,
    float segmentation_max_width, float segmentation_interlocking_depth, bool segmentation_interlocking_beam,
    IncludeTopAndBottomLayers include_top_and_bottom_layers, const std::function<void()> &throw_on_cancel_callback,
    bool preserve_holes = false);

// Returns multi-material segmentation based on painting in multi-material segmentation gizmo
std::vector<std::vector<ExPolygons>> multi_material_segmentation_by_painting(
    const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

// Returns fuzzy skin segmentation based on painting in fuzzy skin segmentation gizmo
std::vector<std::vector<ExPolygons>> fuzzy_skin_segmentation_by_painting(
    const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

} // namespace Luminary
