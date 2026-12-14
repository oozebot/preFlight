///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Pavel Mikuš @Godrak, Lukáš Hejl @hejllukas, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) SuperSlicer 2019 Remi Durand @supermerill
///|/
///|/ Copyright (c) Prusa Research 2016 Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2011 - 2014 Alessandro Ranellucci @alranel
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <assert.h>
#include <memory.h>
#include <float.h>
#include <stdint.h>
#include <math.h>
#include <optional>
#include <stddef.h>
#include <stdexcept>
#include <type_traits>
#include <string>
#include <utility>
#include <vector>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <functional>

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/core/Exception.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"

namespace Luminary
{

class Surface;
class PrintConfig;
class PrintObjectConfig;

enum InfillPattern : int;

namespace FillAdaptive
{
struct Octree;
};

// Infill shall never fail, therefore the error is classified as RuntimeError, not SlicingError.
class InfillFailedException : public Luminary::RuntimeError
{
public:
    InfillFailedException() : Luminary::RuntimeError("Infill failed") {}
};

struct FillParams
{
    bool full_infill() const { return density > 0.9999f; }
    // Don't connect the fill lines around the inner perimeter.
    bool dont_connect() const { return anchor_length_max < 0.05f; }

    // Fill density, fraction in <0, 1>
    float density{0.f};

    // Length of an infill anchor along the perimeter.
    // 1000mm is roughly the maximum length line that fits into a 32bit coord_t.
    float anchor_length{1000.f};
    float anchor_length_max{1000.f};

    // G-code resolution.
    double resolution{0.0125};

    // Don't adjust spacing to fill the space evenly.
    // Changed default from true to false to ensure all solid infill gets spacing adjustment.
    // Support code explicitly sets this to true when needed.
    bool dont_adjust{false};

    // Monotonic infill - strictly left to right for better surface quality of top infills.
    bool monotonic{false};

    // Bridge infill - skip contour-following connections between lines.
    // Prevents doubled-up extrusion where fill routes along obstacle boundaries.
    bool bridge{false};

    // Bead width ceiling for Athena-generated fills, from max_perimeter_width; 0 keeps the
    // generator default. Classic fills are not capped: their solid-spacing stretch carries its
    // own internal maximum and is speed-compensated instead.
    coord_t max_bead_width{0};

    // For Honeycomb.
    // we were requested to complete each loop;
    // in this case we don't try to make more continuous paths
    bool complete{false};

    // For Concentric infill, to switch between Classic and Arachne/Athena.
    bool use_advanced_perimeters{false};
    // Which perimeter generator to use for concentric infill
    PerimeterGeneratorType perimeter_generator{PerimeterGeneratorType::Athena};
    // Layer height for Concentric infill with Arachne/Athena.
    coordf_t layer_height{0.f};

    // For infills that produce closed loops to force printing those loops clockwise.
    bool prefer_clockwise_movements{false};

    // If set, infill patterns will try to start near this point to minimize travel.
    // Typically set to the expected perimeter end position or island centroid.
    // If not set (nullopt), patterns may start from (0,0) which can cause long travel moves.
    std::optional<Point> start_near{std::nullopt};
};

class Fill
{
public:
    // Index of the layer.
    size_t layer_id;
    // Z coordinate of the top print surface, in unscaled coordinates
    coordf_t z;
    // in unscaled coordinates
    coordf_t spacing;

    // For bridges: the bridging flow's width, independent of line spacing.
    // For non-bridges: same as spacing.
    // Decouples line-to-line spacing from boundary offset for bridges.
    coordf_t bounding_width;

    // Unscaled: the bridging flow's width on a surface filled as Bridge infill, and 0 on every other surface. The
    // line filler fits a bridge's strands to the region from it.
    coordf_t bridge_strand_width{0};
    // On a surface filled as Bridge infill, returns the bodies of the layer's walls that touch a box, each path by its
    // own width. Empty on every other surface. The line filler calls it only to measure a bridge's reach into its
    // walls.
    std::function<Polygons(const BoundingBox &)> bridge_walls_near;
    // Written by the line filler on a bridge surface; the caller resets them before every call.
    // Unscaled: the width the strands are drawn at where the surface kept its fit, and 0 where it did not.
    coordf_t bridge_fitted_width{0};
    // The fitted width over the bridging flow's width where the fit scales the strands' flow with their width, and 1
    // everywhere else.
    double bridge_flow_factor{1.};
    // True where the fitted strands stop short of the region's edges on purpose, so the gap pass leaves the bands at
    // the walls open.
    bool bridge_fit_short{false};

