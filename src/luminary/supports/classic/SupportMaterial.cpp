///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Vojtěch Bubník @bubnikv, Pavel Mikuš @Godrak, Lukáš Hejl @hejllukas, Roman Beránek @zavorka, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) SuperSlicer 2023 Remi Durand @supermerill
///|/ Copyright (c) 2016 Sakari Kapanen @Flannelhead
///|/
///|/ Copyright (c) Prusa Research 2016 - 2017 Vojtěch Bubník @bubnikv
///|/ Copyright (c) 2016 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2013 - 2015 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2013 Mark Hindess
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <boost/log/trivial.hpp>
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/concurrent_vector.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_group.h>
#include <cmath>
#include <memory>
#include <algorithm>
#include <iterator>
#include <numeric>
#include <tuple>
#include <utility>
#include <cfloat>
#include <cinttypes>
#include <cstdlib>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntityCollection.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/geometry/mutable_polygon/MutablePolygon.hpp"
#include "luminary/supports/backend/SupportCommon.hpp"
#include "SupportMaterial.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "agg/agg_renderer_base.h"
#include "agg/agg_rendering_buffer.h"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/toolpath/extrusion/ExtrusionRole.hpp"
#include "luminary/toolpath/flow/Flow.hpp"
#include "luminary/layer/region/LayerRegion.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/slice/mm_segmentation/MultiMaterialSegmentation.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/supports/model/SupportLayer.hpp"
#include "luminary/supports/model/SupportParameters.hpp"
#include "luminary/geometry/surface/Surface.hpp"
#include "luminary/mesh/paint/TriangleSelector.hpp"
#include "luminary/core/diagnostics/PerfTiming.hpp"
#include "tcbspan/span.hpp"

#define SUPPORT_USE_AGG_RASTERIZER

#ifdef SUPPORT_USE_AGG_RASTERIZER
#include <agg/agg_pixfmt_gray.h>
#include <agg/agg_renderer_scanline.h>
#include <agg/agg_scanline_p.h>
#include <agg/agg_rasterizer_scanline_aa.h>
#include <agg/agg_path_storage.h>
#else
#include "EdgeGrid.hpp"
#endif // SUPPORT_USE_AGG_RASTERIZER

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

using namespace Luminary::FFFSupport;

namespace Luminary
{

// Dimensions of a tree-like structure to save material
#define PILLAR_SIZE (2.5)
#define PILLAR_SPACING 10

//#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Miter, 3.
//#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Miter, 1.5
#define SUPPORT_SURFACES_OFFSET_PARAMETERS JoinType::Square, 0.

#ifdef SUPPORT_USE_AGG_RASTERIZER
static std::vector<unsigned char> rasterize_polygons(const Vec2i &grid_size, const double pixel_size,
                                                     const Point &left_bottom, const Polygons &polygons)
{
    std::vector<unsigned char> data(grid_size.x() * grid_size.y());
    agg::rendering_buffer rendering_buffer(data.data(), unsigned(grid_size.x()), unsigned(grid_size.y()),
                                           grid_size.x());
    agg::pixfmt_gray8 pixel_renderer(rendering_buffer);
    agg::renderer_base<agg::pixfmt_gray8> raw_renderer(pixel_renderer);
    agg::renderer_scanline_aa_solid<agg::renderer_base<agg::pixfmt_gray8>> renderer(raw_renderer);

    renderer.color(agg::pixfmt_gray8::color_type(255));
    raw_renderer.clear(agg::pixfmt_gray8::color_type(0));

    agg::scanline_p8 scanline;
    agg::rasterizer_scanline_aa<> rasterizer;

    auto convert_pt = [left_bottom, pixel_size](const Point &pt)
    {
        return Vec2d((pt.x() - left_bottom.x()) / pixel_size, (pt.y() - left_bottom.y()) / pixel_size);
    };
    rasterizer.reset();
    for (const Polygon &polygon : polygons)
    {
        agg::path_storage path;
        auto it = polygon.points.begin();
        Vec2d pt_front = convert_pt(*it);
        path.move_to(pt_front.x(), pt_front.y());
        while (++it != polygon.points.end())
        {
            Vec2d pt = convert_pt(*it);
            path.line_to(pt.x(), pt.y());
        }
        path.line_to(pt_front.x(), pt_front.y());
        rasterizer.add_path(std::move(path));
    }
    agg::render_scanlines(rasterizer, scanline, renderer);
    return data;
}
// Grid has to have the boundary pixels unset.
static Polygons contours_simplified(const Vec2i &grid_size, const double pixel_size, Point left_bottom,
                                    const std::vector<unsigned char> &grid, coord_t offset, bool fill_holes)
{
    assert(std::abs(2 * offset) < pixel_size - 10);

    // Fill in empty cells, which have a left / right neighbor filled.
    // Fill in empty cells, which have the top / bottom neighbor filled.
    std::vector<unsigned char> cell_inside_data;
    const std::vector<unsigned char> &cell_inside = fill_holes ? cell_inside_data : grid;
    if (fill_holes)
    {
        cell_inside_data = grid;
        for (int r = 1; r + 1 < grid_size.y(); ++r)
        {
            for (int c = 1; c + 1 < grid_size.x(); ++c)
            {
                int addr = r * grid_size.x() + c;
                if ((grid[addr - 1] != 0 && grid[addr + 1] != 0) ||
                    (grid[addr - grid_size.x()] != 0 && grid[addr + grid_size.x()] != 0))
                    cell_inside_data[addr] = true;
            }
        }
    }

    // 1) Collect the lines.
    std::vector<Line> lines;
    std::vector<std::pair<Point, int>> start_point_to_line_idx;
    for (int r = 1; r < grid_size.y(); ++r)
    {
        for (int c = 1; c < grid_size.x(); ++c)
        {
            int addr = r * grid_size.x() + c;
            bool left = cell_inside[addr - 1] != 0;
            bool top = cell_inside[addr - grid_size.x()] != 0;
            bool current = cell_inside[addr] != 0;
            if (left != current)
            {
                lines.push_back(left ? Line(Point(coord_t(c), coord_t(r + 1)), Point(coord_t(c), coord_t(r)))
                                     : Line(Point(coord_t(c), coord_t(r)), Point(coord_t(c), coord_t(r + 1))));
                start_point_to_line_idx.emplace_back(lines.back().a, int(lines.size()) - 1);
            }
            if (top != current)
            {
                lines.push_back(top ? Line(Point(coord_t(c), coord_t(r)), Point(coord_t(c + 1), coord_t(r)))
                                    : Line(Point(coord_t(c + 1), coord_t(r)), Point(coord_t(c), coord_t(r))));
                start_point_to_line_idx.emplace_back(lines.back().a, int(lines.size()) - 1);
            }
        }
    }
    std::sort(start_point_to_line_idx.begin(), start_point_to_line_idx.end(),
              [](const auto &l, const auto &r) { return l.first < r.first; });

    // 2) Chain the lines.
    std::vector<char> line_processed(lines.size(), false);
    Polygons out;
    for (int i_candidate = 0; i_candidate < int(lines.size()); ++i_candidate)
    {
        if (line_processed[i_candidate])
            continue;
        Polygon poly;
        line_processed[i_candidate] = true;
        poly.points.push_back(lines[i_candidate].b);
        int i_line_current = i_candidate;
        for (;;)
        {
            auto line_range = std::equal_range(std::begin(start_point_to_line_idx), std::end(start_point_to_line_idx),
                                               std::make_pair(lines[i_line_current].b, 0),
                                               [](const auto &l, const auto &r) { return l.first < r.first; });
            // The interval has to be non empty, there shall be at least one line continuing the current one.
            assert(line_range.first != line_range.second);
            int i_next = -1;
            for (auto it = line_range.first; it != line_range.second; ++it)
            {
                if (it->second == i_candidate)
                {
                    // closing the loop.
                    goto end_of_poly;
                }
                if (line_processed[it->second])
                    continue;
                if (i_next == -1)
                {
                    i_next = it->second;
                }
                else
                {
                    // This is a corner, where two lines meet exactly. Pick the line, which encloses a smallest angle with
                    // the current edge.
                    const Line &line_current = lines[i_line_current];
                    const Line &line_next = lines[it->second];
                    const Vector v1 = line_current.vector();
                    const Vector v2 = line_next.vector();
                    int64_t cross = int64_t(v1(0)) * int64_t(v2(1)) - int64_t(v2(0)) * int64_t(v1(1));
                    if (cross > 0)
                    {
                        // This has to be a convex right angle. There is no better next line.
                        i_next = it->second;
                        break;
                    }
                }
            }
            line_processed[i_next] = true;
            i_line_current = i_next;
            poly.points.push_back(lines[i_line_current].b);
        }
    end_of_poly:
        out.push_back(std::move(poly));
    }

    // 3) Scale the polygons back into world, shrink slightly and remove collinear points.
    for (Polygon &poly : out)
    {
        for (Point &p : poly.points)
        {
            p *= pixel_size;
            p += left_bottom;
        }
        // Shrink the contour slightly, so if the same contour gets discretized and simplified again, one will get the same result.
        // Remove collinear points.
        Points pts;
        pts.reserve(poly.points.size());
        for (size_t j = 0; j < poly.points.size(); ++j)
        {
            size_t j0 = (j == 0) ? poly.points.size() - 1 : j - 1;
            size_t j2 = (j + 1 == poly.points.size()) ? 0 : j + 1;
            Point v = poly.points[j2] - poly.points[j0];
            if (v(0) != 0 && v(1) != 0)
            {
                // This is a corner point. Copy it to the output contour.
                Point p = poly.points[j];
                p(1) += (v(0) < 0) ? -offset : offset;
                p(0) += (v(1) > 0) ? -offset : offset;
                pts.push_back(p);
            }
        }
        poly.points = std::move(pts);
    }
    return out;
}
#endif // SUPPORT_USE_AGG_RASTERIZER

PrintObjectSupportMaterial::PrintObjectSupportMaterial(const PrintObject *object,
                                                       const SlicingParameters &slicing_params)
    : m_print_config(&object->print()->config())
    , m_object_config(&object->config())
    , m_slicing_params(slicing_params)
    , m_support_params(*object)
{
}

void PrintObjectSupportMaterial::generate(PrintObject &object, const bool record_regions,
                                          const bool auto_supports_elsewhere)
{
    BOOST_LOG_TRIVIAL(info) << "Support generator - Start";
    PerfStageTimer pf_support;
    pf_support.reset();

    coordf_t max_object_layer_height = 0.;
    for (size_t i = 0; i < object.layer_count(); ++i)
        max_object_layer_height = std::max(max_object_layer_height, object.layers()[i]->height);

    // Layer instances will be allocated by std::deque and they will be kept until the end of this function call.
    // The layers will be referenced by various LayersPtr (of type std::vector<Layer*>)
    SupportGeneratorLayerStorage layer_storage;

    // With automatic supports off, contacts come only from painted or enforcer volumes, the
    // enforced first layers and a raft; without any of them the top-contact walk over every
    // layer would produce nothing and the generator returns on the empty contacts anyway.
    if (!m_object_config->support_material_auto.value && m_object_config->support_material_enforce_layers.value <= 0 &&
        !this->has_raft())
    {
        bool has_enforcers = false;
        for (const ModelVolume *mv : object.model_object()->volumes)
            if (mv->is_support_enforcer() ||
                (mv->is_model_part() && (mv->supported_facets.has_facets(*mv, TriangleStateType::ENFORCER) ||
                                         mv->supported_facets.has_facets(*mv, TriangleStateType::ORGANIC_ENFORCER) ||
                                         mv->supported_facets.has_facets(*mv, TriangleStateType::BAOBAB_ENFORCER) ||
                                         mv->supported_facets.has_facets(*mv, TriangleStateType::GRID_ENFORCER))))
            {
                has_enforcers = true;
                break;
            }
        if (!has_enforcers)
        {
            DBG_COUNT("SUPPORT_GENERATE_SKIPPED_NO_ENFORCERS");
            return;
        }
    }

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating top contacts";

    // Per object layer projection of the object below the layer into print bed.
    std::vector<Polygons> buildplate_covered = this->buildplate_covered(object);
    pf_support.stage("  snug: buildplate_covered");

    // Determine the top contact surfaces of the support, defined as:
    // contact = overhangs - clearance + margin
    // This method is responsible for identifying what contact surfaces
    // should the support material expose to the object in order to guarantee
    // that it will be effective, regardless of how it's built below.
    // If raft is to be generated, the 1st top_contact layer will contain the 1st object layer silhouette without holes.
    SupportGeneratorLayersPtr top_contacts = this->top_contact_layers(object, buildplate_covered, layer_storage);
    pf_support.stage("  snug: top_contact_layers");
    determ_fp_layers(DBG_PERIMETERS, "SUPPORT_LAYER_FP", "contacts", top_contacts);
    if (top_contacts.empty())
        // Nothing is supported, no supports are generated.
        return;

#ifdef PREFLIGHT_DEBUG
    static int iRun = 0;
    iRun++;
    for (const SupportGeneratorLayer *layer : top_contacts)
        Luminary::SVG::export_expolygons(debug_out_path("support-top-contacts-%d-%lf.svg", iRun, layer->print_z),
                                         union_ex(layer->polygons));
#endif /* PREFLIGHT_DEBUG */

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating bottom contacts";

    // Determine the bottom contact surfaces of the supports over the top surfaces of the object.
    // Depending on whether the support is soluble or not, the contact layer thickness is decided.
    // layer_support_areas contains the per object layer support areas. These per object layer support areas
    // may get merged and trimmed by this->generate_base_layers() if the support layers are not synchronized with object layers.
    std::vector<Polygons> layer_support_areas;
    // When another pass supports the object's automatic overhangs, this pass still projects its paint
    // as it does with automatic supports on: onto the grid of its style.
    const bool painted_only = !m_object_config->support_material_auto.value && !auto_supports_elsewhere;
    if (auto_supports_elsewhere)
        DBG_COUNT("SUPPORT_PAINT_PROJECTED_AUTO_ELSEWHERE");
    SupportGeneratorLayersPtr bottom_contacts =
        painted_only
            ? this->bottom_contact_layers_painted_fast(object, top_contacts, layer_storage, layer_support_areas)
            : this->bottom_contact_layers_and_layer_support_areas(object, top_contacts, buildplate_covered,
                                                                  layer_storage, layer_support_areas);
    pf_support.stage("  snug: bottom_contact_layers");
    determ_fp_layers(DBG_PERIMETERS, "SUPPORT_LAYER_FP", "bottom", bottom_contacts);

#ifdef PREFLIGHT_DEBUG
    for (size_t layer_id = 0; layer_id < object.layers().size(); ++layer_id)
        Luminary::SVG::export_expolygons(debug_out_path("support-areas-%d-%lf.svg", iRun,
                                                        object.layers()[layer_id]->print_z),
                                         union_ex(layer_support_areas[layer_id]));
#endif /* PREFLIGHT_DEBUG */

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating intermediate layers - indices";

    // Allocate empty layers between the top / bottom support contact layers
    // as placeholders for the base and intermediate support layers.
    // The layers may or may not be synchronized with the object layers, depending on the configuration.
    // For example, a single nozzle multi material printing will need to generate a waste tower, which in turn
    // wastes less material, if there are as little tool changes as possible.
    SupportGeneratorLayersPtr intermediate_layers = this->raft_and_intermediate_support_layers(bottom_contacts,
                                                                                               top_contacts,
                                                                                               layer_storage);
    pf_support.stage("  snug: raft_and_intermediate_layers");

    this->trim_support_layers_by_object(object, top_contacts, m_slicing_params.gap_support_object,
                                        m_slicing_params.gap_object_support, m_support_params.gap_xy);
    pf_support.stage("  snug: trim_by_object (top contacts)");

#ifdef PREFLIGHT_DEBUG
    for (const SupportGeneratorLayer *layer : top_contacts)
        Luminary::SVG::export_expolygons(debug_out_path("support-top-contacts-trimmed-by-object-%d-%lf.svg", iRun,
                                                        layer->print_z),
                                         union_ex(layer->polygons));
#endif

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating base layers";

    // Fill in intermediate layers between the top / bottom support contact layers, trim them by the object.
    this->generate_base_layers(object, bottom_contacts, top_contacts, intermediate_layers, layer_support_areas);
    pf_support.stage("  snug: generate_base_layers");
    determ_fp_layers(DBG_PERIMETERS, "SUPPORT_LAYER_FP", "base", intermediate_layers);

#ifdef PREFLIGHT_DEBUG
    for (SupportGeneratorLayersPtr::const_iterator it = intermediate_layers.begin(); it != intermediate_layers.end();
         ++it)
        Luminary::SVG::export_expolygons(debug_out_path("support-base-layers-%d-%lf.svg", iRun, (*it)->print_z),
                                         union_ex((*it)->polygons));
#endif /* PREFLIGHT_DEBUG */

    BOOST_LOG_TRIVIAL(info) << "Support generator - Trimming top contacts by bottom contacts";

    // Because the top and bottom contacts are thick slabs, they may overlap causing over extrusion
    // and unwanted strong bonds to the object.
    // Rather trim the top contacts by their overlapping bottom contacts to leave a gap instead of over extruding
    // top contacts over the bottom contacts.
    this->trim_top_contacts_by_bottom_contacts(object, bottom_contacts, top_contacts);
    pf_support.stage("  snug: trim_top_by_bottom");

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating interfaces";

    // Propagate top / bottom contact layers to generate interface layers
    // and base interface layers (for soluble interface / non souble base only)
    SupportGeneratorLayersPtr empty_layers;
    auto [interface_layers, base_interface_layers] =
        FFFSupport::generate_interface_layers(*m_object_config, m_support_params, bottom_contacts, top_contacts,
                                              empty_layers, empty_layers, intermediate_layers, layer_storage);
    pf_support.stage("  snug: generate_interface_layers");

    // The hole closing in generate_interface_layers may remove clearance holes around small object features.
    // Re-trim interface layers against object geometry to restore proper XY gap clearance.
    this->trim_support_layers_by_object(object, interface_layers, m_slicing_params.gap_support_object,
                                        m_slicing_params.gap_object_support, m_support_params.gap_xy);
    if (!base_interface_layers.empty())
        this->trim_support_layers_by_object(object, base_interface_layers, m_slicing_params.gap_support_object,
                                            m_slicing_params.gap_object_support, m_support_params.gap_xy);
    pf_support.stage("  snug: trim_by_object (interfaces)");
    determ_fp_layers(DBG_PERIMETERS, "SUPPORT_LAYER_FP", "interfaces", interface_layers);
    determ_fp_layers(DBG_PERIMETERS, "SUPPORT_LAYER_FP", "base_interfaces", base_interface_layers);

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating raft";

    // If raft is to be generated, the 1st top_contact layer will contain the 1st object layer silhouette with holes filled.
    // There is also a 1st intermediate layer containing bases of support columns.
    // Inflate the bases of the support columns and create the raft base under the object.
    SupportGeneratorLayersPtr raft_layers = FFFSupport::generate_raft_base(object, m_support_params, m_slicing_params,
                                                                           top_contacts, interface_layers,
                                                                           base_interface_layers, intermediate_layers,
                                                                           layer_storage);
    pf_support.stage("  snug: generate_raft_base");

#ifdef PREFLIGHT_DEBUG
    for (const SupportGeneratorLayer *l : interface_layers)
        Luminary::SVG::export_expolygons(debug_out_path("support-interface-layers-%d-%lf.svg", iRun, l->print_z),
                                         union_ex(l->polygons));
    for (const SupportGeneratorLayer *l : base_interface_layers)
        Luminary::SVG::export_expolygons(debug_out_path("support-base-interface-layers-%d-%lf.svg", iRun, l->print_z),
                                         union_ex(l->polygons));
#endif // PREFLIGHT_DEBUG

    /*
    // Clip with the pillars.
    if (! shape.empty()) {
        this->clip_with_shape(interface, shape);
        this->clip_with_shape(base, shape);
    }
*/

    BOOST_LOG_TRIVIAL(info) << "Support generator - Creating layers";

    // For debugging purposes, one may want to show only some of the support extrusions.
    //    raft_layers.clear();
    //    bottom_contacts.clear();
    //    top_contacts.clear();
    //    intermediate_layers.clear();
    //    interface_layers.clear();

    generate_support_layers(object, raft_layers, bottom_contacts, top_contacts, intermediate_layers, interface_layers,
                            base_interface_layers);
    pf_support.stage("  snug: generate_support_layers");

    BOOST_LOG_TRIVIAL(info) << "Support generator - Generating tool paths";

    // Generate the actual toolpaths and save them into each layer.
    generate_support_toolpaths(object.support_layers(), *m_object_config, m_support_params, m_slicing_params,
                               raft_layers, bottom_contacts, top_contacts, intermediate_layers, interface_layers,
                               base_interface_layers, false, nullptr, record_regions);
    pf_support.stage("  snug: generate_support_toolpaths");
    if (debug_enabled(DBG_PERIMETERS))
        for (const SupportLayer *layer : object.support_layers())
            determ_fp_extrusions(DBG_PERIMETERS, layer->print_z, "SUPPORT_LAYER_FP", "paths", layer->id(),
                                 layer->support_fills);

#ifdef PREFLIGHT_DEBUG
    {
        size_t layer_id = 0;
        for (int i = 0; i < int(layers_sorted.size());)
        {
            // Find the last layer with roughly the same print_z, find the minimum layer height of all.
            // Due to the floating point inaccuracies, the print_z may not be the same even if in theory they should.
            int j = i + 1;
            coordf_t zmax = layers_sorted[i]->print_z + EPSILON;
            bool empty = layers_sorted[i]->polygons.empty();
            for (; j < layers_sorted.size() && layers_sorted[j]->print_z <= zmax; ++j)
                if (!layers_sorted[j]->polygons.empty())
                    empty = false;
            if (!empty)
            {
                export_print_z_polygons_to_svg(
                    debug_out_path("support-%d-%lf.svg", iRun, layers_sorted[i]->print_z).c_str(),
                    layers_sorted.data() + i, j - i);
                export_print_z_polygons_and_extrusions_to_svg(
                    debug_out_path("support-w-fills-%d-%lf.svg", iRun, layers_sorted[i]->print_z).c_str(),
                    layers_sorted.data() + i, j - i, *object.support_layers()[layer_id]);
                ++layer_id;
            }
            i = j;
        }
    }
#endif /* PREFLIGHT_DEBUG */

    BOOST_LOG_TRIVIAL(info) << "Support generator - End";
}

// Collect all polygons of all regions in a layer with a given surface type.
Polygons collect_region_slices_by_type(const Layer &layer, SurfaceType surface_type)
{
    // 1) Count the new polygons first.
    size_t n_polygons_new = 0;
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->slices())
            if (surface.surface_type == surface_type)
                n_polygons_new += surface.expolygon.holes.size() + 1;
    // 2) Collect the new polygons.
    Polygons out;
    out.reserve(n_polygons_new);
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->slices())
            if (surface.surface_type == surface_type)
                polygons_append(out, surface.expolygon);
    return out;
}

struct SupportGridParams
{
    SupportGridParams(const PrintObjectConfig &object_config, const Flow &support_material_flow)
        : style(object_config.support_material_style.value)
        , grid_resolution(object_config.support_material_spacing.value + support_material_flow.spacing())
        , support_angle(Geometry::deg2rad(object_config.support_material_angle.value))
        , extrusion_width(support_material_flow.spacing())
        , support_material_closing_radius(object_config.support_material_closing_radius.value)
        , expansion_to_slice(coord_t(support_material_flow.scaled_spacing() / 2 + 5))
        , expansion_to_propagate(-3)
    {
    }

    SupportMaterialStyle style;
    double grid_resolution;
    double support_angle;
    double extrusion_width;
    double support_material_closing_radius;
    coord_t expansion_to_slice;
    coord_t expansion_to_propagate;
};

class SupportGridPattern
{
public:
    SupportGridPattern(
        // Support islands, to be stretched into a grid. Already trimmed with min(lower_layer_offset, m_gap_xy)
        const Polygons *support_polygons,
        // Trimming polygons, to trim the stretched support islands. support_polygons were already trimmed with trimming_polygons.
        const Polygons *trimming_polygons, const SupportGridParams &params)
        : m_style(params.style)
        , m_support_polygons(support_polygons)
        , m_trimming_polygons(trimming_polygons)
        , m_support_spacing(params.grid_resolution)
        , m_support_angle(params.support_angle)
        , m_extrusion_width(params.extrusion_width)
        , m_support_material_closing_radius(params.support_material_closing_radius)
    {
        switch (m_style)
        {
        case smsGrid:
        {
            // Prepare the grid data, it will be reused when extracting support structures.
            if (m_support_angle != 0.)
            {
                // Create a copy of the rotated contours.
                m_support_polygons_rotated = *support_polygons;
                m_trimming_polygons_rotated = *trimming_polygons;
                m_support_polygons = &m_support_polygons_rotated;
                m_trimming_polygons = &m_trimming_polygons_rotated;
                polygons_rotate(m_support_polygons_rotated, -params.support_angle);
                polygons_rotate(m_trimming_polygons_rotated, -params.support_angle);
            }

            // Resolution of the sparse support grid.
            coord_t grid_resolution = coord_t(scale_(m_support_spacing));
            BoundingBox bbox = get_extents(*m_support_polygons);
            bbox.offset(20);
            // Align the bounding box with the sparse support grid.
            bbox.align_to_grid(grid_resolution);

#ifdef SUPPORT_USE_AGG_RASTERIZER
            m_bbox = bbox;
            // Oversample the grid to avoid leaking of supports through or around the object walls.
            int extrusion_width_scaled = scale_(params.extrusion_width);
            int oversampling = std::clamp(int(scale_(m_support_spacing) / (extrusion_width_scaled + 100)), 1, 8);
            m_pixel_size = std::max<double>(extrusion_width_scaled + 21, scale_(m_support_spacing / oversampling));
            // Add one empty column / row boundaries.
            m_bbox.offset(m_pixel_size);
            // Grid size fitting the support polygons plus one pixel boundary around the polygons.
            Vec2i grid_size_raw(coord_t(ceil((m_bbox.max.x() - m_bbox.min.x()) / m_pixel_size)),
                                coord_t(ceil((m_bbox.max.y() - m_bbox.min.y()) / m_pixel_size)));
            // Overlay macro blocks of (oversampling x oversampling) over the grid.
            Vec2i grid_blocks((grid_size_raw.x() + coord_t(oversampling) - coord_t(1) - coord_t(2)) /
                                  coord_t(oversampling),
                              (grid_size_raw.y() + coord_t(oversampling) - coord_t(1) - coord_t(2)) /
                                  coord_t(oversampling));
            // and resize the grid to fit the macro blocks + one pixel boundary.
            m_grid_size = (grid_blocks.array() * coord_t(oversampling)).matrix() + Vec2i(coord_t(2), coord_t(2));
            assert(m_grid_size.x() >= grid_size_raw.x());
            assert(m_grid_size.y() >= grid_size_raw.y());
            m_grid2 = rasterize_polygons(m_grid_size, m_pixel_size, m_bbox.min, *m_support_polygons);

            seed_fill_block(m_grid2, m_grid_size,
                            dilate_trimming_region(rasterize_polygons(m_grid_size, m_pixel_size, m_bbox.min,
                                                                      *m_trimming_polygons),
                                                   m_grid_size),
                            grid_blocks, oversampling);

#ifdef PREFLIGHT_DEBUG
            {
                static int irun;
                Luminary::png::write_gray_to_file_scaled(debug_out_path("support-rasterizer-%d.png", irun++),
                                                         m_grid_size.x(), m_grid_size.y(), m_grid2.data(), 4);
            }
#endif // PREFLIGHT_DEBUG

#else       // SUPPORT_USE_AGG_RASTERIZER
            // Create an EdgeGrid, initialize it with projection, initialize signed distance field.
            m_grid.set_bbox(bbox);
            m_grid.create(*m_support_polygons, grid_resolution);
            m_grid.calculate_sdf();
#endif      // SUPPORT_USE_AGG_RASTERIZER
            break;
        }

        case smsSnug:
        default:
            // nothing to prepare
            break;
        }
    }

    // Extract polygons from the grid, offsetted by offset_in_grid,
    // and trim the extracted polygons by trimming_polygons.
    // Trimming by the trimming_polygons may split the extracted polygons into pieces.
    // Remove all the pieces, which do not contain any of the island_samples.
    Polygons extract_support(const coord_t offset_in_grid, bool fill_holes
#ifdef PREFLIGHT_DEBUG
                             ,
                             const char *step_name, int iRun, size_t layer_id, double print_z
#endif
    )
    {
        switch (m_style)
        {
        case smsGrid:
        {
#ifdef SUPPORT_USE_AGG_RASTERIZER
            Polygons support_polygons_simplified = contours_simplified(m_grid_size, m_pixel_size, m_bbox.min, m_grid2,
                                                                       offset_in_grid, fill_holes);
#else       // SUPPORT_USE_AGG_RASTERIZER
            // Generate islands, so each island may be tested for overlap with island_samples.
            assert(std::abs(2 * offset_in_grid) < m_grid.resolution());
            Polygons support_polygons_simplified = m_grid.contours_simplified(offset_in_grid, fill_holes);
#endif      // SUPPORT_USE_AGG_RASTERIZER

            ExPolygons islands = diff_ex(support_polygons_simplified, *m_trimming_polygons);

            // Extract polygons, which contain some of the island_samples.
            Polygons out;

            // Sample a single point per input support polygon, keep it as a reference to maintain corresponding
            // polygons if ever these polygons get split into parts by the trimming polygons.
            // As offset_in_grid may be negative, m_support_polygons may stick slightly outside of islands.
            // Trim ti with islands.
            Points samples = island_samples(
                offset_in_grid > 0 ?
                                   // Expanding, thus m_support_polygons are all inside islands.
                    union_ex(*m_support_polygons)
                                   :
                                   // Shrinking, thus m_support_polygons may be trimmed a tiny bit by islands.
                    intersection_ex(*m_support_polygons, islands));

            std::vector<std::pair<Point, bool>> samples_inside;
            for (ExPolygon &island : islands)
            {
                BoundingBox bbox = get_extents(island.contour);
                // Samples are sorted lexicographically.
                auto it_lower = std::lower_bound(samples.begin(), samples.end(),
                                                 Point(bbox.min - Point(coord_t(1), coord_t(1))));
                auto it_upper = std::upper_bound(samples.begin(), samples.end(),
                                                 Point(bbox.max + Point(coord_t(1), coord_t(1))));
                samples_inside.clear();
                for (auto it = it_lower; it != it_upper; ++it)
                    if (bbox.contains(*it))
                        samples_inside.push_back(std::make_pair(*it, false));
                if (!samples_inside.empty())
                {
                    // For all samples_inside count the boundary crossing.
                    for (size_t i_contour = 0; i_contour <= island.holes.size(); ++i_contour)
                    {
                        Polygon &contour = (i_contour == 0) ? island.contour : island.holes[i_contour - 1];
                        Points::const_iterator i = contour.points.begin();
                        Points::const_iterator j = contour.points.end() - 1;
                        for (; i != contour.points.end(); j = i++)
                        {
                            // Horizontal segments at y == point(1) are not handled well by this test.
                            // Does the ray with y == point(1) intersect this line segment?
                            for (auto &sample_inside : samples_inside)
                            {
                                if (((*i)(1) > sample_inside.first(1)) != ((*j)(1) > sample_inside.first(1)))
                                {
                                    double x1 = (double) sample_inside.first(0);
                                    double x2 = (double) (*i)(0) + (double) ((*j)(0) - (*i)(0)) *
                                                                       (double) (sample_inside.first(1) - (*i)(1)) /
                                                                       (double) ((*j)(1) - (*i)(1));
                                    if (x1 < x2)
                                        sample_inside.second = !sample_inside.second;
                                }
                            }
                        }
                    }
                    // If any of the sample is inside this island, add this island to the output.
                    for (auto &sample_inside : samples_inside)
                        if (sample_inside.second)
                        {
                            polygons_append(out, std::move(island));
                            island.clear();
                            break;
                        }
                }
            }

#ifdef PREFLIGHT_DEBUG
            BoundingBox bbox = get_extents(*m_trimming_polygons);
            if (!islands.empty())
                bbox.merge(get_extents(islands));
            if (!out.empty())
                bbox.merge(get_extents(out));
            if (!support_polygons_simplified.empty())
                bbox.merge(get_extents(support_polygons_simplified));
            SVG svg(debug_out_path("extract_support_from_grid_trimmed-%s-%d-%d-%lf.svg", step_name, iRun, layer_id,
                                   print_z)
                        .c_str(),
                    bbox);
            svg.draw(union_ex(support_polygons_simplified), "gray", 0.25f);
            svg.draw(islands, "red", 0.5f);
            svg.draw(union_ex(out), "green", 0.5f);
            svg.draw(union_ex(*m_support_polygons), "blue", 0.5f);
            svg.draw_outline(islands, "red", "red", scale_(0.05));
            svg.draw_outline(union_ex(out), "green", "green", scale_(0.05));
            svg.draw_outline(union_ex(*m_support_polygons), "blue", "blue", scale_(0.05));
            for (const Point &pt : samples)
                svg.draw(pt, "black", coord_t(scale_(0.15)));
            svg.Close();
#endif /* PREFLIGHT_DEBUG */

            if (m_support_angle != 0.)
                polygons_rotate(out, m_support_angle);
            return out;
        }
        // The classic passes see the Baobab style rewritten to organic; it is listed so the
        // switch stays exhaustive and takes the organic path if that ever changes.
        case smsBaobab:
        case smsOrganic:
            //            assert(false);
            [[fallthrough]];
        case smsSnug:
        {
            // Merge the support polygons by applying morphological closing and inwards smoothing.
            auto closing_distance = scaled<float>(m_support_material_closing_radius);
            auto smoothing_distance = scaled<float>(m_extrusion_width);
#ifdef PREFLIGHT_DEBUG
            SVG::export_expolygons(
                debug_out_path("extract_support_from_grid_trimmed-%s-%d-%d-%lf.svg", step_name, iRun, layer_id,
                               print_z),
                {
                    {{diff_ex(expand(*m_support_polygons, closing_distance),
                              closing(*m_support_polygons, closing_distance, SUPPORT_SURFACES_OFFSET_PARAMETERS))},
                     {"closed", "blue", 0.5f}},
                    {{union_ex(smooth_outward(closing(*m_support_polygons, closing_distance,
                                                      SUPPORT_SURFACES_OFFSET_PARAMETERS),
                                              smoothing_distance))},
                     {"regularized", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}},
                    {{union_ex(*m_support_polygons)}, {"src", "green", 0.5f}},
                });
#endif /* PREFLIGHT_DEBUG */
            // Snug areas are returned untrimmed by the object: trimming here would thin the columns
            // and can remove support interfaces.
            return smooth_outward(closing(*m_support_polygons, closing_distance, SUPPORT_SURFACES_OFFSET_PARAMETERS),
                                  smoothing_distance);
        }
        }
        assert(false);
        return Polygons();
    }

#if defined(PREFLIGHT_DEBUG) && !defined(SUPPORT_USE_AGG_RASTERIZER)
    void serialize(const std::string &path)
    {
        FILE *file = ::fopen(path.c_str(), "wb");
        ::fwrite(&m_support_spacing, 8, 1, file);
        ::fwrite(&m_support_angle, 8, 1, file);
        uint32_t n_polygons = m_support_polygons->size();
        ::fwrite(&n_polygons, 4, 1, file);
        for (uint32_t i = 0; i < n_polygons; ++i)
        {
            const Polygon &poly = (*m_support_polygons)[i];
            uint32_t n_points = poly.size();
            ::fwrite(&n_points, 4, 1, file);
            for (uint32_t j = 0; j < n_points; ++j)
            {
                const Point &pt = poly.points[j];
                ::fwrite(&pt.x(), sizeof(coord_t), 1, file);
                ::fwrite(&pt.y(), sizeof(coord_t), 1, file);
            }
        }
        n_polygons = m_trimming_polygons->size();
        ::fwrite(&n_polygons, 4, 1, file);
        for (uint32_t i = 0; i < n_polygons; ++i)
        {
            const Polygon &poly = (*m_trimming_polygons)[i];
            uint32_t n_points = poly.size();
            ::fwrite(&n_points, 4, 1, file);
            for (uint32_t j = 0; j < n_points; ++j)
            {
                const Point &pt = poly.points[j];
                ::fwrite(&pt.x(), sizeof(coord_t), 1, file);
                ::fwrite(&pt.y(), sizeof(coord_t), 1, file);
            }
        }
        ::fclose(file);
    }