    // infill / perimeter overlap, in unscaled coordinates
    coordf_t overlap;
    // Width of the innermost perimeter, in unscaled coordinates.
    // Used by rectilinear/monotonic to limit hole stretch for tangent-bead clipping.
    coordf_t perimeter_width{0};
    // in radians, ccw, 0 = East
    float angle;
    // Counterbore bridge fill direction override (radians). When >= 0, used instead
    // of surface->bridge_angle for fill direction. Keeps natural bridge grouping
    // intact while rotating fill lines to match the corridor direction.
    float counterbore_fill_angle{-1.f};
    // In scaled coordinates. Maximum lenght of a perimeter segment connecting two infill lines.
    // Used by the FillRectilinear2, FillGrid2, FillTriangles, FillStars and FillCubic.
    // If left to zero, the links will not be limited.
    coord_t link_max_length;
    // In scaled coordinates. Used by the concentric infill pattern to clip the loops to create extrusion paths.
    coord_t loop_clipping;
    // In scaled coordinates. Bounding box of the 2D projection of the object.
    BoundingBox bounding_box;

    // Octree builds on mesh for usage in the adaptive cubic infill
    FillAdaptive::Octree *adapt_fill_octree = nullptr;

    // PrintConfig and PrintObjectConfig are used by infills that use Arachne (Concentric and FillEnsuring).
    const PrintConfig *print_config = nullptr;
    const PrintObjectConfig *print_object_config = nullptr;

public:
    virtual ~Fill() {}
    virtual Fill *clone() const = 0;

    static Fill *new_from_type(const InfillPattern type);
    static Fill *new_from_type(const std::string &type);
    static bool use_bridge_flow(const InfillPattern type);

    void set_bounding_box(const Luminary::BoundingBox &bbox) { bounding_box = bbox; }

    // Use bridge flow for the fill?
    virtual bool use_bridge_flow() const { return false; }

    // Do not sort the fill lines to optimize the print head path?
    virtual bool no_sort() const { return false; }

    virtual bool is_self_crossing() = 0;

    // Return true if infill has a consistent pattern between layers.
    virtual bool has_consistent_pattern() const { return false; }

    // Perform the fill.
    virtual Polylines fill_surface(const Surface *surface, const FillParams &params);
    virtual ThickPolylines fill_surface_advanced(const Surface *surface, const FillParams &params);

protected:
    Fill()
        : layer_id(size_t(-1))
        , z(0.)
        , spacing(0.)
        , bounding_width(0.)
        // Infill / perimeter overlap.
        , overlap(0.)
        ,
        // Initial angle is undefined.
        angle(FLT_MAX)
        , link_max_length(0)
        , loop_clipping(0)
        ,
        // The initial bounding box is empty, therefore undefined.
        bounding_box(Point(0, 0), Point(-1, -1))
    {
    }

    // The expolygon may be modified by the method to avoid a copy.
    virtual void _fill_surface_single(const FillParams & /* params */, unsigned int /* thickness_layers */,
                                      const std::pair<float, Point> & /* direction */, ExPolygon /* expolygon */,
                                      Polylines & /* polylines_out */)
    {
    }

    // Used for concentric infill to generate ThickPolylines using Arachne.
    virtual void _fill_surface_single(const FillParams &params, unsigned int thickness_layers,
                                      const std::pair<float, Point> &direction, ExPolygon expolygon,
                                      ThickPolylines &thick_polylines_out)
    {
    }

    virtual float _layer_angle(size_t idx) const { return (idx & 1) ? float(M_PI / 2.) : 0; }

public:
    virtual std::pair<float, Point> _infill_direction(const Surface *surface) const;
    static void connect_infill(Polylines &&infill_ordered, const ExPolygon &boundary, Polylines &polylines_out,
                               const double spacing, const FillParams &params);
    static void connect_infill(Polylines &&infill_ordered, const Polygons &boundary, const BoundingBox &bbox,
                               Polylines &polylines_out, const double spacing, const FillParams &params);
    static void connect_infill(Polylines &&infill_ordered, const std::vector<const Polygon *> &boundary,
                               const BoundingBox &bbox, Polylines &polylines_out, double spacing,
                               const FillParams &params);

    static void connect_base_support(Polylines &&infill_ordered, const std::vector<const Polygon *> &boundary_src,
                                     const BoundingBox &bbox, Polylines &polylines_out, const double spacing,
                                     const FillParams &params);
    static void connect_base_support(Polylines &&infill_ordered, const Polygons &boundary_src, const BoundingBox &bbox,
                                     Polylines &polylines_out, const double spacing, const FillParams &params);

    static coord_t _adjust_solid_spacing(const coord_t width, const coord_t distance);
};

// Groups polylines by spatial proximity and completes each region before moving to the next.
// region_threshold: distance threshold for grouping polylines into the same region
// start_near: optional starting position for optimal travel (e.g., perimeter end position)
//             If nullptr, starts from (0,0) which may cause suboptimal travel
Polylines chain_polylines_by_region(Polylines &&polylines, coord_t region_threshold, const Point *start_near = nullptr);

} // namespace Luminary

// Runtime category-gated debug output (Luminary::dbg_log) lives in DebugOutput.hpp,
// included above.