    static SupportGridPattern deserialize(const std::string &path, int which = -1)
    {
        SupportGridPattern out;
        out.deserialize_(path, which);
        return out;
    }

    // Deserialization constructor
    bool deserialize_(const std::string &path, int which = -1)
    {
        FILE *file = ::fopen(path.c_str(), "rb");
        if (file == nullptr)
            return false;

        m_support_polygons = &m_support_polygons_deserialized;
        m_trimming_polygons = &m_trimming_polygons_deserialized;

        ::fread(&m_support_spacing, 8, 1, file);
        ::fread(&m_support_angle, 8, 1, file);
        uint32_t n_polygons;
        ::fread(&n_polygons, 4, 1, file);
        m_support_polygons_deserialized.reserve(n_polygons);
        int32_t scale = 1;
        for (uint32_t i = 0; i < n_polygons; ++i)
        {
            Polygon poly;
            uint32_t n_points;
            ::fread(&n_points, 4, 1, file);
            poly.points.reserve(n_points);
            for (uint32_t j = 0; j < n_points; ++j)
            {
                coord_t x, y;
                ::fread(&x, sizeof(coord_t), 1, file);
                ::fread(&y, sizeof(coord_t), 1, file);
                poly.points.emplace_back(Point(x * scale, y * scale));
            }
            if (which == -1 || which == i)
                m_support_polygons_deserialized.emplace_back(std::move(poly));
            printf("Polygon %d, area: %lf\n", i, area(poly.points));
        }
        ::fread(&n_polygons, 4, 1, file);
        m_trimming_polygons_deserialized.reserve(n_polygons);
        for (uint32_t i = 0; i < n_polygons; ++i)
        {
            Polygon poly;
            uint32_t n_points;
            ::fread(&n_points, 4, 1, file);
            poly.points.reserve(n_points);
            for (uint32_t j = 0; j < n_points; ++j)
            {
                coord_t x, y;
                ::fread(&x, sizeof(coord_t), 1, file);
                ::fread(&y, sizeof(coord_t), 1, file);
                poly.points.emplace_back(Point(x * scale, y * scale));
            }
            m_trimming_polygons_deserialized.emplace_back(std::move(poly));
        }
        ::fclose(file);

        m_support_polygons_deserialized = simplify_polygons(m_support_polygons_deserialized, false);
        //m_support_polygons_deserialized = to_polygons(union_ex(m_support_polygons_deserialized, false));

        // Create an EdgeGrid, initialize it with projection, initialize signed distance field.
        coord_t grid_resolution = coord_t(scale_(m_support_spacing));
        BoundingBox bbox = get_extents(*m_support_polygons);
        bbox.offset(20);
        bbox.align_to_grid(grid_resolution);
        m_grid.set_bbox(bbox);
        m_grid.create(*m_support_polygons, grid_resolution);
        m_grid.calculate_sdf();
        return true;
    }

    const Polygons &support_polygons() const { return *m_support_polygons; }
    const Polygons &trimming_polygons() const { return *m_trimming_polygons; }
    const EdgeGrid::Grid &grid() const { return m_grid; }

#endif // defined(PREFLIGHT_DEBUG) && ! defined(SUPPORT_USE_AGG_RASTERIZER)

private:
    SupportGridPattern() {}
    SupportGridPattern &operator=(const SupportGridPattern &rhs);

#ifdef SUPPORT_USE_AGG_RASTERIZER
    // Dilate the trimming region (unmask the boundary pixels).
    static std::vector<unsigned char> dilate_trimming_region(const std::vector<unsigned char> &trimming,
                                                             const Vec2i &grid_size)
    {
        std::vector<unsigned char> dilated(trimming.size(), 0);
        for (int r = 1; r + 1 < grid_size.y(); ++r)
            for (int c = 1; c + 1 < grid_size.x(); ++c)
            {
                //int addr = c + r * m_grid_size.x();
                // 4-neighborhood is not sufficient.
                // dilated[addr] = trimming[addr] != 0 && trimming[addr - 1] != 0 && trimming[addr + 1] != 0 && trimming[addr - m_grid_size.x()] != 0 && trimming[addr + m_grid_size.x()] != 0;
                // 8-neighborhood
                int addr = c + (r - 1) * grid_size.x();
                bool b = trimming[addr - 1] != 0 && trimming[addr] != 0 && trimming[addr + 1] != 0;
                addr += grid_size.x();
                b = b && trimming[addr - 1] != 0 && trimming[addr] != 0 && trimming[addr + 1] != 0;
                addr += grid_size.x();
                b = b && trimming[addr - 1] != 0 && trimming[addr] != 0 && trimming[addr + 1] != 0;
                dilated[addr - grid_size.x()] = b;
            }
        return dilated;
    }

    // Seed fill each of the (oversampling x oversampling) block up to the dilated trimming region.
    static void seed_fill_block(std::vector<unsigned char> &grid, Vec2i grid_size,
                                const std::vector<unsigned char> &trimming, const Vec2i &grid_blocks, int oversampling)
    {
        int size = oversampling;
        int stride = grid_size.x();
        for (int block_r = 0; block_r < grid_blocks.y(); ++block_r)
            for (int block_c = 0; block_c < grid_blocks.x(); ++block_c)
            {
                // Propagate the support pixels over the macro cell up to the trimming mask.
                int addr = block_c * size + 1 + (block_r * size + 1) * stride;
                unsigned char *grid_data = grid.data() + addr;
                const unsigned char *mask_data = trimming.data() + addr;
// Top to bottom propagation.
#define PROPAGATION_STEP(offset)                                       \
    do                                                                 \
    {                                                                  \
        int addr = r * stride + c;                                     \
        int addr2 = addr + offset;                                     \
        if (grid_data[addr2] && !mask_data[addr] && !mask_data[addr2]) \
            grid_data[addr] = 1;                                       \
    } while (0);
                for (int r = 0; r < size; ++r)
                {
                    if (r > 0)
                        for (int c = 0; c < size; ++c)
                            PROPAGATION_STEP(-stride);
                    for (int c = 1; c < size; ++c)
                        PROPAGATION_STEP(-1);
                    for (int c = size - 2; c >= 0; --c)
                        PROPAGATION_STEP(+1);
                }
                // Bottom to top propagation.
                for (int r = size - 2; r >= 0; --r)
                {
                    for (int c = 0; c < size; ++c)
                        PROPAGATION_STEP(+stride);
                    for (int c = 1; c < size; ++c)
                        PROPAGATION_STEP(-1);
                    for (int c = size - 2; c >= 0; --c)
                        PROPAGATION_STEP(+1);
                }
#undef PROPAGATION_STEP
            }
    }
#endif // SUPPORT_USE_AGG_RASTERIZER

    // Sample one internal point per expolygon.
    // A complete offset is computed to get each point.
    static Points island_samples(const ExPolygons &expolygons)
    {
        Points pts;
        pts.reserve(expolygons.size());
        for (const ExPolygon &expoly : expolygons)
            if (expoly.contour.points.size() > 2)
            {
                Polygons polygons = offset(expoly, -20.f);
                for (const Polygon &poly : polygons)
                    if (!poly.points.empty())
                    {
                        // Take a small fixed number of samples of this polygon for robustness.
                        int num_points = int(poly.points.size());
                        int num_samples = std::min(num_points, 4);
                        int stride = num_points / num_samples;
                        for (int i = 0; i < num_points; i += stride)
                            pts.push_back(poly.points[i]);
                        break;
                    }
            }
        // Sort the points lexicographically, so a binary search could be used to locate points inside a bounding box.
        std::sort(pts.begin(), pts.end());
        return pts;
    }

    SupportMaterialStyle m_style;
    const Polygons *m_support_polygons;
    const Polygons *m_trimming_polygons;
    Polygons m_support_polygons_rotated;
    Polygons m_trimming_polygons_rotated;
    // Angle in radians, by which the whole support is rotated.
    coordf_t m_support_angle;
    // X spacing of the support lines parallel with the Y axis.
    coordf_t m_support_spacing;
    coordf_t m_extrusion_width;
    // For snug supports: Morphological closing of support areas.
    coordf_t m_support_material_closing_radius;

#ifdef SUPPORT_USE_AGG_RASTERIZER
    Vec2i m_grid_size;
    double m_pixel_size;
    BoundingBox m_bbox;
    std::vector<unsigned char> m_grid2;
#else  // SUPPORT_USE_AGG_RASTERIZER
    Luminary::EdgeGrid::Grid m_grid;
#endif // SUPPORT_USE_AGG_RASTERIZER

#ifdef PREFLIGHT_DEBUG
    // support for deserialization of m_support_polygons, m_trimming_polygons
    Polygons m_support_polygons_deserialized;
    Polygons m_trimming_polygons_deserialized;
#endif /* PREFLIGHT_DEBUG */
};

std::vector<Polygons> PrintObjectSupportMaterial::buildplate_covered(const PrintObject &object) const
{
    // Build support on a build plate only? If so, then collect and union all the surfaces below the current layer.
    // Unfortunately this is an inherently serial process.
    const bool buildplate_only = this->build_plate_only();
    std::vector<Polygons> buildplate_covered;
    if (buildplate_only)
    {
        BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::buildplate_covered() - start";
        buildplate_covered.assign(object.layers().size(), Polygons());
        for (size_t layer_id = 1; layer_id < object.layers().size(); ++layer_id)
        {
            const Layer &lower_layer = *object.layers()[layer_id - 1];
            // Merge the new slices with the preceding slices.
            // Apply the safety offset to the newly added polygons, so they will connect
            // with the polygons collected before,
            // but don't apply the safety offset during the union operation as it would
            // inflate the polygons over and over.
            Polygons &covered = buildplate_covered[layer_id];
            covered = buildplate_covered[layer_id - 1];
            polygons_append(covered, offset(lower_layer.lslices, scale_(0.01)));
            covered = union_(covered);
        }
        BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::buildplate_covered() - end";
    }
    return buildplate_covered;
}

struct SupportAnnotations
{
    SupportAnnotations(const PrintObject &object, const std::vector<Polygons> &buildplate_covered)
        : enforcers_layers(object.slice_support_enforcers())
        , blockers_layers(object.slice_support_blockers())
        , buildplate_covered(buildplate_covered)
    {
        // Append custom supports.
        object.project_and_append_custom_facets(false, TriangleStateType::ENFORCER, enforcers_layers);
        object.project_and_append_custom_facets(false, TriangleStateType::BLOCKER, blockers_layers);
        object.project_and_append_custom_facets(false, TriangleStateType::ORGANIC_ENFORCER, tree_enforcers_layers);
        object.project_and_append_custom_facets(false, TriangleStateType::BAOBAB_ENFORCER, tree_enforcers_layers);
        object.project_and_append_custom_facets(false, TriangleStateType::GRID_ENFORCER, grid_enforcers_layers);
    }

    std::vector<Polygons> enforcers_layers;
    std::vector<Polygons> blockers_layers;
    // Facets painted for either tree type, Organic or Baobab.
    std::vector<Polygons> tree_enforcers_layers;
    std::vector<Polygons> grid_enforcers_layers;
    const std::vector<Polygons> &buildplate_covered;
};

struct SlicesMarginCache
{
    float offset{-1};
    // Trimming polygons, including possibly the "build plate only" mask.
    Polygons polygons;
    // Trimming polygons, without the "build plate only" mask. If empty, use polygons.
    Polygons all_polygons;
};

// Tuple: overhang_polygons, contact_polygons, snug_enforcer_polygons, grid_enforcer_polygons, no_interface_offset
// no_interface_offset: minimum of external perimeter widths
static inline std::tuple<Polygons, Polygons, Polygons, Polygons, float> detect_overhangs(
    const Layer &layer, const size_t layer_id, const Polygons &lower_layer_polygons, const PrintConfig &print_config,
    const PrintObjectConfig &object_config, SupportAnnotations &annotations, SlicesMarginCache &slices_margin,
    const double gap_xy
#ifdef PREFLIGHT_DEBUG
    ,
    size_t iRun
#endif // PREFLIGHT_DEBUG
)
{
    // Snug overhang polygons.
    Polygons overhang_polygons;
    // Expanded for stability, trimmed by gap_xy.
    Polygons contact_polygons;
    // Snug enforcers (ENFORCER type) projected to overhangs, trimmed
    Polygons snug_enforcer_polygons;
    // Grid enforcers (GRID_ENFORCER type) projected to overhangs, trimmed
    Polygons grid_enforcer_polygons;

    const bool support_auto = object_config.support_material.value && object_config.support_material_auto.value;
    const bool buildplate_only = !annotations.buildplate_covered.empty();

    // If user specified a custom angle threshold, convert it to radians.
    // Zero means automatic overhang detection.
    const double threshold_rad = (object_config.support_material_threshold.value > 0)
                                     ? M_PI * double(object_config.support_material_threshold.value + 1) / 180.
                                     : // +1 makes the threshold inclusive
                                     0.;
    float no_interface_offset = 0.f;

    if (layer_id == 0)
    {
        // This is the first object layer, so the object is being printed on a raft and
        // we're here just to get the object footprint for the raft.
        // Don't fill in the holes. The user may apply a higher raft_expansion if one wants a better 1st layer adhesion.
        overhang_polygons = to_polygons(layer.lslices);
        // Expand for better stability.
        contact_polygons = object_config.raft_expansion.value > 0
                               ? expand(overhang_polygons, scaled<float>(object_config.raft_expansion.value))
                               : overhang_polygons;
    }
    else if (!layer.regions().empty())
    {
        // Generate overhang / contact_polygons for non-raft layers.
        const Layer &lower_layer = *layer.lower_layer;
        const bool has_enforcer = (!annotations.enforcers_layers.empty() &&
                                   !annotations.enforcers_layers[layer_id].empty()) ||
                                  (!annotations.grid_enforcers_layers.empty() &&
                                   !annotations.grid_enforcers_layers[layer_id].empty());

        // Cache support trimming polygons derived from lower layer polygons, possible merged with "on build plate only" trimming polygons.
        auto slices_margin_update = [&slices_margin, &lower_layer, &lower_layer_polygons, buildplate_only, has_enforcer,
                                     &annotations, layer_id](float slices_margin_offset, float no_interface_offset)
        {
            if (slices_margin.offset != slices_margin_offset)
            {
                slices_margin.offset = slices_margin_offset;
                slices_margin.polygons =
                    (slices_margin_offset == 0.f)
                        ? lower_layer_polygons
                        :
                        // What is the purpose of no_interface_offset? Likely to not trim the contact layer by lower layer regions that are too thin to extrude?
                        offset2(lower_layer.lslices, -no_interface_offset * 0.5f,
                                slices_margin_offset + no_interface_offset * 0.5f, SUPPORT_SURFACES_OFFSET_PARAMETERS);
                if (buildplate_only && !annotations.buildplate_covered[layer_id].empty())
                {
                    if (has_enforcer)
                        // Make a backup of trimming polygons before enforcing "on build plate only".
                        slices_margin.all_polygons = slices_margin.polygons;
                    // Trim the inflated contact surfaces by the top surfaces as well.
                    slices_margin.polygons = union_(slices_margin.polygons, annotations.buildplate_covered[layer_id]);
                }
            }
        };

        no_interface_offset = std::accumulate(
            layer.regions().begin(), layer.regions().end(), FLT_MAX, [](float acc, const LayerRegion *layerm)
            { return std::min(acc, float(layerm->flow(frExternalPerimeter).scaled_width())); });

        // Snug: a strip narrower than one support line (a surface barely past the threshold
        // angle, a speck, or a painted slope) prints as a sliver contact over a toothpick
        // column. Widen such pieces by one support line, beyond the wall below, so the column
        // and its contact print at full width. Grid snaps to its cells and needs none of this.
        // The widened band is subject to the same blockers, tree-painted keepout (Organic and
        // Baobab paint belong to the tree passes) and (on the auto path) build-plate-only mask the
        // strip itself was, since it grows past them.
        auto snug_widen = [&](Polygons &polys, bool auto_path)
        {
            const float sw = float(support_material_flow(layer.object(), float(layer.height)).scaled_width());
            // Miter joins keep a convex corner a corner under the opening; square joins would
            // chamfer it and report the chamfer triangle as a thin piece.
            Polygons thick = opening(polys, 0.5f * sw, JoinType::Miter, 3.);
            Polygons thin = diff(polys, expand(thick, float(SCALED_EPSILON)));
            // Offset residue is far smaller than any strip worth a column.
            remove_small(thin, 0.02 * double(sw) * double(sw));
            if (thin.empty())
                return;
            Polygons widened = diff(expand(thin, sw), lower_layer_polygons);
            if (!annotations.blockers_layers.empty() && !annotations.blockers_layers[layer_id].empty())
                widened = diff(widened,
                               expand(union_(annotations.blockers_layers[layer_id]), float(1000. * SCALED_EPSILON)));
            if (!annotations.tree_enforcers_layers.empty() && !annotations.tree_enforcers_layers[layer_id].empty())
                widened = diff(widened, expand(union_(annotations.tree_enforcers_layers[layer_id]),
                                               float(1000. * SCALED_EPSILON)));
            if (auto_path && buildplate_only && !annotations.buildplate_covered[layer_id].empty())
                widened = diff(widened, annotations.buildplate_covered[layer_id]);
            if (debug_enabled(DBG_SUPPORT))
                dbg_log(DBG_SUPPORT, layer.print_z, "SNUG-WIDEN", "pieces=%zu area_thin=%.3f area_widened=%.3f",
                        thin.size(), unscaled<double>(unscaled<double>(area(thin))),
                        unscaled<double>(unscaled<double>(area(widened))));
            polys = union_(polys, widened);
        };

        float lower_layer_offset = 0;
        for (LayerRegion *layerm : layer.regions())
        {
            // Extrusion width accounts for the roundings of the extrudates.
            // It is the maximum widh of the extrudate.
            float fw = float(layerm->flow(frExternalPerimeter).scaled_width());
            lower_layer_offset = (support_auto &&
                                  layer_id < (size_t) object_config.support_material_enforce_layers.value)
                                     ?
                                     // Enforce a full possible support, ignore the overhang angle.
                                     0.f
                                     : (threshold_rad > 0. ?
                                                           // Overhang defined by an angle.
                                            float(scale_(lower_layer.height / tan(threshold_rad)))
                                                           :
                                                           // Overhang defined by half the extrusion width.
                                            0.5f * fw);
            // Overhang polygons for this layer and region.
            Polygons diff_polygons;
            Polygons layerm_polygons = to_polygons(layerm->slices().surfaces);
            if (lower_layer_offset == 0.f)
            {
                // Support everything.
                diff_polygons = diff(layerm_polygons, lower_layer_polygons);
                if (buildplate_only)
                {
                    // Don't support overhangs above the top surfaces.
                    // This step is done before the contact surface is calculated by growing the overhang region.
                    diff_polygons = diff(diff_polygons, annotations.buildplate_covered[layer_id]);
                }
            }
            else if (support_auto)
            {
                // Get the regions needing a suport, collapse very tiny spots.
                diff_polygons = diff(layerm_polygons, expand(lower_layer_polygons, lower_layer_offset,
                                                             SUPPORT_SURFACES_OFFSET_PARAMETERS));
                if (buildplate_only && !annotations.buildplate_covered[layer_id].empty())
                {
                    // Don't support overhangs above the top surfaces.
                    // This step is done before the contact surface is calculated by growing the overhang region.
                    diff_polygons = diff(diff_polygons, annotations.buildplate_covered[layer_id]);
                }
                if (!diff_polygons.empty())
                {
                    // Offset the support regions back to a full overhang, restrict them to the full overhang.
                    // This is done to increase size of the supporting columns below, as they are calculated by
                    // propagating these contact surfaces downwards.
                    diff_polygons = diff(intersection(expand(diff_polygons, lower_layer_offset,
                                                             SUPPORT_SURFACES_OFFSET_PARAMETERS),
                                                      layerm_polygons),
                                         lower_layer_polygons);
                }
            }

            if (diff_polygons.empty())
                continue;

            // Apply the "support blockers".
            if (!annotations.blockers_layers.empty() && !annotations.blockers_layers[layer_id].empty())
            {
                // Expand the blocker a bit. Custom blockers produce strips
                // spanning just the projection between the two slices.
                // Subtracting them as they are may leave unwanted narrow
                // residues of diff_polygons that would then be supported.
                diff_polygons = diff(diff_polygons, expand(union_(annotations.blockers_layers[layer_id]),
                                                           float(1000. * SCALED_EPSILON)));
            }

            // Regions painted for a tree type, Organic or Baobab, belong to the tree passes, not to
            // PrintObjectSupportMaterial. Treat them as blockers to prevent sparse infill support
            // underneath tree branches.
            if (!annotations.tree_enforcers_layers.empty() && !annotations.tree_enforcers_layers[layer_id].empty())
            {
                diff_polygons = diff(diff_polygons, expand(union_(annotations.tree_enforcers_layers[layer_id]),
                                                           float(1000. * SCALED_EPSILON)));
            }

#ifdef PREFLIGHT_DEBUG
            {
                ::Luminary::SVG svg(debug_out_path("support-top-contacts-raw-run%d-layer%d-region%d.svg", iRun,
                                                   layer_id,
                                                   std::find_if(layer.regions().begin(), layer.regions().end(),
                                                                [layerm](const LayerRegion *other)
                                                                { return other == layerm; }) -
                                                       layer.regions().begin()),
                                    get_extents(diff_polygons));
                Luminary::ExPolygons expolys = union_ex(diff_polygons);
                svg.draw(expolys);
            }
#endif /* PREFLIGHT_DEBUG */

            if (object_config.dont_support_bridges)
                // Bridge detection covers perimeters and bridge fill surfaces, not gap fill that bridges.
                remove_bridges_from_contacts(print_config, lower_layer, *layerm, fw, diff_polygons);

            if (diff_polygons.empty())
                continue;

#ifdef PREFLIGHT_DEBUG
            Luminary::SVG::export_expolygons(
                debug_out_path("support-top-contacts-filtered-run%d-layer%d-region%d-z%f.svg", iRun, layer_id,
                               std::find_if(layer.regions().begin(), layer.regions().end(),
                                            [layerm](const LayerRegion *other) { return other == layerm; }) -
                                   layer.regions().begin(),
                               layer.print_z),
                union_ex(diff_polygons));
#endif /* PREFLIGHT_DEBUG */

            if (object_config.support_material_style == smsSnug)
                snug_widen(diff_polygons, true);

            // Stored for every layer: the overhang contour feeds the support columns as well as the
            // contact loops.
            polygons_append(overhang_polygons, diff_polygons);

            // Let's define the required contact area by using a max gap of half the upper
            // extrusion width and extending the area according to the configured margin.
            // We increment the area in steps because we don't want our support to overflow
            // on the other side of the object (if it's very thin).
            {
                // The margin is trimmed with lower_layer only. A support layer sitting lower than
                // lower_layer may need a larger area than this yields.
                slices_margin_update(std::min(lower_layer_offset, float(scale_(gap_xy))), no_interface_offset);
                // Offset the contact polygons outside.
                diff_polygons = diff(diff_polygons, slices_margin.polygons);
            }
            polygons_append(contact_polygons, diff_polygons);
        } // for each layer.region

        // This allows each enforcer type to be processed with its native style in fill_contact_layer()

        // Helper lambda to process enforcer polygons
        auto process_enforcers = [&](const Polygons &enforcer_src, bool snug) -> Polygons
        {
            if (enforcer_src.empty())
                return {};
            // Use config value for minimum area filtering
            Polygons filtered_src = enforcer_src;
            if (object_config.support_material_min_area.value > 0)
            {
                const double min_enforcer_area = scaled<double>(
                    scaled<double>(object_config.support_material_min_area.value));
                remove_small(filtered_src, min_enforcer_area);
                if (filtered_src.empty())
                    return {};
            }
            Polygons result =
                diff(intersection(layer.lslices, filtered_src),
                     // Inflate just a tiny bit to avoid intersection of the overhang areas with the object.
                     expand(lower_layer_polygons, 0.05f * no_interface_offset, SUPPORT_SURFACES_OFFSET_PARAMETERS));
            if (!result.empty())
            {
                if (snug)
                    snug_widen(result, false);
                polygons_append(overhang_polygons, result);
                slices_margin_update(std::min(lower_layer_offset, float(scale_(gap_xy))), no_interface_offset);
                polygons_append(contact_polygons,
                                diff(result, slices_margin.all_polygons.empty() ? slices_margin.polygons
                                                                                : slices_margin.all_polygons));
            }
            return result;
        };

        // Process Snug enforcers (ENFORCER type)
        if (!annotations.enforcers_layers.empty() && !annotations.enforcers_layers[layer_id].empty())
        {
            snug_enforcer_polygons = process_enforcers(annotations.enforcers_layers[layer_id], true);
        }

        // Process Grid enforcers (GRID_ENFORCER type)
        if (!annotations.grid_enforcers_layers.empty() && !annotations.grid_enforcers_layers[layer_id].empty())
        {
            grid_enforcer_polygons = process_enforcers(annotations.grid_enforcers_layers[layer_id], false);
        }
    }

    return std::make_tuple(std::move(overhang_polygons), std::move(contact_polygons), std::move(snug_enforcer_polygons),
                           std::move(grid_enforcer_polygons), no_interface_offset);
}

// Allocate the support contact layer under an overhang layer, or return nullptr when the
// contact would land below the first layer height.
static inline SupportGeneratorLayer *new_contact_layer(const SlicingParameters &slicing_params,
                                                       const coordf_t support_layer_height_min, const Layer &layer,
                                                       SupportGeneratorLayerStorage &layer_storage)
{
    double print_z, bottom_z, height;
    assert(layer.id() >= slicing_params.raft_layers());
    size_t layer_id = layer.id() - slicing_params.raft_layers();

    if (layer_id == 0)
    {
        // This is a raft contact layer sitting directly on the print bed.
        assert(slicing_params.has_raft());
        print_z = slicing_params.raft_contact_top_z;
        bottom_z = slicing_params.raft_interface_top_z;
        height = slicing_params.contact_raft_layer_height;
    }
    else if (slicing_params.soluble_interface)
    {
        // Align the contact surface height with a layer immediately below the supported layer.
        // Interface layer will be synchronized with the object.
        print_z = layer.bottom_z();
        height = layer.lower_layer->height;
        bottom_z = (layer_id == 1) ? slicing_params.object_print_z_min : layer.lower_layer->lower_layer->print_z;
    }
    else
    {
        print_z = layer.bottom_z() - slicing_params.gap_support_object;
        bottom_z = print_z;
        height = 0.;
        // Ignore this contact area if it's too low.
        // Don't want to print a layer below the first layer height as it may not stick well.
        if (print_z < slicing_params.first_print_layer_height - EPSILON)
        {
            // This contact layer is below the first layer height, therefore not printable. Don't support this surface.
            return nullptr;
        }
        const bool has_raft = slicing_params.raft_layers() > 1;
        const coordf_t min_print_z = has_raft ? slicing_params.raft_contact_top_z
                                              : slicing_params.first_print_layer_height;
        if (print_z < min_print_z + support_layer_height_min)
        {
            // Align the layer with the 1st layer height or the raft contact layer.
            // With raft active, any contact layer below the raft_contact_top_z will be brought to raft_contact_top_z to extend the raft area.
            print_z = min_print_z;
            bottom_z = has_raft ? slicing_params.raft_interface_top_z : 0;
            height = has_raft ? slicing_params.contact_raft_layer_height : min_print_z;
        }
        else
        {
            // Don't know the height of the top contact layer yet. The top contact layer is printed with a normal flow and
            // its height will be set adaptively later on.
        }
    }

    SupportGeneratorLayer &new_layer = layer_storage.allocate(SupporLayerType::TopContact);
    new_layer.idx_object_layer_above = layer_id;
    new_layer.print_z = print_z;
    new_layer.bottom_z = bottom_z;
    new_layer.height = height;
    return &new_layer;
}

static inline void fill_contact_layer(
    SupportGeneratorLayer &new_layer, size_t layer_id, const SlicingParameters &slicing_params,
    const PrintObjectConfig &object_config, const SlicesMarginCache &slices_margin, const Polygons &overhang_polygons,
    const Polygons &contact_polygons,
    const Polygons &snug_enforcer_polygons, // Snug enforcers - process with smsSnug style
    const Polygons &grid_enforcer_polygons, // Grid enforcers - process with smsGrid style
    const Polygons &lower_layer_polygons, const Flow &support_material_flow, float no_interface_offset
#ifdef PREFLIGHT_DEBUG
    ,
    size_t iRun, const Layer &layer
#endif // PREFLIGHT_DEBUG
)
{
    const SupportGridParams grid_params(object_config, support_material_flow);

    Polygons lower_layer_polygons_for_dense_interface_cache;
    auto lower_layer_polygons_for_dense_interface = [&lower_layer_polygons_for_dense_interface_cache,
                                                     &lower_layer_polygons, no_interface_offset]() -> const Polygons &
    {
        if (lower_layer_polygons_for_dense_interface_cache.empty())
            lower_layer_polygons_for_dense_interface_cache = opening(lower_layer_polygons, no_interface_offset * 0.5f,
                                                                     no_interface_offset * (0.6f + 0.5f),
                                                                     SUPPORT_SURFACES_OFFSET_PARAMETERS);
        return lower_layer_polygons_for_dense_interface_cache;
    };

    // Stretch support islands into a grid, trim them.
    SupportGridPattern support_grid_pattern(&contact_polygons, &slices_margin.polygons, grid_params);
    // 1) Contact polygons will be projected down. To keep the interface and base layers from growing, return a contour a tiny bit smaller than the grid cells.
    new_layer.contact_polygons = std::make_unique<Polygons>(
        support_grid_pattern.extract_support(grid_params.expansion_to_propagate, true
#ifdef PREFLIGHT_DEBUG
                                             ,
                                             "top_contact_polygons", iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
                                             ));
    // 2) infill polygons, expand them by half the extrusion width + a tiny bit of extra.
    bool reduce_interfaces = object_config.support_material_style.value == smsGrid && layer_id > 0 &&
                             !slicing_params.soluble_interface;
    if (reduce_interfaces)
    {
        // Reduce the amount of dense interfaces: Do not generate dense interfaces below overhangs with 60% overhang of the extrusions.
        Polygons dense_interface_polygons = diff(overhang_polygons, lower_layer_polygons_for_dense_interface());
        if (!dense_interface_polygons.empty())
        {
            dense_interface_polygons = diff(
                // Regularize the contour.
                expand(dense_interface_polygons, no_interface_offset * 0.1f), slices_margin.polygons);
            // Support islands, to be stretched into a grid.
            // The regularization above may stretch the dense interface outside the contact polygons,
            // so trim it back to them.
            Polygons dense_interface_polygons_trimmed = intersection(dense_interface_polygons,
                                                                     *new_layer.contact_polygons);
            // Stretch support islands into a grid, trim them.
            SupportGridPattern support_grid_pattern(&dense_interface_polygons_trimmed, &slices_margin.polygons,
                                                    grid_params);
            new_layer.polygons = support_grid_pattern.extract_support(grid_params.expansion_to_slice, false
#ifdef PREFLIGHT_DEBUG
                                                                      ,
                                                                      "top_contact_polygons2", iRun, layer_id,
                                                                      layer.print_z
#endif // PREFLIGHT_DEBUG
            );
#ifdef PREFLIGHT_DEBUG
            SVG::export_expolygons(
                debug_out_path("support-top-contacts-final1-run%d-layer%d-z%f.svg", iRun, layer_id, layer.print_z),
                {{{union_ex(lower_layer_polygons)}, {"lower_layer_polygons", "gray", 0.2f}},
                 {{union_ex(*new_layer.contact_polygons)}, {"new_layer.contact_polygons", "yellow", 0.5f}},
                 {{union_ex(slices_margin.polygons)}, {"slices_margin_cached", "blue", 0.5f}},
                 {{union_ex(dense_interface_polygons)}, {"dense_interface_polygons", "green", 0.5f}},
                 {{union_safety_offset_ex(new_layer.polygons)},
                  {"new_layer.polygons", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
            //support_grid_pattern.serialize(debug_out_path("support-top-contacts-final-run%d-layer%d-z%f.bin", iRun, layer_id, layer.print_z));
            SVG::export_expolygons(
                debug_out_path("support-top-contacts-final2-run%d-layer%d-z%f.svg", iRun, layer_id, layer.print_z),
                {{{union_ex(lower_layer_polygons)}, {"lower_layer_polygons", "gray", 0.2f}},
                 {{union_ex(*new_layer.contact_polygons)}, {"new_layer.contact_polygons", "yellow", 0.5f}},
                 {{union_ex(contact_polygons)}, {"contact_polygons", "blue", 0.5f}},
                 {{union_ex(dense_interface_polygons)}, {"dense_interface_polygons", "green", 0.5f}},
                 {{union_safety_offset_ex(new_layer.polygons)},
                  {"new_layer.polygons", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */
        }
    }
    else
    {
        new_layer.polygons = support_grid_pattern.extract_support(grid_params.expansion_to_slice, true
#ifdef PREFLIGHT_DEBUG
                                                                  ,
                                                                  "top_contact_polygons3", iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
        );
    }

    // Helper lambda to process enforcers with a specific style
    // dest_enforcers: style-specific enforcer field to store results for propagation
    auto process_enforcers_with_style = [&](const Polygons &enforcer_polys, SupportMaterialStyle style,
                                            std::unique_ptr<Polygons> &dest_enforcers, const char *debug_name)
    {
        // Use all_polygons if available, otherwise fall back to polygons (per SlicesMarginCache comment)
        const Polygons &margin_polygons = slices_margin.all_polygons.empty() ? slices_margin.polygons
                                                                             : slices_margin.all_polygons;
        if (!enforcer_polys.empty() && margin_polygons.empty() && layer_id > 0)
            DBG_COUNT("SUPPORT_ENFORCER_SKIPPED_EMPTY_MARGIN");
        if (enforcer_polys.empty() || margin_polygons.empty() || layer_id == 0)
            return;

        // Create grid params with the specified style
        SupportGridParams style_grid_params(object_config, support_material_flow);
        const_cast<SupportMaterialStyle &>(style_grid_params.style) = style;

        SupportGridPattern support_grid_pattern(&enforcer_polys, &margin_polygons, style_grid_params);

        // 1) Contact polygons will be projected down - store in style-specific field
        Polygons contact_extracted = support_grid_pattern.extract_support(style_grid_params.expansion_to_propagate, true
#ifdef PREFLIGHT_DEBUG
                                                                          ,
                                                                          debug_name, iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
        );

        // Store in style-specific enforcer field for proper propagation
        if (dest_enforcers)
            append(*dest_enforcers, contact_extracted);
        else
            dest_enforcers = std::make_unique<Polygons>(std::move(contact_extracted));

        // Also store in generic enforcer_polygons for backward compatibility (interface generation)
        if (new_layer.enforcer_polygons)
            append(*new_layer.enforcer_polygons, contact_extracted);
        else
            new_layer.enforcer_polygons = std::make_unique<Polygons>(contact_extracted);

        // 2) infill polygons
        Polygons new_polygons;
        bool style_reduce_interfaces = (style == smsGrid) && layer_id > 0 && !slicing_params.soluble_interface;

        if (style_reduce_interfaces)
        {
            Polygons dense_interface_polygons = diff(enforcer_polys, lower_layer_polygons_for_dense_interface());
            if (!dense_interface_polygons.empty())
            {
                dense_interface_polygons = diff(expand(dense_interface_polygons, no_interface_offset * 0.1f),
                                                margin_polygons);
                Polygons dense_interface_polygons_trimmed = intersection(dense_interface_polygons, *dest_enforcers);
                SupportGridPattern dense_grid_pattern(&dense_interface_polygons_trimmed, &margin_polygons,
                                                      style_grid_params);
                new_polygons = dense_grid_pattern.extract_support(style_grid_params.expansion_to_slice, false
#ifdef PREFLIGHT_DEBUG
                                                                  ,
                                                                  debug_name, iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
                );
            }
        }
        else
        {
            new_polygons = support_grid_pattern.extract_support(style_grid_params.expansion_to_slice, true
#ifdef PREFLIGHT_DEBUG
                                                                ,
                                                                debug_name, iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
            );
        }

        bool needs_union = !new_layer.polygons.empty();
        append(new_layer.polygons, std::move(new_polygons));
        if (needs_union)
            new_layer.polygons = union_(new_layer.polygons);
    };

    // Process Snug enforcers with smsSnug style - store in snug_enforcer_polygons for proper propagation
    process_enforcers_with_style(snug_enforcer_polygons, smsSnug, new_layer.snug_enforcer_polygons, "snug_enforcer");

    // Process Grid enforcers with smsGrid style - store in grid_enforcer_polygons for proper propagation
    process_enforcers_with_style(grid_enforcer_polygons, smsGrid, new_layer.grid_enforcer_polygons, "grid_enforcer");

#ifdef PREFLIGHT_DEBUG
    SVG::export_expolygons(debug_out_path("support-top-contacts-final0-run%d-layer%d-z%f.svg", iRun, layer_id,
                                          layer.print_z),
                           {{{union_ex(lower_layer_polygons)}, {"lower_layer_polygons", "gray", 0.2f}},
                            {{union_ex(*new_layer.contact_polygons)}, {"new_layer.contact_polygons", "yellow", 0.5f}},
                            {{union_ex(contact_polygons)}, {"contact_polygons", "blue", 0.5f}},
                            {{union_ex(overhang_polygons)}, {"overhang_polygons", "green", 0.5f}},
                            {{union_safety_offset_ex(new_layer.polygons)},
                             {"new_layer.polygons", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */

    // Even after the contact layer was expanded into a grid, some of the contact islands may be too tiny to be extruded.
    // Remove those tiny islands from new_layer.polygons and new_layer.contact_polygons.

    // Store the overhang polygons.
    // The overhang polygons are used in the path generator for planning of the contact loops.
    // if (this->has_contact_loops()). Compared to "polygons", "overhang_polygons" are snug.
    new_layer.overhang_polygons = std::make_unique<Polygons>(std::move(overhang_polygons));
    // No need to set again here - already accumulated from both snug and grid enforcers
}

// Merge close contact layers conservatively: If two layers are closer than the minimum allowed print layer height (the min_layer_height parameter),
// the top contact layer is merged into the bottom contact layer.
static void merge_contact_layers(const SlicingParameters &slicing_params, double support_layer_height_min,
                                 SupportGeneratorLayersPtr &layers)
{
    // Order the contact layers by print_z.
    std::sort(layers.begin(), layers.end(), [](const SupportGeneratorLayer *l1, const SupportGeneratorLayer *l2)
              { return l1->print_z < l2->print_z; });

    int i = 0;
    int k = 0;
    {
        // Find the span of layers, which are to be printed at the first layer height.
        int j = 0;
        for (; j < (int) layers.size() &&
               layers[j]->print_z < slicing_params.first_print_layer_height + support_layer_height_min - EPSILON;
             ++j)
            ;
        if (j > 0)
        {
            // Merge the layers layers (0) to (j - 1) into the layers[0].
            SupportGeneratorLayer &dst = *layers.front();
            for (int u = 1; u < j; ++u)
                dst.merge(std::move(*layers[u]));
            // Snap the first layer to the 1st layer height.
            dst.print_z = slicing_params.first_print_layer_height;
            dst.height = slicing_params.first_print_layer_height;
            dst.bottom_z = 0;
            ++k;
        }
        i = j;
    }
    for (; i < int(layers.size()); ++k)
    {
        // Find the span of layers closer than m_support_layer_height_min.
        int j = i + 1;
        coordf_t zmax = layers[i]->print_z + support_layer_height_min + EPSILON;
        for (; j < (int) layers.size() && layers[j]->print_z < zmax; ++j)
            ;
        if (i + 1 < j)
        {
            // Merge the layers layers (i + 1) to (j - 1) into the layers[i].
            SupportGeneratorLayer &dst = *layers[i];
            for (int u = i + 1; u < j; ++u)
                dst.merge(std::move(*layers[u]));
        }
        if (k < i)
            layers[k] = layers[i];
        i = j;
    }
    if (k < (int) layers.size())
        layers.erase(layers.begin() + k, layers.end());
}

// Generate top contact layers supporting overhangs.
// For a soluble interface material synchronize the layer heights with the object, otherwise leave the layer height undefined.
// If supports over bed surface only are requested, don't generate contact layers over an object.
SupportGeneratorLayersPtr PrintObjectSupportMaterial::top_contact_layers(
    const PrintObject &object, const std::vector<Polygons> &buildplate_covered,
    SupportGeneratorLayerStorage &layer_storage) const
{
#ifdef PREFLIGHT_DEBUG
    static int iRun = 0;
    ++iRun;
#define PREFLIGHT_IRUN , iRun
#endif /* PREFLIGHT_DEBUG */

    // Slice support enforcers / support blockers.
    SupportAnnotations annotations(object, buildplate_covered);

    // Output layers, sorted by top Z.
    SupportGeneratorLayersPtr contact_out;

    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::top_contact_layers() in parallel - start";
    // Determine top contact areas.
    // If generating raft only (no support), only calculate top contact areas for the 0th layer.
    // If having a raft, start with 0th layer, otherwise with 1st layer.
    // Note that layer_id < layer->id when raft_layers > 0 as the layer->id incorporates the raft layers.
    // So layer_id == 0 means first object layer and layer->id == 0 means first print layer if there are no explicit raft layers.
    size_t num_layers = this->has_support() ? object.layer_count() : 1;
    // One contact layer per overhang layer.
    contact_out.assign(num_layers, nullptr);
    tbb::parallel_for(
        tbb::blocked_range<size_t>(this->has_raft() ? 0 : 1, num_layers),
        [this, &object, &annotations, &layer_storage, &contact_out](const tbb::blocked_range<size_t> &range)
        {
            for (size_t layer_id = range.begin(); layer_id < range.end(); ++layer_id)
            {
                const Layer &layer = *object.layers()[layer_id];
                Polygons lower_layer_polygons = (layer_id == 0) ? Polygons()
                                                                : to_polygons(object.layers()[layer_id - 1]->lslices);
                SlicesMarginCache slices_margin;

                auto [overhang_polygons, contact_polygons, snug_enforcer_polygons, grid_enforcer_polygons,
                      no_interface_offset] = detect_overhangs(layer, layer_id, lower_layer_polygons, *m_print_config,
                                                              *m_object_config, annotations, slices_margin,
                                                              m_support_params.gap_xy
#ifdef PREFLIGHT_DEBUG
                                                              ,
                                                              iRun
#endif // PREFLIGHT_DEBUG
                );

                // Now apply the contact areas to the layer where they need to be made.
                if (!contact_polygons.empty() || !overhang_polygons.empty())
                {
                    SupportGeneratorLayer *new_layer = new_contact_layer(m_slicing_params,
                                                                         m_support_params.support_layer_height_min,
                                                                         layer, layer_storage);
                    if (new_layer)
                    {
                        fill_contact_layer(*new_layer, layer_id, m_slicing_params, *m_object_config, slices_margin,
                                           overhang_polygons, contact_polygons, snug_enforcer_polygons,
                                           grid_enforcer_polygons, lower_layer_polygons,
                                           m_support_params.support_material_flow, no_interface_offset
#ifdef PREFLIGHT_DEBUG
                                           ,
                                           iRun, layer
#endif // PREFLIGHT_DEBUG
                        );
                        // Insert new layer even if there is no interface generated: Likely the support angle is not steep enough to require dense interface,
                        // however generating a sparse support will be useful for the object stability.
                        // if (! new_layer->polygons.empty())
                        contact_out[layer_id] = new_layer;
                    }
                }
            }
        });

    // Compress contact_out, remove the nullptr items.
    remove_nulls(contact_out);

    // Merge close contact layers conservatively: If two layers are closer than the minimum allowed print layer height (the min_layer_height parameter),
    // the top contact layer is merged into the bottom contact layer.
    merge_contact_layers(m_slicing_params, m_support_params.support_layer_height_min, contact_out);

    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::top_contact_layers() in parallel - end";

    return contact_out;
}

// Find the bottom contact layers above the top surfaces of this layer.
static inline SupportGeneratorLayer *detect_bottom_contacts(
    const SlicingParameters &slicing_params, const SupportParameters &support_params, const PrintObject &object,
    const Layer &layer,
    // Existing top contact layers, to which this newly created bottom contact layer will be snapped to guarantee a minimum layer height.
    const SupportGeneratorLayersPtr &top_contacts,
    // First top contact layer index overlapping with this new bottom interface layer.
    size_t contact_idx,
    // To allocate a new layer from.
    SupportGeneratorLayerStorage &layer_storage,
    // To trim the support areas above this bottom interface layer with this newly created bottom interface layer.
    std::vector<Polygons> &layer_support_areas,
    // Support areas projected from top to bottom, starting with top support interfaces.
    const Polygons &supports_projected
#ifdef PREFLIGHT_DEBUG
    ,
    size_t iRun, const Polygons &polygons_new
#endif // PREFLIGHT_DEBUG
)
{
    Polygons top = collect_region_slices_by_type(layer, stTop);
#ifdef PREFLIGHT_DEBUG
    SVG::export_expolygons(debug_out_path("support-bottom-layers-raw-%d-%lf.svg", iRun, layer.print_z),
                           {{{union_ex(top)}, {"top", "blue", 0.5f}},
                            {{union_safety_offset_ex(supports_projected)}, {"overhangs", "magenta", 0.5f}},
                            {layer.lslices, {"layer.lslices", "green", 0.5f}},
                            {{union_safety_offset_ex(polygons_new)},
                             {"polygons_new", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */

    // Now find whether any projection of the contact surfaces above layer.print_z not yet supported by any
    // top surfaces above layer.print_z falls onto this top surface.
    // Touching are the contact surfaces supported exclusively by this top surfaces.
    // Don't use a safety offset as it has been applied during insertion of polygons.
    if (top.empty())
        return nullptr;

    Polygons touching = intersection(top, supports_projected);
    if (touching.empty())
        return nullptr;

    assert(layer.id() >= slicing_params.raft_layers());
    size_t layer_id = layer.id() - slicing_params.raft_layers();

    // Allocate a new bottom contact layer.
    SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::BottomContact);
    // Grow top surfaces so that interface and support generation are generated
    // with some spacing from object - it looks we don't need the actual
    // top shapes so this can be done here
    // The gap is created by reduced extrusion height in toolpath generation, not by Z offset.
    // This keeps everything synced with object layers.
    layer_new.height = slicing_params.soluble_interface ?
                                                        // Align the interface layer with the object's layer height.
                           layer.upper_layer->height
                                                        :
                                                        // Place the interface layer over the top surface.
                           support_params.support_material_bottom_interface_flow.height();
    layer_new.print_z = slicing_params.soluble_interface
                            ? layer.upper_layer->print_z
                            : layer.print_z + layer_new.height + slicing_params.gap_object_support;
    layer_new.bottom_z = layer.print_z;
    layer_new.idx_object_layer_below = layer_id;
    layer_new.polygons = expand(touching, float(support_params.support_material_flow.scaled_width()),
                                SUPPORT_SURFACES_OFFSET_PARAMETERS);

    if (!slicing_params.soluble_interface)
    {
        // Walk the top surfaces, snap the top of the new bottom surface to the closest top of the top surface,
        // so there will be no support surfaces generated with thickness lower than m_support_layer_height_min.
        for (size_t top_idx = size_t(std::max<int>(0, contact_idx));
             top_idx < top_contacts.size() &&
             top_contacts[top_idx]->print_z < layer_new.print_z + support_params.support_layer_height_min + EPSILON;
             ++top_idx)
        {
            if (top_contacts[top_idx]->print_z > layer_new.print_z - support_params.support_layer_height_min - EPSILON)
            {
                // A top layer has been found, which is close to the new bottom layer.
                coordf_t diff = layer_new.print_z - top_contacts[top_idx]->print_z;
                assert(std::abs(diff) <= support_params.support_layer_height_min + EPSILON);
                if (diff > 0.)
                {
                    // The top contact layer is below this layer. Make this layer thinner to align with the existing top layer.
                    assert(diff < layer_new.height + EPSILON);
                    assert(layer_new.height - diff >= support_params.support_layer_height_min - EPSILON);
                    layer_new.print_z = top_contacts[top_idx]->print_z;
                    layer_new.height -= diff;
                }
                else
                {
                    // The top contact layer is above this layer. One may either make this layer thicker or thinner.
                    // By making the layer thicker, one will decrease the number of discrete layers with the price of extruding a bit too thick bridges.
                    // By making the layer thinner, one adds one more discrete layer.
                    layer_new.print_z = top_contacts[top_idx]->print_z;
                    layer_new.height -= diff;
                }
                break;
            }
        }
    }

#ifdef PREFLIGHT_DEBUG
    Luminary::SVG::export_expolygons(debug_out_path("support-bottom-contacts-%d-%lf.svg", iRun, layer_new.print_z),
                                     union_ex(layer_new.polygons));
#endif /* PREFLIGHT_DEBUG */

    // Trim the already created base layers above the current layer intersecting with the new bottom contacts layer.
    touching = expand(touching, float(SCALED_EPSILON));
    for (int layer_id_above = layer_id + 1; layer_id_above < int(object.total_layer_count()); ++layer_id_above)
    {
        const Layer &layer_above = *object.layers()[layer_id_above];
        if (layer_above.print_z > layer_new.print_z - EPSILON)
            break;
        if (Polygons &above = layer_support_areas[layer_id_above]; !above.empty())
        {
#ifdef PREFLIGHT_DEBUG
            SVG::export_expolygons(debug_out_path("support-support-areas-raw-before-trimming-%d-with-%f-%lf.svg", iRun,
                                                  layer.print_z, layer_above.print_z),
                                   {{{union_ex(touching)}, {"touching", "blue", 0.5f}},
                                    {{union_safety_offset_ex(above)},
                                     {"above", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */
            above = diff(above, touching);
#ifdef PREFLIGHT_DEBUG
            Luminary::SVG::export_expolygons(
                debug_out_path("support-support-areas-raw-after-trimming-%d-with-%f-%lf.svg", iRun, layer.print_z,
                               layer_above.print_z),
                union_ex(above));
#endif /* PREFLIGHT_DEBUG */
        }
    }

    return &layer_new;
}

// Returns polygons to print + polygons to propagate downwards.
// Called twice: First for normal supports, possibly trimmed by "on build plate only", second for support enforcers not trimmed by "on build plate only".
static inline std::pair<Polygons, Polygons> project_support_to_grid(const Layer &layer,
                                                                    const SupportGridParams &grid_params,
                                                                    const Polygons &overhangs,
                                                                    Polygons *layer_buildplate_covered
#ifdef PREFLIGHT_DEBUG
                                                                    ,
                                                                    size_t iRun, size_t layer_id, const char *debug_name
#endif /* PREFLIGHT_DEBUG */
)
{
    std::chrono::steady_clock::time_point pf_grid_t0, pf_grid_t1, pf_grid_t2;
    if constexpr (PERF_TIMING)
        pf_grid_t0 = std::chrono::steady_clock::now();
    // Remove the areas that touched from the projection that will continue on next, lower, top surfaces.
    //            Polygons trimming = union_(to_polygons(layer.slices), touching, true);
    Polygons trimming = layer_buildplate_covered ? std::move(*layer_buildplate_covered)
                                                 : offset(layer.lslices, float(SCALED_EPSILON));
    Polygons overhangs_projection = diff(overhangs, trimming);

#ifdef PREFLIGHT_DEBUG
    SVG::export_expolygons(debug_out_path("support-support-areas-%s-raw-%d-%lf.svg", debug_name, iRun, layer.print_z),
                           {{{union_ex(trimming)}, {"trimming", "blue", 0.5f}},
                            {{union_safety_offset_ex(overhangs_projection)},
                             {"overhangs_projection", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */

    remove_sticks(overhangs_projection);
    remove_degenerate(overhangs_projection);
    if constexpr (PERF_TIMING)
        pf_grid_t1 = std::chrono::steady_clock::now();

#ifdef PREFLIGHT_DEBUG
    SVG::export_expolygons(debug_out_path("support-support-areas-%s-raw-cleaned-%d-%lf.svg", debug_name, iRun,
                                          layer.print_z),
                           {{{union_ex(trimming)}, {"trimming", "blue", 0.5f}},
                            {{union_ex(overhangs_projection)},
                             {"overhangs_projection", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */

    SupportGridPattern support_grid_pattern(&overhangs_projection, &trimming, grid_params);
    if constexpr (PERF_TIMING)
        pf_grid_t2 = std::chrono::steady_clock::now();
    tbb::task_group task_group_inner;

    std::pair<Polygons, Polygons> out;

    // 1) Cache the slice of a support volume. The support volume is expanded by 1/2 of support material flow spacing
    // to allow a placement of suppot zig-zag snake along the grid lines.
    task_group_inner.run(
        [&grid_params, &support_grid_pattern, &out
#ifdef PREFLIGHT_DEBUG
         ,
         &layer, layer_id, iRun, debug_name
#endif /* PREFLIGHT_DEBUG */
    ]
        {
            out.first = support_grid_pattern.extract_support(grid_params.expansion_to_slice, true
#ifdef PREFLIGHT_DEBUG
                                                             ,
                                                             (std::string(debug_name) + "_support_area").c_str(), iRun,
                                                             layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
            );
#ifdef PREFLIGHT_DEBUG
            Luminary::SVG::export_expolygons(debug_out_path("support-layer_support_area-gridded-%s-%d-%lf.svg",
                                                            debug_name, iRun, layer.print_z),
                                             union_ex(out.first));
#endif /* PREFLIGHT_DEBUG */
        });

    // 2) Support polygons will be projected down. To keep the interface and base layers from growing, return a contour a tiny bit smaller than the grid cells.
    // Capture overhangs_projection for snug shape preservation (moved from DEBUG-only)
    task_group_inner.run(
        [&grid_params, &support_grid_pattern, &out, &overhangs_projection
#ifdef PREFLIGHT_DEBUG
         ,
         &layer, layer_id, &trimming, iRun, debug_name
#endif /* PREFLIGHT_DEBUG */
    ]
        {
            // For snug/organic/tree supports, use the trimmed input directly to preserve curved shapes.
            // The closing operation in extract_support progressively degrades curves when applied
            // repeatedly at each layer during downward propagation. The closing is still applied
            // for out.first (the layer output) but not for out.second (propagation to next layer).
            if (grid_params.style == smsSnug || grid_params.style == smsOrganic)
            {
                out.second = overhangs_projection;
            }
            else
            {
                out.second = support_grid_pattern.extract_support(grid_params.expansion_to_propagate, true
#ifdef PREFLIGHT_DEBUG
                                                                  ,
                                                                  "support_projection", iRun, layer_id, layer.print_z
#endif // PREFLIGHT_DEBUG
                );
            }
#ifdef PREFLIGHT_DEBUG
            Luminary::SVG::export_expolygons(debug_out_path("support-projection_new-gridded-%d-%lf.svg", iRun,
                                                            layer.print_z),
                                             union_ex(out.second));
#endif /* PREFLIGHT_DEBUG */
#ifdef PREFLIGHT_DEBUG
            SVG::export_expolygons(debug_out_path("support-projection_new-gridded-%d-%lf.svg", iRun, layer.print_z),
                                   {{{union_ex(trimming)}, {"trimming", "gray", 0.5f}},
                                    {{union_safety_offset_ex(overhangs_projection)},
                                     {"overhangs_projection", "blue", 0.5f}},
                                    {{union_safety_offset_ex(out.second)},
                                     {"projection_new", "red", "black", "", scaled<coord_t>(0.1f), 0.5f}}});
#endif /* PREFLIGHT_DEBUG */
        });

    task_group_inner.wait();
    if constexpr (PERF_TIMING)
    {
        auto pf_grid_t3 = std::chrono::steady_clock::now();
        auto diff_ms = std::chrono::duration<double, std::milli>(pf_grid_t1 - pf_grid_t0).count();
        auto ctor_ms = std::chrono::duration<double, std::milli>(pf_grid_t2 - pf_grid_t1).count();
        auto extract_ms = std::chrono::duration<double, std::milli>(pf_grid_t3 - pf_grid_t2).count();
        auto total_ms = diff_ms + ctor_ms + extract_ms;
        if (total_ms > 100.0)
            fprintf(stderr, "[TIMING]     project_grid layer %.2f: diff=%.1f ctor=%.1f extract=%.1f total=%.1fms\n",
                    layer.print_z, diff_ms, ctor_ms, extract_ms, total_ms);
    }
    return out;
}

// Generate bottom contact layers supporting the top contact layers.
// For a soluble interface material synchronize the layer heights with the object,
// otherwise set the layer height to the support interface flow.
SupportGeneratorLayersPtr PrintObjectSupportMaterial::bottom_contact_layers_and_layer_support_areas(
    const PrintObject &object, const SupportGeneratorLayersPtr &top_contacts, std::vector<Polygons> &buildplate_covered,
    SupportGeneratorLayerStorage &layer_storage, std::vector<Polygons> &layer_support_areas) const
{
    if (top_contacts.empty())
        return SupportGeneratorLayersPtr();

#ifdef PREFLIGHT_DEBUG
    static size_t s_iRun = 0;
    size_t iRun = s_iRun++;
#endif /* PREFLIGHT_DEBUG */

    const SupportGridParams grid_params(*m_object_config, m_support_params.support_material_flow);
    SupportGridParams snug_grid_params(*m_object_config, m_support_params.support_material_flow);
    const_cast<SupportMaterialStyle &>(snug_grid_params.style) = smsSnug;
    SupportGridParams grid_style_params(*m_object_config, m_support_params.support_material_flow);
    const_cast<SupportMaterialStyle &>(grid_style_params.style) = smsGrid;
    const bool buildplate_only = !buildplate_covered.empty();

    // Allocate empty surface areas, one per object layer.
    layer_support_areas.assign(object.total_layer_count(), Polygons());

    // find object top surfaces
    // we'll use them to clip our support and detect where does it stick
    SupportGeneratorLayersPtr bottom_contacts;

    // Sub-stage accumulators for bottom_contact_layers profiling (only active when PERF_TIMING)
    double pf_bc_collect_us = 0, pf_bc_union_us = 0, pf_bc_grid_us = 0, pf_bc_wait_merge_us = 0;
    size_t pf_bc_iters = 0, pf_bc_active_iters = 0, pf_bc_max_overhang_pts = 0;
    std::chrono::steady_clock::time_point pf_t0, pf_t1, pf_t2;

    // There is some support to be built, if there are non-empty top surfaces detected.
    // Sum of unsupported contact areas above the current layer.print_z.
    Polygons overhangs_projection;
    // Sum of unsupported enforcer contact areas above the current layer.print_z.
    // Only used if "supports on build plate only" is enabled and both automatic and support enforcers are enabled.
    Polygons enforcers_projection;
    Polygons snug_enforcers_projection;
    Polygons grid_enforcers_projection;
    // Last top contact layer visited when collecting the projection of contact areas.
    int contact_idx = int(top_contacts.size()) - 1;
    for (int layer_id = int(object.total_layer_count()) - 2; layer_id >= 0; --layer_id)
    {
        BOOST_LOG_TRIVIAL(trace) << "Support generator - bottom_contact_layers - layer " << layer_id;
        if constexpr (PERF_TIMING)
        {
            ++pf_bc_iters;
            pf_t0 = std::chrono::steady_clock::now();
        }
        const Layer &layer = *object.get_layer(layer_id);
        // Collect projections of all contact areas above or at the same level as this top surface.
#ifdef PREFLIGHT_DEBUG
        Polygons polygons_new;
        Polygons enforcers_new;
#endif // PREFLIGHT_DEBUG
        for (; contact_idx >= 0 && top_contacts[contact_idx]->print_z > layer.print_z - EPSILON; --contact_idx)
        {
            SupportGeneratorLayer &top_contact = *top_contacts[contact_idx];
#ifndef PREFLIGHT_DEBUG
            Polygons polygons_new;
            Polygons enforcers_new;
#endif // PREFLIGHT_DEBUG
            // Contact surfaces are expanded away from the object, trimmed by the object.
            // Use a slight positive offset to overlap the touching regions.
            // Consume the contact_polygons. The contact polygons are already expanded into a grid form, and they are a tiny bit smaller
            // than the grid cells.
            polygons_append(polygons_new, std::move(*top_contact.contact_polygons));
            if (top_contact.enforcer_polygons)
                polygons_append(enforcers_new, std::move(*top_contact.enforcer_polygons));
            // These are the overhang surfaces. They are touching the object and they are not expanded away from the object.
            // Use a slight positive offset to overlap the touching regions.
            polygons_append(polygons_new, expand(*top_contact.overhang_polygons, float(SCALED_EPSILON)));
            polygons_append(overhangs_projection, union_(polygons_new));
            polygons_append(enforcers_projection, enforcers_new);
            if (top_contact.snug_enforcer_polygons)
                polygons_append(snug_enforcers_projection, *top_contact.snug_enforcer_polygons);
            if (top_contact.grid_enforcer_polygons)
                polygons_append(grid_enforcers_projection, *top_contact.grid_enforcer_polygons);
        }
        if (overhangs_projection.empty() && enforcers_projection.empty() && snug_enforcers_projection.empty() &&
            grid_enforcers_projection.empty())
            continue;

        if constexpr (PERF_TIMING)
        {
            ++pf_bc_active_iters;
            pf_t1 = std::chrono::steady_clock::now();
            pf_bc_collect_us += std::chrono::duration_cast<std::chrono::microseconds>(pf_t1 - pf_t0).count();
        }

        // Overhangs_projection will be filled in asynchronously, move it away.
        Polygons overhangs_projection_raw = union_(std::move(overhangs_projection));
        Polygons enforcers_projection_raw = union_(std::move(enforcers_projection));
        Polygons snug_enforcers_projection_raw = union_(std::move(snug_enforcers_projection));
        Polygons grid_enforcers_projection_raw = union_(std::move(grid_enforcers_projection));
        if constexpr (PERF_TIMING)
        {
            pf_t2 = std::chrono::steady_clock::now();
            pf_bc_union_us += std::chrono::duration_cast<std::chrono::microseconds>(pf_t2 - pf_t1).count();
            size_t pts = 0;
            for (const Polygon &p : overhangs_projection_raw)
                pts += p.points.size();
            pf_bc_max_overhang_pts = std::max(pf_bc_max_overhang_pts, pts);
        }

        tbb::task_group task_group;
        const Polygons &overhangs_for_bottom_contacts = buildplate_only ? enforcers_projection_raw
                                                                        : overhangs_projection_raw;
        if (!overhangs_for_bottom_contacts.empty())
            // Find the bottom contact layers above the top surfaces of this layer.
            task_group.run(
                [this, &object, &layer, &top_contacts, contact_idx, &layer_storage, &layer_support_areas,
                 &bottom_contacts, &overhangs_for_bottom_contacts
#ifdef PREFLIGHT_DEBUG
                 ,
                 iRun, &polygons_new
#endif // PREFLIGHT_DEBUG
            ]
                {
                    // Find the bottom contact layers above the top surfaces of this layer.
                    SupportGeneratorLayer *layer_new = detect_bottom_contacts(m_slicing_params, m_support_params,
                                                                              object, layer, top_contacts, contact_idx,
                                                                              layer_storage, layer_support_areas,
                                                                              overhangs_for_bottom_contacts
#ifdef PREFLIGHT_DEBUG
                                                                              ,
                                                                              iRun, polygons_new
#endif // PREFLIGHT_DEBUG
                    );
                    if (layer_new)
                        bottom_contacts.push_back(layer_new);
                });

        Polygons &layer_support_area = layer_support_areas[layer_id];
        Polygons *layer_buildplate_covered = buildplate_covered.empty() ? nullptr : &buildplate_covered[layer_id];
        // Filtering the propagated support columns to two extrusions, overlapping by maximum 20%.
        //        float column_propagation_filtering_radius = scaled<float>(0.8 * 0.5 * (m_support_params.support_material_flow.spacing() + m_support_params.support_material_flow.width()));
        task_group.run(
            [&grid_params, &overhangs_projection, &overhangs_projection_raw, &layer, &layer_support_area,
             layer_buildplate_covered /* , column_propagation_filtering_radius */
#ifdef PREFLIGHT_DEBUG
             ,
             iRun, layer_id
#endif /* PREFLIGHT_DEBUG */
        ]
            {
                // buildplate_covered[layer_id] will be consumed here.
                std::tie(layer_support_area, overhangs_projection) = project_support_to_grid(layer, grid_params,
                                                                                             overhangs_projection_raw,
                                                                                             layer_buildplate_covered
#ifdef PREFLIGHT_DEBUG
                                                                                             ,
                                                                                             iRun, layer_id, "general"
#endif /* PREFLIGHT_DEBUG */
                );
                // When propagating support areas downwards, stop propagating the support column if it becomes too thin to be printable.
                //overhangs_projection = opening(overhangs_projection, column_propagation_filtering_radius);
            });

        Polygons layer_support_area_enforcers;
        if (!enforcers_projection.empty())
            // Project the enforcers polygons downwards, don't trim them with the "buildplate only" polygons.
            task_group.run(
                [&grid_params, &enforcers_projection, &enforcers_projection_raw, &layer, &layer_support_area_enforcers
#ifdef PREFLIGHT_DEBUG
                 ,
                 iRun, layer_id
#endif /* PREFLIGHT_DEBUG */
            ]
                {
                    std::tie(layer_support_area_enforcers,
                             enforcers_projection) = project_support_to_grid(layer, grid_params,
                                                                             enforcers_projection_raw, nullptr
#ifdef PREFLIGHT_DEBUG
                                                                             ,
                                                                             iRun, layer_id, "enforcers"
#endif /* PREFLIGHT_DEBUG */
                    );
                });

        Polygons layer_support_area_snug_enforcers;
        if (!snug_enforcers_projection_raw.empty())
            // Project snug enforcers with smsSnug style (closing+smoothing, preserves shape)
            task_group.run(
                [&snug_grid_params, &snug_enforcers_projection, &snug_enforcers_projection_raw, &layer,
                 &layer_support_area_snug_enforcers
#ifdef PREFLIGHT_DEBUG
                 ,
                 iRun, layer_id
#endif /* PREFLIGHT_DEBUG */
            ]
                {
                    std::tie(layer_support_area_snug_enforcers,
                             snug_enforcers_projection) = project_support_to_grid(layer, snug_grid_params,
                                                                                  snug_enforcers_projection_raw, nullptr
#ifdef PREFLIGHT_DEBUG
                                                                                  ,
                                                                                  iRun, layer_id, "snug_enforcers"
#endif /* PREFLIGHT_DEBUG */
                    );
                });

        Polygons layer_support_area_grid_enforcers;
        if (!grid_enforcers_projection_raw.empty())
            // Project grid enforcers with smsGrid style (grid rasterization, fillable)
            task_group.run(
                [&grid_style_params, &grid_enforcers_projection, &grid_enforcers_projection_raw, &layer,
                 &layer_support_area_grid_enforcers
#ifdef PREFLIGHT_DEBUG
                 ,
                 iRun, layer_id
#endif /* PREFLIGHT_DEBUG */
            ]
                {
                    std::tie(layer_support_area_grid_enforcers,
                             grid_enforcers_projection) = project_support_to_grid(layer, grid_style_params,
                                                                                  grid_enforcers_projection_raw, nullptr
#ifdef PREFLIGHT_DEBUG
                                                                                  ,
                                                                                  iRun, layer_id, "grid_enforcers"
#endif /* PREFLIGHT_DEBUG */
                    );
                });

        std::chrono::steady_clock::time_point pf_t3;
        if constexpr (PERF_TIMING)
            pf_t3 = std::chrono::steady_clock::now();

        task_group.wait();

        if (!layer_support_area_enforcers.empty())
        {
            if (layer_support_area.empty())
                layer_support_area = std::move(layer_support_area_enforcers);
            else
                layer_support_area = union_(layer_support_area, layer_support_area_enforcers);
        }
        if (!layer_support_area_snug_enforcers.empty())
        {
            if (layer_support_area.empty())
                layer_support_area = std::move(layer_support_area_snug_enforcers);
            else
                layer_support_area = union_(layer_support_area, layer_support_area_snug_enforcers);
        }
        if (!layer_support_area_grid_enforcers.empty())
        {
            if (layer_support_area.empty())
                layer_support_area = std::move(layer_support_area_grid_enforcers);
            else
                layer_support_area = union_(layer_support_area, layer_support_area_grid_enforcers);
        }
        if constexpr (PERF_TIMING)
        {
            auto pf_t4 = std::chrono::steady_clock::now();
            pf_bc_grid_us += std::chrono::duration_cast<std::chrono::microseconds>(pf_t3 - pf_t2).count();
            pf_bc_wait_merge_us += std::chrono::duration_cast<std::chrono::microseconds>(pf_t4 - pf_t3).count();
        }
    } // over all layers downwards

    if constexpr (PERF_TIMING)
    {
        fprintf(stderr,
                "[TIMING]   bottom_contacts breakdown (%zu layers, %zu active):\n"
                "[TIMING]     collect:      %7.1fms\n"
                "[TIMING]     union:        %7.1fms\n"
                "[TIMING]     grid_launch:  %7.1fms\n"
                "[TIMING]     wait+merge:   %7.1fms\n"
                "[TIMING]     max_ovh_pts:  %zu\n",
                pf_bc_iters, pf_bc_active_iters, pf_bc_collect_us / 1000.0, pf_bc_union_us / 1000.0,
                pf_bc_grid_us / 1000.0, pf_bc_wait_merge_us / 1000.0, pf_bc_max_overhang_pts);
    }

    std::reverse(bottom_contacts.begin(), bottom_contacts.end());
    trim_support_layers_by_object(object, bottom_contacts, m_slicing_params.gap_support_object,
                                  m_slicing_params.gap_object_support, m_support_params.gap_xy);
    return bottom_contacts;
}

// Painted-only fast path: precompute the downward projection and trim it by every layer in parallel,
// then carry down only what no object layer above blocked.
// Replaces the serial bottom_contact_layers_and_layer_support_areas when auto-detection is disabled.
SupportGeneratorLayersPtr PrintObjectSupportMaterial::bottom_contact_layers_painted_fast(
    const PrintObject &object, const SupportGeneratorLayersPtr &top_contacts,
    SupportGeneratorLayerStorage &layer_storage, std::vector<Polygons> &layer_support_areas) const
{
    if (top_contacts.empty())
        return {};

    PerfStageTimer pf_painted;
    pf_painted.reset();

    // Object layers only: every index below reads object.get_layer() and object.layers().
    const size_t num_layers = object.layer_count();
    layer_support_areas.assign(num_layers, Polygons());

    // Phase 1 (serial): Build sparse change-point table of the downward projection.
    // The projection only changes when new contacts are added. Between change points,
    // all layers share the same projection - no copies needed.
    // `added` holds the contacts first seen at the change point's layer, for phase 2b.
    struct ChangePoint
    {
        int layer_id;
        Polygons projection;
        Polygons added;
    };
    std::vector<ChangePoint> change_points;
    {
        Polygons running;
        int contact_idx = int(top_contacts.size()) - 1;
        for (int layer_id = int(num_layers) - 2; layer_id >= 0; --layer_id)
        {
            const Layer &layer = *object.get_layer(layer_id);
            // Contacts of this layer are appended after this index.
            const size_t num_running = running.size();
            bool added = false;
            for (; contact_idx >= 0 && top_contacts[contact_idx]->print_z > layer.print_z - EPSILON; --contact_idx)
            {
                SupportGeneratorLayer &tc = *top_contacts[contact_idx];
                if (tc.contact_polygons)
                    polygons_append(running, std::move(*tc.contact_polygons));
                if (tc.overhang_polygons)
                    polygons_append(running, expand(*tc.overhang_polygons, float(SCALED_EPSILON)));
                added = true;
            }
            if (running.empty())
                continue;
            if (added)
            {
                Polygons fresh(running.begin() + std::ptrdiff_t(num_running), running.end());
                running = union_(running);
                change_points.push_back({layer_id, running, union_(fresh)});
            }
        }
    }
    if (change_points.empty())
        return {};

    // Build a lookup: for each layer_id, find which change point's projection applies.
    // change_points are sorted descending by layer_id (top-to-bottom iteration order).
    // For a given layer_id, the applicable projection is the first change point with layer_id >= query.
    // Store index into change_points per layer (-1 = no projection).
    std::vector<int> layer_to_cp(num_layers, -1);
    {
        int cp_idx = 0;
        for (int layer_id = change_points.front().layer_id; layer_id >= 0; --layer_id)
        {
            if (cp_idx + 1 < int(change_points.size()) && change_points[cp_idx + 1].layer_id >= layer_id)
                ++cp_idx;
            layer_to_cp[layer_id] = cp_idx;
        }
    }
    pf_painted.stage("  painted_fast: accumulate projection");

    // Phase 2 (parallel): For each layer, the projection that applies there minus the object's slices.
    std::vector<Polygons> trimmed(num_layers);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers),
                      [&](const tbb::blocked_range<size_t> &range)
                      {
                          for (size_t layer_id = range.begin(); layer_id < range.end(); ++layer_id)
                          {
                              int cp_idx = layer_to_cp[layer_id];
                              if (cp_idx < 0)
                                  continue;
                              const Polygons &projection = change_points[cp_idx].projection;

                              const Layer &layer = *object.get_layer(layer_id);

                              Polygons trimming = offset(layer.lslices, float(SCALED_EPSILON));
                              Polygons &layer_trimmed = trimmed[layer_id];
                              layer_trimmed = diff(projection, trimming);
                              remove_sticks(layer_trimmed);
                              remove_degenerate(layer_trimmed);
                          }
                      });
    pf_painted.stage("  painted_fast: parallel trim");

    // Phase 2b (serial): carry down only the projection the object above did not block, as the serial
    // path does, so a column that lands on solid material stops there instead of reappearing below it.
    // Bottom contacts are detected with what reaches each layer, before that layer trims it.
    struct BottomContactInfo
    {
        size_t layer_id;
        Polygons touching;
    };
    std::vector<BottomContactInfo> bc_infos;
    {
        Polygons alive;
        size_t cp_next = 0;
        for (int layer_id = change_points.front().layer_id; layer_id >= 0; --layer_id)
        {
            if (cp_next < change_points.size() && change_points[cp_next].layer_id == layer_id)
            {
                polygons_append(alive, std::move(change_points[cp_next].added));
                alive = union_(alive);
                ++cp_next;
            }
            const Layer &layer = *object.get_layer(layer_id);
            const Polygons &layer_trimmed = trimmed[layer_id];
            // Area of this layer's per-layer trim that solid material above blocked, in mm2.
            double area_blocked = 0.;
            if (!alive.empty())
            {
                Polygons top = collect_region_slices_by_type(layer, stTop);
                if (!top.empty())
                {
                    Polygons touching = intersection(top, alive);
                    if (!touching.empty())
                        bc_infos.push_back({size_t(layer_id), std::move(touching)});
                }
                // What solid material above keeps from this layer.
                Polygons blocked = diff(layer_trimmed, alive);
                area_blocked = unscaled<double>(unscaled<double>(area(blocked)));
                if (area_blocked <= 0.01)
                    // Nothing blocked here: the per-layer trim is the layer's area, kept as it is.
                    alive = layer_trimmed;
                else
                {
                    // alive lies inside this layer's projection, so this is alive minus the layer's slices.
                    alive = intersection(alive, layer_trimmed);
                    remove_sticks(alive);
                    remove_degenerate(alive);
                }
                layer_support_areas[layer_id] = alive;
            }
            else if (!layer_trimmed.empty())
                // Solid material above blocked all of this layer's projection.
                area_blocked = unscaled<double>(unscaled<double>(area(layer_trimmed)));
            if (area_blocked > 0.01)
            {
                DBG_COUNT("SUPPORT_PAINTED_THROUGH_SOLID");
                if (debug_enabled(DBG_SUPPORT))
                    dbg_log(DBG_SUPPORT, layer.print_z, "SUPPORT-THROUGH", "area_blocked=%.3f", area_blocked);
            }
        }
    }
    pf_painted.stage("  painted_fast: carry projection");

    // Phase 3 (serial): Create bottom contact layers from collected info.
    SupportGeneratorLayersPtr bottom_contacts;
    bottom_contacts.reserve(bc_infos.size());
    for (const BottomContactInfo &info : bc_infos)
    {
        const Layer &layer = *object.get_layer(info.layer_id);

        if (layer.id() < m_slicing_params.raft_layers())
            continue;
        if (!layer.upper_layer)
            continue;

        size_t raft_layer_id = layer.id() - m_slicing_params.raft_layers();

        SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::BottomContact);
        layer_new.height = m_slicing_params.soluble_interface
                               ? layer.upper_layer->height
                               : m_support_params.support_material_bottom_interface_flow.height();
        layer_new.print_z = m_slicing_params.soluble_interface
                                ? layer.upper_layer->print_z
                                : layer.print_z + layer_new.height + m_slicing_params.gap_object_support;
        layer_new.bottom_z = layer.print_z;
        layer_new.idx_object_layer_below = raft_layer_id;
        layer_new.polygons = expand(info.touching, float(m_support_params.support_material_flow.scaled_width()),
                                    SUPPORT_SURFACES_OFFSET_PARAMETERS);

        // Snap print_z to nearby top contact layers to avoid thin support layers
        if (!m_slicing_params.soluble_interface)
        {
            for (const SupportGeneratorLayer *tc : top_contacts)
            {
                if (tc->print_z > layer_new.print_z + m_support_params.support_layer_height_min + EPSILON)
                    break;
                if (tc->print_z > layer_new.print_z - m_support_params.support_layer_height_min - EPSILON)
                {
                    coordf_t d = layer_new.print_z - tc->print_z;
                    layer_new.print_z = tc->print_z;
                    layer_new.height -= d;
                    break;
                }
            }
        }

        // Trim layer_support_areas above this bottom contact to prevent overlap
        Polygons touching_expanded = expand(info.touching, float(SCALED_EPSILON));
        for (size_t lid = info.layer_id + 1; lid < num_layers; ++lid)
        {
            const Layer &layer_above = *object.layers()[lid];
            if (layer_above.print_z > layer_new.print_z - EPSILON)
                break;
            if (Polygons &above = layer_support_areas[lid]; !above.empty())
                above = diff(above, touching_expanded);
        }

        bottom_contacts.push_back(&layer_new);
    }

    std::sort(bottom_contacts.begin(), bottom_contacts.end(),
              [](const SupportGeneratorLayer *a, const SupportGeneratorLayer *b) { return a->print_z < b->print_z; });

    trim_support_layers_by_object(object, bottom_contacts, m_slicing_params.gap_support_object,
                                  m_slicing_params.gap_object_support, m_support_params.gap_xy);
    pf_painted.stage("  painted_fast: create contacts + trim");

    return bottom_contacts;
}

// Trim the top_contacts layers with the bottom_contacts layers if they overlap, so there would not be enough vertical space for both of them.
void PrintObjectSupportMaterial::trim_top_contacts_by_bottom_contacts(const PrintObject &object,
                                                                      const SupportGeneratorLayersPtr &bottom_contacts,
                                                                      SupportGeneratorLayersPtr &top_contacts) const
{
    tbb::parallel_for(tbb::blocked_range<int>(0, int(top_contacts.size())),
                      [&bottom_contacts, &top_contacts](const tbb::blocked_range<int> &range)
                      {
                          int idx_bottom_overlapping_first = -2;
                          // For all top contact layers, counting downwards due to the way idx_higher_or_equal caches the last index to avoid repeated binary search.
                          for (int idx_top = range.end() - 1; idx_top >= range.begin(); --idx_top)
                          {
                              SupportGeneratorLayer &layer_top = *top_contacts[idx_top];
                              // Find the first bottom layer overlapping with layer_top.
                              idx_bottom_overlapping_first = idx_lower_or_equal(
                                  bottom_contacts, idx_bottom_overlapping_first,
                                  [&layer_top](const SupportGeneratorLayer *layer_bottom)
                                  { return layer_bottom->bottom_print_z() - EPSILON <= layer_top.bottom_z; });
                              // For all top contact layers overlapping with the thick bottom contact layer:
                              for (int idx_bottom_overlapping = idx_bottom_overlapping_first;
                                   idx_bottom_overlapping >= 0; --idx_bottom_overlapping)
                              {
                                  const SupportGeneratorLayer &layer_bottom = *bottom_contacts[idx_bottom_overlapping];
                                  assert(layer_bottom.bottom_print_z() - EPSILON <= layer_top.bottom_z);
                                  if (layer_top.print_z < layer_bottom.print_z + EPSILON)
                                  {
                                      // Layers overlap. Trim layer_top with layer_bottom.
                                      layer_top.polygons = diff(layer_top.polygons, layer_bottom.polygons);
                                  }
                                  else
                                      break;
                              }
                          }
                      });
}

SupportGeneratorLayersPtr PrintObjectSupportMaterial::raft_and_intermediate_support_layers(
    const SupportGeneratorLayersPtr &bottom_contacts, const SupportGeneratorLayersPtr &top_contacts,
    SupportGeneratorLayerStorage &layer_storage) const
{
    SupportGeneratorLayersPtr intermediate_layers;

    // Collect and sort the extremes (bottoms of the top contacts and tops of the bottom contacts).
    SupportGeneratorLayersPtr extremes;
    extremes.reserve(top_contacts.size() + bottom_contacts.size());
    for (size_t i = 0; i < top_contacts.size(); ++i)
        // Bottoms of the top contact layers. In case of non-soluble supports,
        // the top contact layer thickness is not known yet.
        extremes.push_back(top_contacts[i]);
    for (size_t i = 0; i < bottom_contacts.size(); ++i)
        // Tops of the bottom contact layers.
        extremes.push_back(bottom_contacts[i]);
    if (extremes.empty())
        return intermediate_layers;

    auto layer_extreme_lower = [](const SupportGeneratorLayer *l1, const SupportGeneratorLayer *l2)
    {
        coordf_t z1 = l1->extreme_z();
        coordf_t z2 = l2->extreme_z();
        // If the layers are aligned, return the top contact surface first.
        return z1 < z2 || (z1 == z2 && l1->layer_type == SupporLayerType::TopContact &&
                           l2->layer_type == SupporLayerType::BottomContact);
    };
    std::sort(extremes.begin(), extremes.end(), layer_extreme_lower);

    assert(extremes.empty() ||
           (extremes.front()->extreme_z() > m_slicing_params.raft_interface_top_z - EPSILON &&
            (m_slicing_params.raft_layers() == 1 ||                         // only raft contact layer
             extremes.front()->layer_type == SupporLayerType::TopContact || // first extreme is a top contact layer
             extremes.front()->extreme_z() > m_slicing_params.first_print_layer_height - EPSILON)));

#ifdef _DEBUG
    // Verify that the extremes are separated by m_support_layer_height_min.
    for (size_t i = 1; i < extremes.size(); ++i)
    {
        assert(extremes[i]->extreme_z() - extremes[i - 1]->extreme_z() == 0. ||
               extremes[i]->extreme_z() - extremes[i - 1]->extreme_z() >
                   m_support_params.support_layer_height_min - EPSILON);
        assert(extremes[i]->extreme_z() - extremes[i - 1]->extreme_z() > 0. ||
               extremes[i]->layer_type == extremes[i - 1]->layer_type ||
               (extremes[i]->layer_type == SupporLayerType::BottomContact &&
                extremes[i - 1]->layer_type == SupporLayerType::TopContact));
    }
#endif

    // The fixed grid every support body layer lands on, whole-millimetre snapping included. The
    // object's layers leave this grid under a variable layer height profile; supports hold it
    // and print exactly as they would with the profile switched off. At a fixed layer height
    // this is the object's own layer stack, so nothing moves. Contacts and interfaces keep
    // anchoring to the real object surfaces above and below.
    const std::vector<coordf_t> grid_zs = generate_support_layer_zs(m_slicing_params);
    const auto grid_bottom_z = [this, &grid_zs](const size_t idx)
    {
        return idx > 0 ? grid_zs[idx - 1] : m_slicing_params.object_print_z_min;
    };
    size_t dbg_stacks_anchored = 0, dbg_stacks_on_grid = 0;
    coordf_t dbg_max_anchor = 0.;

    // Generate intermediate layers.
    // The first intermediate layer is the same as the 1st layer if there is no raft,
    // or the bottom of the first intermediate layer is aligned with the bottom of the raft contact layer.
    // Intermediate layers are printed with the normal extrusion flow.
    size_t idx_grid = 0;
    size_t idx_extreme_first = 0;
    if (!extremes.empty() && std::abs(extremes.front()->extreme_z() - m_slicing_params.raft_interface_top_z) < EPSILON)
    {
        // This is a raft contact layer, its height has been decided in this->top_contact_layers().
        // Ignore this layer when calculating the intermediate support layers.
        assert(extremes.front()->layer_type == SupporLayerType::TopContact);
        ++idx_extreme_first;
    }
    for (size_t idx_extreme = idx_extreme_first; idx_extreme < extremes.size(); ++idx_extreme)
    {
        SupportGeneratorLayer *extr2 = extremes[idx_extreme];
        coordf_t extr2z = extr2->extreme_z();
        if (std::abs(extr2z - m_slicing_params.first_print_layer_height) < EPSILON)
        {
            // This is a bottom of a synchronized (or soluble) top contact layer, its height has been decided in this->top_contact_layers().
            assert(extr2->layer_type == SupporLayerType::TopContact);
            assert(extr2->bottom_z == m_slicing_params.first_print_layer_height);
            assert(extr2->print_z >=
                   m_slicing_params.first_print_layer_height + m_support_params.support_layer_height_min - EPSILON);
            if (intermediate_layers.empty() ||
                intermediate_layers.back()->print_z < m_slicing_params.first_print_layer_height)
            {
                SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
                layer_new.bottom_z = 0.;
                layer_new.print_z = m_slicing_params.first_print_layer_height;
                layer_new.height = m_slicing_params.first_print_layer_height;
                intermediate_layers.push_back(&layer_new);
            }
            continue;
        }
        assert(extr2z >= m_slicing_params.raft_interface_top_z + EPSILON);
        assert(extr2z >= m_slicing_params.first_print_layer_height + EPSILON);
        SupportGeneratorLayer *extr1 = (idx_extreme == idx_extreme_first) ? nullptr : extremes[idx_extreme - 1];
        // Fuse a support layer firmly to the raft top interface (not to the raft contacts).
        coordf_t extr1z = (extr1 == nullptr) ? m_slicing_params.raft_interface_top_z : extr1->extreme_z();
        assert(extr2z >= extr1z);
        assert(extr2z > extr1z || (extr1 != nullptr && extr2->layer_type == SupporLayerType::BottomContact));
        if (std::abs(extr1z) < EPSILON)
        {
            // This layer interval starts with the 1st layer. Print the 1st layer using the prescribed 1st layer thickness.
            // assert(! m_slicing_params.has_raft()); RaftingEdition: unclear where the issue is: assert fails with 1-layer raft & base supports
            assert(intermediate_layers.empty() ||
                   intermediate_layers.back()->print_z <= m_slicing_params.first_print_layer_height);
            // At this point only layers above first_print_layer_heigth + EPSILON are expected as the other cases were captured earlier.
            assert(extr2z >= m_slicing_params.first_print_layer_height + EPSILON);
            // Generate a new intermediate layer.
            SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
            layer_new.bottom_z = 0.;
            layer_new.print_z = extr1z = m_slicing_params.first_print_layer_height;
            layer_new.height = extr1z;
            intermediate_layers.push_back(&layer_new);
            // Continue printing the other layers up to extr2z.
        }
        coordf_t dist = extr2z - extr1z;
        assert(dist >= 0.);
        if (dist == 0.)
            continue;
        // The new layers shall be at least m_support_layer_height_min thick.
        assert(dist >= m_support_params.support_layer_height_min - EPSILON);
        // Strategy (matching Organic approach):
        // 1. Sparse layers sync to object layer Z heights
        // 2. Calculate ACTUAL space from sparse end to TopContact print_z
        // 3. Divide that space evenly among ALL interface layers (including TopContact)
        // 4. All interface layers get the SAME height

        const coordf_t layer_height = m_slicing_params.layer_height;
        const coordf_t gap = m_slicing_params.gap_support_object;
        const coordf_t min_layer_height = m_support_params.support_layer_height_min;
        const coordf_t nozzle_diam = m_support_params.support_material_interface_flow.nozzle_diameter();
        const coordf_t min_interface_height = nozzle_diam * 0.25;
        const coordf_t max_interface_height = nozzle_diam * 0.75;

        bool extr2_is_top_interface = (extr2->layer_type == SupporLayerType::TopContact);

        // TopContact print_z is already set correctly (object_z - gap from elsewhere)
        const coordf_t top_contact_print_z = extr2->print_z;

        // Number of interface layers INCLUDING TopContact
        const size_t num_interface_layers_below = extr2_is_top_interface ? m_support_params.num_top_interface_layers
                                                                         : 0;
        const size_t num_interface_total = num_interface_layers_below + 1; // +1 for TopContact

        // Handle extr1 if it's a TopContact (special case from original code)
        if (extr1 != nullptr && extr1->layer_type == SupporLayerType::TopContact && extr1->height > 0)
        {
            SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
            layer_new.bottom_z = extr1->bottom_z;
            layer_new.print_z = extr1z = extr1->print_z;
            layer_new.height = extr1->height;
            intermediate_layers.push_back(&layer_new);
        }

        // A z within this distance of a grid line counts as on it: wide enough to absorb the
        // whole-millimetre snap arithmetic noise, far below any real profile variation. The
        // anchor deadzone and the sync boundary slack must share this value, or a surface
        // snapped to the slot above leaves the grid-frame contact just under a grid line and
        // the slot accounting flips.
        constexpr coordf_t grid_snap_tol = 0.002;

        // Whole layers of gap are produced by positioning, not by height reduction, so a gap
        // that is a whole multiple of the layer height leaves the interface heights untouched.
        // Detected tolerantly on both sides of fmod so an exact multiple that lands at
        // ~layer_height instead of ~0 is still whole.
        const coordf_t gap_remainder = std::fmod(gap, layer_height);
        const bool gap_on_whole_layer = gap > EPSILON &&
                                        (gap_remainder < grid_snap_tol || gap_remainder > layer_height - grid_snap_tol);

        // How far the supported surface sits above its grid slot. Zero at a fixed layer
        // height; under a variable layer height profile the contact anchors to the real
        // surface and this offset is spread over the interface stack, exactly as the gap
        // remainder is, so the stack meets the object-anchored contact above and the grid
        // below. Soluble contacts keep their own machinery and take no correction.
        coordf_t anchor_offset = 0.;
        if (!m_slicing_params.soluble_interface && extr2_is_top_interface && gap > EPSILON)
        {
            const coordf_t surface_z = top_contact_print_z + gap;
            if (const auto it = std::upper_bound(grid_zs.begin(), grid_zs.end(), surface_z + grid_snap_tol);
                it != grid_zs.begin())
                anchor_offset = std::max(0., surface_z - *(it - 1));
            if (anchor_offset < grid_snap_tol)
                anchor_offset = 0.;
            if (anchor_offset > 0.)
            {
                ++dbg_stacks_anchored;
                dbg_max_anchor = std::max(dbg_max_anchor, anchor_offset);
            }
            else
                ++dbg_stacks_on_grid;
        }

        // Find grid layers in range for syncing sparse layers
        while (idx_grid < grid_zs.size() && grid_zs[idx_grid] < extr1z + EPSILON)
            ++idx_grid;

        // Collect ALL grid layer Z heights from extr1z to the contact's grid-frame position:
        // subtracting the anchor keeps the slot reservation identical to fixed-height
        // geometry, so the offset never shifts a body layer into the interface stack's span.
        std::vector<std::pair<coordf_t, coordf_t>> sync_layers;
        for (size_t i = idx_grid;
             i < grid_zs.size() && grid_zs[i] <= top_contact_print_z - anchor_offset + grid_snap_tol; ++i)
        {
            sync_layers.emplace_back(grid_zs[i], grid_zs[i] - grid_bottom_z(i));
        }

        size_t total_sync_layers = sync_layers.size();

        // Sparse layers = total minus the reserved stack slots. A whole-layer gap puts a top
        // contact's own grid slot inside the sync range, so it is reserved along with the
        // interface slots, keeping the top sparse layer out of the stack's span. Bottom
        // contacts have no stack below them and reserve nothing.
        const size_t reserved_slots = num_interface_layers_below +
                                      (gap_on_whole_layer && extr2_is_top_interface ? 1 : 0);
        size_t sync_up_to = (total_sync_layers > reserved_slots) ? (total_sync_layers - reserved_slots) : 0;

        coordf_t current_z = extr1z;
        size_t layers_created = 0;

        // STEP 1: Create synced sparse layers (synced to object Z heights)
        for (size_t i = 0; i < sync_up_to; ++i)
        {
            coordf_t obj_print_z = sync_layers[i].first;

            if (obj_print_z <= current_z + EPSILON)
                continue;

            coordf_t height = obj_print_z - current_z;

            if (height < min_layer_height - EPSILON)
                continue;

            SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
            layer_new.bottom_z = current_z;
            layer_new.print_z = obj_print_z;
            layer_new.height = height;

            intermediate_layers.push_back(&layer_new);
            current_z = layer_new.print_z;
            layers_created++;
        }

        // STEP 2: Now we know where sparse layers end (current_z)
        // Calculate interface height based on GAP REMAINDER only
        // Full layers of gap are handled by layer positioning, not height reduction
        coordf_t uniform_interface_height = layer_height; // default

        if (extr2_is_top_interface && num_interface_total > 0 && gap > EPSILON)
        {
            // Only reduce height by the REMAINDER of gap / layer_height
            // Full layers are handled by TopContact positioning (lower Z)
            const coordf_t height_reduction = gap_on_whole_layer ? 0. : gap_remainder / num_interface_total;
            uniform_interface_height = layer_height - height_reduction;

            // Clamp: the ceiling admits full layer height, so whole-layer gaps print
            // full-height interfaces instead of being cut to the nozzle-derived bound.
            if (uniform_interface_height < min_interface_height)
                uniform_interface_height = min_interface_height;
            else if (const coordf_t ceiling = std::max(max_interface_height, layer_height);
                     uniform_interface_height > ceiling)
                uniform_interface_height = ceiling;

            // The anchor share is added after the clamp so a fixed layer height keeps its
            // clamped heights while the stack absorbs the surface's offset off the grid. The
            // span ceiling bounds the sum; the anchor is under one grid layer spread over the
            // stack, so this cap only engages against pathological inputs.
            uniform_interface_height = std::min(uniform_interface_height + anchor_offset / num_interface_total,
                                                std::max(max_interface_height,
                                                         layer_height * (1. + 1. / coordf_t(num_interface_total))));
        }

        // STEP 3: Set TopContact's height using the uniform height
        if (!m_slicing_params.soluble_interface && extr2->layer_type == SupporLayerType::TopContact)
        {
            extr2->height = uniform_interface_height;
            extr2->bottom_z = extr2->print_z - extr2->height;
        }

        // Target Z for intermediate layers = TopContact's bottom
        const coordf_t target_z = extr2_is_top_interface ? extr2->bottom_z : extr2z;

        // STEP 4: Create interface layers using the SAME uniform height
        if (target_z > current_z + EPSILON)
        {
            if (extr2_is_top_interface && num_interface_layers_below > 0)
            {
                for (size_t j = 0; j < num_interface_layers_below; ++j)
                {
                    coordf_t next_z = current_z + uniform_interface_height;

                    // Don't overshoot target_z
                    if (next_z > target_z + EPSILON)
                        next_z = target_z;

                    coordf_t height = next_z - current_z;

                    if (height < min_layer_height - EPSILON)
                        break;

                    SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
                    layer_new.bottom_z = current_z;
                    layer_new.print_z = next_z;
                    layer_new.height = height;

                    intermediate_layers.push_back(&layer_new);
                    current_z = next_z;
                    layers_created++;

                    if (current_z >= target_z - EPSILON)
                        break;
                }
            }
        }

        // Fallback if nothing created and there's room
        if (layers_created == 0 && target_z > extr1z + min_layer_height)
        {
            SupportGeneratorLayer &layer_new = layer_storage.allocate_unguarded(SupporLayerType::Intermediate);
            layer_new.bottom_z = extr1z;
            layer_new.print_z = target_z;
            layer_new.height = target_z - extr1z;
            intermediate_layers.push_back(&layer_new);
        }

        // Advance idx_grid past this range
        while (idx_grid < grid_zs.size() && grid_zs[idx_grid] <= target_z + EPSILON)
            ++idx_grid;
    }

#ifdef _DEBUG
    for (size_t i = 0; i < top_contacts.size(); ++i)
        assert(top_contacts[i]->height > 0.);
#endif /* _DEBUG */

    // Contact anchoring tally for the classic generator, the counterpart of TREE-ANCHOR.
    // Nonzero anchored counts and offsets appear only when the object leaves the support grid.
    dbg_log(DBG_SUPPORT, 0., "SNUG-ANCHOR", "stacks object=%zu grid=%zu offset_max_um=%lld grid_layers=%zu",
            dbg_stacks_anchored, dbg_stacks_on_grid, static_cast<long long>(dbg_max_anchor * 1000. + 0.5),
            grid_zs.size());

    return intermediate_layers;
}

// At this stage there shall be intermediate_layers allocated between bottom_contacts and top_contacts, but they have no polygons assigned.
// Also the bottom/top_contacts shall have a layer thickness assigned already.
void PrintObjectSupportMaterial::generate_base_layers(const PrintObject &object,
                                                      const SupportGeneratorLayersPtr &bottom_contacts,
                                                      const SupportGeneratorLayersPtr &top_contacts,
                                                      SupportGeneratorLayersPtr &intermediate_layers,
                                                      const std::vector<Polygons> &layer_support_areas) const
{
#ifdef PREFLIGHT_DEBUG
    static int iRun = 0;
#endif /* PREFLIGHT_DEBUG */

    if (top_contacts.empty())
        // No top contacts -> no intermediate layers will be produced.
        return;

    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::generate_base_layers() in parallel - start";
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, intermediate_layers.size()),
        [&object, &bottom_contacts, &top_contacts, &intermediate_layers,
         &layer_support_areas](const tbb::blocked_range<size_t> &range)
        {
            // index -2 means not initialized yet, -1 means intialized and decremented to 0 and then -1.
            int idx_top_contact_above = -2;
            int idx_bottom_contact_overlapping = -2;
            int idx_object_layer_above = -2;
            // Counting down due to the way idx_lower_or_equal caches indices to avoid repeated binary search over the complete sequence.
            for (int idx_intermediate = int(range.end()) - 1; idx_intermediate >= int(range.begin());
                 --idx_intermediate)
            {
                BOOST_LOG_TRIVIAL(trace) << "Support generator - generate_base_layers - creating layer "
                                         << idx_intermediate << " of " << intermediate_layers.size();
                SupportGeneratorLayer &layer_intermediate = *intermediate_layers[idx_intermediate];
                // Layers must be sorted by print_z.
                assert(idx_intermediate == 0 ||
                       layer_intermediate.print_z >= intermediate_layers[idx_intermediate - 1]->print_z);

                // Find a top_contact layer touching the layer_intermediate from above, if any, and collect its polygons into polygons_new.
                // New polygons for layer_intermediate.
                Polygons polygons_new;

                // Use the precomputed layer_support_areas. "idx_object_layer_above": above means above since the last iteration, not above after this call.
                idx_object_layer_above =
                    idx_lower_or_equal(object.layers().begin(), object.layers().end(), idx_object_layer_above,
                                       [&layer_intermediate](const Layer *layer)
                                       { return layer->print_z <= layer_intermediate.print_z + EPSILON; });

                // Polygons to trim polygons_new.
                Polygons polygons_trimming;

                // Trimming the base layer with any overlapping top layer.
                // Following cases are recognized:
                // 1) top.bottom_z >= base.top_z -> No overlap, no trimming needed.
                // 2) base.bottom_z >= top.print_z -> No overlap, no trimming needed.
                // 3) base.print_z > top.print_z  && base.bottom_z >= top.bottom_z -> Overlap, which will be solved inside generate_toolpaths() by reducing the base layer height where it overlaps the top layer. No trimming needed here.
                // 4) base.print_z > top.bottom_z && base.bottom_z < top.bottom_z -> Base overlaps with top.bottom_z. This must not happen.
                // 5) base.print_z <= top.print_z  && base.bottom_z >= top.bottom_z -> Base is fully inside top. Trim base by top.
                idx_top_contact_above = idx_lower_or_equal(
                    top_contacts, idx_top_contact_above, [&layer_intermediate](const SupportGeneratorLayer *layer)
                    { return layer->bottom_z <= layer_intermediate.print_z - EPSILON; });
                // Collect all the top_contact layer intersecting with this layer.
                for (int idx_top_contact_overlapping = idx_top_contact_above; idx_top_contact_overlapping >= 0;
                     --idx_top_contact_overlapping)
                {
                    SupportGeneratorLayer &layer_top_overlapping = *top_contacts[idx_top_contact_overlapping];
                    if (layer_top_overlapping.print_z < layer_intermediate.bottom_z + EPSILON)
                        break;
                    // Base must not overlap with top.bottom_z.
                    assert(!(layer_intermediate.print_z > layer_top_overlapping.bottom_z + EPSILON &&
                             layer_intermediate.bottom_z < layer_top_overlapping.bottom_z - EPSILON));
                    if (layer_intermediate.print_z <= layer_top_overlapping.print_z + EPSILON &&
                        layer_intermediate.bottom_z >= layer_top_overlapping.bottom_z - EPSILON)
                        // Base is fully inside top. Trim base by top.
                        polygons_append(polygons_trimming, layer_top_overlapping.polygons);
                }

                if (idx_object_layer_above < 0)
                {
                    // layer_support_areas are synchronized with object layers and they contain projections of the contact layers above them.
                    // This intermediate layer is not above any object layer, thus there is no information in layer_support_areas about
                    // towers supporting contact layers intersecting the first object layer. Project these contact layers now.
                    polygons_new = layer_support_areas.front();
                    double first_layer_z = object.layers().front()->print_z;
                    for (int i = idx_top_contact_above + 1; i < int(top_contacts.size()); ++i)
                    {
                        SupportGeneratorLayer &contacts = *top_contacts[i];
                        if (contacts.print_z > first_layer_z + EPSILON)
                            break;
                        assert(contacts.bottom_z > layer_intermediate.print_z - EPSILON);
                        polygons_append(polygons_new, contacts.polygons);
                    }
                }
                else
                    polygons_new = layer_support_areas[idx_object_layer_above];

                // Trimming the base layer with any overlapping bottom layer.
                // Following cases are recognized:
                // 1) bottom.bottom_z >= base.top_z -> No overlap, no trimming needed.
                // 2) base.bottom_z >= bottom.print_z -> No overlap, no trimming needed.
                // 3) base.print_z > bottom.bottom_z && base.bottom_z < bottom.bottom_z -> Overlap, which will be solved inside generate_toolpaths() by reducing the bottom layer height where it overlaps the base layer. No trimming needed here.
                // 4) base.print_z > bottom.print_z  && base.bottom_z >= bottom.print_z -> Base overlaps with bottom.print_z. This must not happen.
                // 5) base.print_z <= bottom.print_z && base.bottom_z >= bottom.bottom_z -> Base is fully inside top. Trim base by top.
                idx_bottom_contact_overlapping =
                    idx_lower_or_equal(bottom_contacts, idx_bottom_contact_overlapping,
                                       [&layer_intermediate](const SupportGeneratorLayer *layer)
                                       { return layer->bottom_print_z() <= layer_intermediate.print_z - EPSILON; });
                // Collect all the bottom_contacts layer intersecting with this layer.
                for (int i = idx_bottom_contact_overlapping; i >= 0; --i)
                {
                    SupportGeneratorLayer &layer_bottom_overlapping = *bottom_contacts[i];
                    if (layer_bottom_overlapping.print_z < layer_intermediate.bottom_print_z() + EPSILON)
                        break;
                    // Base must not overlap with bottom.top_z.
                    assert(!(layer_intermediate.print_z > layer_bottom_overlapping.print_z + EPSILON &&
                             layer_intermediate.bottom_z < layer_bottom_overlapping.print_z - EPSILON));
                    if (layer_intermediate.print_z <= layer_bottom_overlapping.print_z + EPSILON &&
                        layer_intermediate.bottom_z >= layer_bottom_overlapping.bottom_print_z() - EPSILON)
                        // Base is fully inside bottom. Trim base by bottom.
                        polygons_append(polygons_trimming, layer_bottom_overlapping.polygons);
                }

#ifdef PREFLIGHT_DEBUG
                {
                    BoundingBox bbox = get_extents(polygons_new);
                    bbox.merge(get_extents(polygons_trimming));
                    ::Luminary::SVG svg(debug_out_path("support-intermediate-layers-raw-%d-%lf.svg", iRun,
                                                       layer_intermediate.print_z),
                                        bbox);
                    svg.draw(union_ex(polygons_new), "blue", 0.5f);
                    svg.draw(to_polylines(polygons_new), "blue");
                    svg.draw(union_safety_offset_ex(polygons_trimming), "red", 0.5f);
                    svg.draw(to_polylines(polygons_trimming), "red");
                }
#endif /* PREFLIGHT_DEBUG */

                // Trim the polygons, store them.
                if (polygons_trimming.empty())
                    layer_intermediate.polygons = std::move(polygons_new);
                else
                    layer_intermediate.polygons =
                        diff(polygons_new, polygons_trimming,
                             ApplySafetyOffset::Yes); // safety offset to merge the touching source polygons
                layer_intermediate.layer_type = SupporLayerType::Base;
            }
        });
    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::generate_base_layers() in parallel - end";

#ifdef PREFLIGHT_DEBUG
    for (SupportGeneratorLayersPtr::const_iterator it = intermediate_layers.begin(); it != intermediate_layers.end();
         ++it)
        ::Luminary::SVG::export_expolygons(debug_out_path("support-intermediate-layers-untrimmed-%d-%lf.svg", iRun,
                                                          (*it)->print_z),
                                           union_ex((*it)->polygons));
    ++iRun;
#endif /* PREFLIGHT_DEBUG */

    this->trim_support_layers_by_object(object, intermediate_layers, m_slicing_params.gap_support_object,
                                        m_slicing_params.gap_object_support, m_support_params.gap_xy);
}

void PrintObjectSupportMaterial::trim_support_layers_by_object(const PrintObject &object,
                                                               SupportGeneratorLayersPtr &support_layers,
                                                               const coordf_t gap_extra_above,
                                                               const coordf_t gap_extra_below,
                                                               const coordf_t gap_xy) const
{
    const float gap_xy_scaled = float(scale_(gap_xy));

    // Collect non-empty layers to be processed in parallel.
    // This is a good idea as pulling a thread from a thread pool for an empty task is expensive.
    SupportGeneratorLayersPtr nonempty_layers;
    nonempty_layers.reserve(support_layers.size());
    for (size_t idx_layer = 0; idx_layer < support_layers.size(); ++idx_layer)
    {
        SupportGeneratorLayer *support_layer = support_layers[idx_layer];
        if (!support_layer->polygons.empty() && support_layer->print_z >= m_slicing_params.raft_contact_top_z + EPSILON)
            // Non-empty support layer and not a raft layer.
            nonempty_layers.push_back(support_layer);
    }

    // For all intermediate support layers:
    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::trim_support_layers_by_object() in parallel - start";
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nonempty_layers.size()),
                      [this, &object, &nonempty_layers, gap_extra_above, gap_extra_below,
                       gap_xy_scaled](const tbb::blocked_range<size_t> &range)
                      {
                          // Only the assert below reads this, and it is compiled out with NDEBUG.
                          (void) this;
                          size_t idx_object_layer_overlapping = size_t(-1);
                          for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                          {
                              SupportGeneratorLayer &support_layer = *nonempty_layers[idx_layer];
                              // BOOST_LOG_TRIVIAL(trace) << "Support generator - trim_support_layers_by_object - trimmming non-empty layer " << idx_layer << " of " << nonempty_layers.size();
                              assert(!support_layer.polygons.empty() &&
                                     support_layer.print_z >= m_slicing_params.raft_contact_top_z + EPSILON);
                              // Find the overlapping object layers including the extra above / below gap.
                              coordf_t z_threshold = support_layer.bottom_print_z() - gap_extra_below + EPSILON;
                              idx_object_layer_overlapping = idx_higher_or_equal(
                                  object.layers().begin(), object.layers().end(), idx_object_layer_overlapping,
                                  [z_threshold](const Layer *layer) { return layer->print_z >= z_threshold; });
                              // Collect all the object layers intersecting with this layer.
                              Polygons polygons_trimming;
                              size_t i = idx_object_layer_overlapping;
                              for (; i < object.layers().size(); ++i)
                              {
                                  const Layer &object_layer = *object.layers()[i];
                                  if (object_layer.bottom_z() > support_layer.print_z + gap_extra_above - EPSILON)
                                      break;
                                  polygons_append(polygons_trimming, offset(object_layer.lslices, gap_xy_scaled,
                                                                            JoinType::Round, scaled<float>(0.1)));
                              }
                              // $layer->slices contains the full shape of layer, thus including
                              // perimeter's width. $support contains the full shape of support
                              // material, thus including the width of its foremost extrusion.
                              // We leave a gap equal to a full extrusion width.
                              support_layer.polygons = diff(support_layer.polygons, polygons_trimming);
                          }
                      });
    BOOST_LOG_TRIVIAL(debug) << "PrintObjectSupportMaterial::trim_support_layers_by_object() in parallel - end";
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

} // namespace Luminary
