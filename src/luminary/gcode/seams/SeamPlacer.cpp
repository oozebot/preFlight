///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2020 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Pavel Mikuš @Godrak
///|/ Copyright (c) SuperSlicer 2023 Remi Durand @supermerill
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/

#include <boost/filesystem/operations.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <optional>
#include <tuple>
#include <utility>

#include "SeamPlacer.hpp"

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "SeamShells.hpp"
#include "SeamAligned.hpp"
#include "SeamRear.hpp"
#include "SeamRandom.hpp"
#include "luminary/gcode/seams/model_queries/ModelVisibility.hpp"
#include "SeamGeometry.hpp"
#include "luminary/toolpath/diagnostics/DebugFingerprint.hpp"

namespace Luminary::Seams
{

using ObjectPainting = std::map<const PrintObject *, ModelInfo::Painting>;

ObjectLayerPerimeters get_perimeters(SpanOfConstPtrs<PrintObject> objects, const Params &params,
                                     const ObjectPainting &object_painting,
                                     const std::function<void(void)> &throw_if_canceled)
{
    ObjectLayerPerimeters result;

    for (const PrintObject *print_object : objects)
    {
        const ModelInfo::Painting &painting{object_painting.at(print_object)};
        throw_if_canceled();

        const std::vector<Geometry::Extrusions> extrusions{Geometry::get_extrusions(print_object->layers())};
        // The slicer shrinks the first layer by the object's own Elephant foot compensation, only where the object
        // has no raft; its outline is grown back by the same amount so that it meets the painted faces again.
        const PrintObjectConfig &object_config{print_object->config()};
        const double elephant_foot_compensation{
            object_config.raft_layers.value == 0 ? object_config.elefant_foot_compensation.value : 0.};
        const Perimeters::LayerInfos layer_infos{
            Perimeters::get_layer_infos(print_object->layers(), elephant_foot_compensation)};
        const std::vector<Geometry::BoundedPolygons> projected{
            Geometry::project_to_geometry(extrusions, params.max_distance)};
        Perimeters::LayerPerimeters perimeters{
            Perimeters::create_perimeters(projected, layer_infos, painting, params.perimeter)};

        throw_if_canceled();
        result.emplace(print_object, std::move(perimeters));
    }
    return result;
}

Perimeters::LayerPerimeters sort_to_layers(Shells::Shells<> &&shells)
{
    const std::size_t layer_count{Shells::get_layer_count(shells)};
    Perimeters::LayerPerimeters result(layer_count);

    for (Shells::Shell<> &shell : shells)
    {
        for (Shells::Slice<> &slice : shell)
        {
            const BoundingBox bounding_box{Geometry::scaled(slice.boundary.positions)};
            result[slice.layer_index].push_back(Perimeters::BoundedPerimeter{std::move(slice.boundary), bounding_box});
        }
    }
    return result;
}

bool has_painted_points(const Perimeters::LayerPerimeters &layer_perimeters)
{
    for (const Perimeters::BoundedPerimeters &layer : layer_perimeters)
        for (const Perimeters::BoundedPerimeter &perimeter : layer)
            for (const Perimeters::PointType type : perimeter.perimeter.point_types)
                if (type == Perimeters::PointType::enforcer)
                    return true;
    return false;
}

using LayerColumns = std::vector<std::vector<std::optional<Vec2d>>>;

// The painted column of a painted object for the modes that do not build shells themselves:
// the perimeters regrouped by layer in shell order, and beside each one its column position.
std::pair<Perimeters::LayerPerimeters, LayerColumns> sort_to_layers_with_columns(
    Perimeters::LayerPerimeters &&perimeters, const double max_distance)
{
    Shells::Shells<> shells{Shells::create_shells(std::move(perimeters), max_distance)};
    const std::vector<Aligned::PaintedColumn> columns{Aligned::get_painted_columns(shells)};
    LayerColumns layer_columns(Shells::get_layer_count(shells));
    for (std::size_t shell_index{0}; shell_index < shells.size(); ++shell_index)
        for (std::size_t slice_index{0}; slice_index < shells[shell_index].size(); ++slice_index)
            layer_columns[shells[shell_index][slice_index].layer_index].push_back(columns[shell_index][slice_index]);
    return {sort_to_layers(std::move(shells)), std::move(layer_columns)};
}

ObjectSeams precalculate_seams(const Params &params, ObjectLayerPerimeters &&seam_data,
                               const std::function<void(void)> &throw_if_canceled)
{
    ObjectSeams result;

    for (auto &[print_object, layer_perimeters] : seam_data)
    {
        switch (print_object->config().seam_position.value)
        {
        case spAligned:
        {
            const Transform3d transformation{print_object->trafo_centered()};
            const ModelVolumePtrs &volumes{print_object->model_object()->volumes};

            // The visibility raycast depends on the mesh, the transformation and the
            // raycasting parameters only; the print object keeps it across exports.
            PrintObject::SeamVisibilityCache &cache{print_object->seam_visibility_cache()};
            if (!cache.visibility || cache.trafo.matrix() != transformation.matrix() ||
                cache.samples_count != params.visibility.raycasting_visibility_samples_count ||
                cache.decimation_target != params.visibility.fast_decimation_triangle_count_target ||
                cache.sqr_rays != params.visibility.sqr_rays_per_sample_point)
            {
                cache.visibility = std::make_shared<const Luminary::ModelInfo::Visibility>(transformation, volumes,
                                                                                           params.visibility,
                                                                                           throw_if_canceled);
                cache.trafo = transformation;
                cache.samples_count = params.visibility.raycasting_visibility_samples_count;
                cache.decimation_target = params.visibility.fast_decimation_triangle_count_target;
                cache.sqr_rays = params.visibility.sqr_rays_per_sample_point;
            }
            const Luminary::ModelInfo::Visibility &points_visibility{*cache.visibility};
            throw_if_canceled();
            if (debug_enabled(DBG_PERIMETERS))
            {
                // Run scoped: the raycast visibility samples the aligned seam scores come from.
                DetermFingerprint fp;
                for (size_t i = 0; i < points_visibility.mesh_samples.positions.size(); ++i)
                {
                    const Vec3f &pos = points_visibility.mesh_samples.positions[i];
                    uint64_t h = DetermFingerprint::mix(1469598103934665603ull, DetermFingerprint::bits(pos.x()));
                    h = DetermFingerprint::mix(h, DetermFingerprint::bits(pos.y()));
                    h = DetermFingerprint::mix(h, DetermFingerprint::bits(pos.z()));
                    h = DetermFingerprint::mix(h,
                                               DetermFingerprint::bits(points_visibility.mesh_samples_visibility[i]));
                    fp.add(h);
                }
                dbg_log(DBG_PERIMETERS, 0., "DETERM", "SEAM_VIS_FP samples=%zu radius=%.6f hash=%016llx ord=%016llx",
                        fp.count, double(points_visibility.mesh_samples_radius), (unsigned long long) fp.hash,
                        (unsigned long long) fp.ordered);
            }
            const Aligned::VisibilityCalculator visibility_calculator{points_visibility,
                                                                      params.convex_visibility_modifier,
                                                                      params.concave_visibility_modifier};

            Shells::Shells<> shells{Shells::create_shells(std::move(layer_perimeters), params.max_distance)};
            result[print_object] = Aligned::get_object_seams(std::move(shells), visibility_calculator, params.aligned);
            break;
        }
        case spRear:
        {
            LayerColumns columns;
            if (has_painted_points(layer_perimeters))
                std::tie(layer_perimeters, columns) = sort_to_layers_with_columns(std::move(layer_perimeters),
                                                                                  params.max_distance);
            result[print_object] = Rear::get_object_seams(std::move(layer_perimeters), columns, params.rear_tolerance,
                                                          params.rear_y_offset);
            break;
        }
        case spRandom:
        {
            result[print_object] = Random::get_object_seams(std::move(layer_perimeters), params.random_seed);
            break;
        }
        case spNearest:
        {
            // Do not precalculate anything.
            break;
        }
        }
        throw_if_canceled();
    }
    return result;
}

Params Placer::get_params()
{
    Params params{};

    params.random_seed = 1653710332u;

    // Hardcoded value - removed UI slider as it was not helpful for painted seams
    params.aligned.max_detour = 1.0; // 1mm max deviation between layers
    params.aligned.continuity_modifier = 2.0;
    params.convex_visibility_modifier = 1.1;
    params.concave_visibility_modifier = 0.9;
    params.perimeter.overhang_threshold = Luminary::Geometry::deg2rad(55.0);
    params.perimeter.convex_threshold = Luminary::Geometry::deg2rad(10.0);
    params.perimeter.concave_threshold = Luminary::Geometry::deg2rad(15.0);

    params.max_nearest_detour = 1.0;
    params.rear_tolerance = 1.0;
    params.rear_y_offset = 20;
    params.aligned.jump_visibility_threshold = 0.6;
    params.max_distance = 5.0;
    params.perimeter.oversampling_max_distance = 0.2;
    params.perimeter.embedding_threshold = 0.5;
    // A perimeter point counts as painted within 0.05 mm of the seam paint. The value is fixed, so a project's painted
    // seams land in the same place on every machine and in the console.
    params.perimeter.painting_radius = 0.05;
    params.perimeter.simplification_epsilon = 0.001;
    params.perimeter.smooth_angle_arm_length = 0.5;
    params.perimeter.sharp_angle_arm_length = 0.25;

    params.visibility.raycasting_visibility_samples_count = 30000;
    params.visibility.fast_decimation_triangle_count_target = 16000;
    params.visibility.sqr_rays_per_sample_point = 5;

    return params;
}

void Placer::init(SpanOfConstPtrs<PrintObject> objects, const Params &params,
                  const std::function<void(void)> &throw_if_canceled)
{
    BOOST_LOG_TRIVIAL(debug) << "SeamPlacer: init: start";

    ObjectPainting object_painting;
    for (const PrintObject *print_object : objects)
    {
        const Transform3d transformation{print_object->trafo_centered()};
        const ModelVolumePtrs &volumes{print_object->model_object()->volumes};
        object_painting.emplace(print_object, ModelInfo::Painting{transformation, volumes});
    }

    ObjectLayerPerimeters perimeters{get_perimeters(objects, params, object_painting, throw_if_canceled)};
    ObjectLayerPerimeters perimeters_for_precalculation;
    this->painted_columns_per_layer.clear();

    for (auto &[print_object, layer_perimeters] : perimeters)
    {
        if (print_object->config().seam_position.value == spNearest)
        {
            if (has_painted_points(layer_perimeters))
            {
                std::tie(this->perimeters_per_layer[print_object], this->painted_columns_per_layer[print_object]) =
                    sort_to_layers_with_columns(std::move(layer_perimeters), params.max_distance);
            }
            else
            {
                this->perimeters_per_layer[print_object] = std::move(layer_perimeters);
            }
        }
        else
        {
            perimeters_for_precalculation[print_object] = std::move(layer_perimeters);
        }
    }

    this->params = params;
    this->seams_per_object = precalculate_seams(params, std::move(perimeters_for_precalculation), throw_if_canceled);

    if (debug_enabled(DBG_PERIMETERS))
    {
        // Per layer: the precalculated seam of every perimeter (position and perimeter size).
        for (const auto &[print_object, layer_seams] : this->seams_per_object)
            for (std::size_t layer_index{0}; layer_index < layer_seams.size(); ++layer_index)
            {
                const std::vector<SeamPerimeterChoice> &seams{layer_seams[layer_index]};
                if (seams.empty() || layer_index >= print_object->layers().size())
                    continue;
                DetermFingerprint fp;
                for (const SeamPerimeterChoice &seam : seams)
                {
                    const Point position{Point::new_scale(seam.choice.position.x(), seam.choice.position.y())};
                    fp.add(DetermFingerprint::mix(DetermFingerprint::mix(1469598103934665603ull, position),
                                                  uint64_t(seam.perimeter.positions.size())));
                }
                dbg_log(DBG_PERIMETERS, print_object->layers()[layer_index]->print_z, "DETERM",
                        "SEAM_FP layer=%zu seams=%zu hash=%016llx ord=%016llx", layer_index, fp.count,
                        (unsigned long long) fp.hash, (unsigned long long) fp.ordered);
            }
    }

    BOOST_LOG_TRIVIAL(debug) << "SeamPlacer: init: end";
}

const SeamPerimeterChoice &choose_closest_seam(const std::vector<SeamPerimeterChoice> &seams,
                                               const Polygon &loop_polygon)
{
    BoundingBoxes choose_from;
    choose_from.reserve(seams.size());
    for (const SeamPerimeterChoice &choice : seams)
    {
        choose_from.push_back(choice.bounding_box);
    }

    const std::size_t choice_index{Geometry::pick_closest_bounding_box(loop_polygon.bounding_box(), choose_from).first};

    return seams[choice_index];
}

std::pair<std::size_t, Vec2d> project_to_extrusion_loop(const SeamChoice &seam_choice,
                                                        const Perimeters::Perimeter &perimeter,
                                                        const AABBTreeLines::LinesDistancer<Linef> &distancer)
{
    const bool is_at_vertex{seam_choice.previous_index == seam_choice.next_index};
    const Vec2d edge{perimeter.positions[seam_choice.next_index] - perimeter.positions[seam_choice.previous_index]};
    const Vec2d normal{is_at_vertex ? Geometry::get_polygon_normal(perimeter.positions, seam_choice.previous_index, 0.1)
                                    : Geometry::get_normal(edge)};

    double depth{distancer.distance_from_lines<false>(seam_choice.position)};
    const Vec2d final_position{seam_choice.position - normal * depth};

    auto [_, loop_line_index, loop_point] = distancer.distance_from_lines_extra<false>(final_position);
    return {loop_line_index, loop_point};
}

double get_angle(const SeamChoice &seam_choice, const Perimeters::Perimeter &perimeter)
{
    const bool is_at_vertex{seam_choice.previous_index == seam_choice.next_index};
    return is_at_vertex ? perimeter.angles[seam_choice.previous_index] : 0.0;
}

SeamChoice to_seam_choice(const Geometry::PointOnLine &point_on_line, const Perimeters::Perimeter &perimeter)
{
    SeamChoice result;

    result.position = point_on_line.point;
    result.previous_index = point_on_line.line_index;
    result.next_index = point_on_line.line_index == perimeter.positions.size() - 1 ? 0 : point_on_line.line_index + 1;
    return result;
}

Geometry::Direction1D get_direction(const bool flipped, const ExPolygon &perimeter_polygon, const ExtrusionLoop &loop)
{
    using Dir = Geometry::Direction1D;

    Dir result{flipped ? Dir::forward : Dir::backward};

    // In rare cases it may happen that the original geometry perimeter
    // polygon has different direction to the actual extrusion loop.
    // In that case the logic is exactly opposite.
    if (perimeter_polygon.contour.is_clockwise() != loop.is_clockwise())
    {
        result = result == Dir::forward ? Dir::backward : Dir::forward;
    }
    return result;
}

unsigned get_seam_choice_value(const SeamChoice &seam_choice, const Perimeters::Perimeter &perimeter)
{
    const unsigned previous_value{
        Perimeters::get_point_value(perimeter.point_types[seam_choice.previous_index],
                                    perimeter.point_classifications[seam_choice.previous_index])};

    const unsigned next_value{Perimeters::get_point_value(perimeter.point_types[seam_choice.next_index],
                                                          perimeter.point_classifications[seam_choice.next_index])};

    return std::max(previous_value, next_value);
}

boost::variant<Point, Scarf::Scarf> finalize_seam_position(const ExtrusionLoop &loop, const PrintRegion *region,
                                                           SeamChoice seam_choice,
                                                           const Perimeters::Perimeter &perimeter,
                                                           const bool staggered_inner_seams, const bool flipped)
{
    using Perimeters::offset_along_perimeter;
    using Perimeters::PointOnPerimeter;

    const Polygon loop_polygon{Geometry::to_polygon(loop)};
    // Don't stagger the first inner perimeter (index 1) when seam notching is active,
    // because the inner perimeter is trimmed at a specific seam location
    bool is_niptuck_inner = false;
    if (staggered_inner_seams && region->config().seam_type.value != sntRegular && !loop.paths.empty())
    {
        auto pi = loop.paths.front().attributes().perimeter_index;
        if (pi.has_value() && *pi == 1)
            is_niptuck_inner = true;
    }
    const bool do_staggering{staggered_inner_seams && loop.role() == ExtrusionRole::Perimeter && !is_niptuck_inner};
    const double loop_width{loop.paths.empty() ? 0.0 : loop.paths.front().width()};

    const ExPolygon perimeter_polygon{Geometry::scaled(perimeter.positions)};
    const Linesf perimeter_lines{to_unscaled_linesf({perimeter_polygon})};
    const Linesf loop_lines{to_unscaled_linesf({ExPolygon{loop_polygon}})};
    const AABBTreeLines::LinesDistancer<Linef> distancer{loop_lines};

    auto [loop_line_index, loop_point]{project_to_extrusion_loop(seam_choice, perimeter, distancer)};

    const Geometry::Direction1D offset_direction{get_direction(flipped, perimeter_polygon, loop)};

    const auto offset_stop_condition{
        [choice_value = get_seam_choice_value(seam_choice, perimeter)](const Perimeters::Perimeter &perimeter,
                                                                       const std::size_t index)
        {
            const unsigned current_point_value{
                Perimeters::get_point_value(perimeter.point_types[index], perimeter.point_classifications[index])};
            if (current_point_value < choice_value &&
                (perimeter.point_types[index] == Perimeters::PointType::blocker ||
                 perimeter.point_classifications[index] == Perimeters::PointClassification::overhang))
            {
                return true;
            }
            return false;
        }};

    // ExtrusionRole::Perimeter is inner perimeter.
    if (do_staggering)
    {
        const double depth = (loop_point - seam_choice.position).norm() - loop_width / 2.0;

        const double staggering_offset{depth};

        std::optional<PointOnPerimeter> staggered_point{
            offset_along_perimeter({seam_choice.previous_index, seam_choice.next_index, loop_point}, perimeter,
                                   staggering_offset, offset_direction, offset_stop_condition)};

        if (staggered_point)
        {
            seam_choice = *staggered_point;
            std::tie(loop_line_index, loop_point) = project_to_extrusion_loop(seam_choice, perimeter, distancer);
        }
    }

    bool place_scarf_seam{
        region->config().scarf_seam_placement == ScarfSeamPlacement::everywhere ||
        (region->config().scarf_seam_placement == ScarfSeamPlacement::countours && !perimeter.is_hole)};
    const bool is_smooth{seam_choice.previous_index != seam_choice.next_index ||
                         perimeter.angle_types[seam_choice.previous_index] == Perimeters::AngleType::smooth};

    if (perimeter.layer_index == 0)
    {
        place_scarf_seam = false;
    }

    if (region->config().scarf_seam_only_on_smooth && !is_smooth)
    {
        place_scarf_seam = false;
    }

    if (region->config().scarf_seam_length.value <= std::numeric_limits<double>::epsilon())
    {
        place_scarf_seam = false;
    }

    if (place_scarf_seam)
    {
        Scarf::Scarf scarf{};
        scarf.entire_loop = region->config().scarf_seam_entire_loop;
        scarf.max_segment_length = region->config().scarf_seam_max_segment_length;
        scarf.start_height = std::min(region->config().scarf_seam_start_height.get_abs_value(1.0), 1.0);

        const double offset{scarf.entire_loop ? 0.0 : region->config().scarf_seam_length.value};
        const std::optional<PointOnPerimeter> outter_scarf_start_point{
            offset_along_perimeter(seam_choice, perimeter, offset, offset_direction, offset_stop_condition)};
        if (!outter_scarf_start_point)
        {
            return scaled(loop_point);
        }

        if (loop.role() != ExtrusionRole::Perimeter)
        { // Outter perimeter
            const Vec2d start_point_candidate{
                project_to_extrusion_loop(*outter_scarf_start_point, perimeter, distancer).second};
            if ((start_point_candidate - outter_scarf_start_point->position).norm() > 5.0)
            {
                return scaled(loop_point);
            }
            scarf.start_point = scaled(start_point_candidate);
            scarf.end_point = scaled(loop_point);
            scarf.end_point_previous_index = loop_line_index;
            return scarf;
        }
        else
        {
            PointOnPerimeter inner_scarf_end_point{*outter_scarf_start_point};

            if (region->config().external_perimeters_first.value)
            {
                const auto external_first_offset_direction{offset_direction == Geometry::Direction1D::forward
                                                               ? Geometry::Direction1D::backward
                                                               : Geometry::Direction1D::forward};
                if (auto result{offset_along_perimeter(seam_choice, perimeter, offset, external_first_offset_direction,
                                                       offset_stop_condition)})
                {
                    inner_scarf_end_point = *result;
                }
                else
                {
                    return scaled(seam_choice.position);
                }
            }

            if (!region->config().scarf_seam_on_inner_perimeters)
            {
                return scaled(inner_scarf_end_point.position);
            }

            const std::optional<PointOnPerimeter> inner_scarf_start_point{
                offset_along_perimeter(inner_scarf_end_point, perimeter, offset, offset_direction,
                                       offset_stop_condition)};

            if (!inner_scarf_start_point)
            {
                return scaled(inner_scarf_end_point.position);
            }
            const Vec2d start_point_candidate{
                project_to_extrusion_loop(*inner_scarf_start_point, perimeter, distancer).second};
            if ((start_point_candidate - inner_scarf_start_point->position).norm() > 5.0)
            {
                return scaled(loop_point);
            }
            scarf.start_point = scaled(start_point_candidate);

            const auto [end_point_previous_index,
                        end_point]{project_to_extrusion_loop(inner_scarf_end_point, perimeter, distancer)};
            if ((end_point - inner_scarf_end_point.position).norm() > 5.0)
            {
                return scaled(loop_point);
            }

            scarf.end_point = scaled(end_point);
            scarf.end_point_previous_index = end_point_previous_index;
            return scarf;
        }
    }

    return scaled(loop_point);
}

struct NearestCorner
{
    Vec2d prefered_position;

    std::optional<SeamChoice> operator()(const Perimeters::Perimeter &perimeter, const Perimeters::PointType point_type,
                                         const Perimeters::PointClassification point_classification) const
    {
        std::optional<SeamChoice> corner_candidate;
        double min_distance{std::numeric_limits<double>::infinity()};
        for (std::size_t i{0}; i < perimeter.positions.size(); ++i)
        {
            if (perimeter.point_types[i] == point_type && perimeter.point_classifications[i] == point_classification &&
                perimeter.angle_types[i] != Perimeters::AngleType::smooth)
            {
                const Vec2d &point{perimeter.positions[i]};
                const double distance{(prefered_position - point).norm()};
                if (!corner_candidate || distance < min_distance)
                {
                    corner_candidate = {i, i, point};
                    min_distance = distance;
                }
            }
        }
        return corner_candidate;
    }
};

std::pair<SeamChoice, std::size_t> place_seam_near(const std::vector<Perimeters::BoundedPerimeter> &layer_perimeters,
                                                   const std::vector<std::optional<Vec2d>> &columns,
                                                   const ExtrusionLoop &loop, const Point &position,
                                                   const double max_detour)
{
    BoundingBoxes choose_from;
    choose_from.reserve(layer_perimeters.size());
    for (const Perimeters::BoundedPerimeter &perimeter : layer_perimeters)
    {
        choose_from.push_back(perimeter.bounding_box);
    }

    const Polygon loop_polygon{Geometry::to_polygon(loop)};

    const std::size_t choice_index{Geometry::pick_closest_bounding_box(loop_polygon.bounding_box(), choose_from).first};

    // A painted perimeter seams on the paint centerline, as in aligned mode, not at the painted
    // point nearest the previous position: that let the seam wander across the stroke's width.
    // The column is the centerline filtered across each stroke's layers; a painted perimeter
    // outside any column takes its own run midpoint.
    if (choice_index < columns.size() && columns[choice_index])
    {
        return {Seams::Aligned::choose_column_seam(layer_perimeters[choice_index].perimeter, *columns[choice_index],
                                                   max_detour),
                choice_index};
    }
    if (const std::optional<SeamChoice> painted{
            Seams::Aligned::Impl::choose_painted_seam(layer_perimeters[choice_index].perimeter, unscaled(position),
                                                      max_detour)})
    {
        return {*painted, choice_index};
    }

    const NearestCorner nearest_corner{unscaled(position)};
    const std::optional<SeamChoice> corner_choice{
        Seams::maybe_choose_seam_point(layer_perimeters[choice_index].perimeter, nearest_corner)};

    if (corner_choice)
    {
        return {*corner_choice, choice_index};
    }

    const Seams::Aligned::Impl::Nearest nearest{unscaled(position), max_detour};
    const SeamChoice nearest_choice{Seams::choose_seam_point(layer_perimeters[choice_index].perimeter, nearest)};

    return {nearest_choice, choice_index};
}

int get_perimeter_count(const Layer *layer)
{
    int count{0};
    for (const LayerRegion *layer_region : layer->regions())
    {
        for (const ExtrusionEntity *ex_entity : layer_region->perimeters())
        {
            if (ex_entity->is_collection())
            { //collection of inner, outer, and overhang perimeters
                count += static_cast<const ExtrusionEntityCollection *>(ex_entity)->entities.size();
            }
            else
            {
                count += 1;
            }
        }
    }
    return count;
}

boost::variant<Point, Scarf::Scarf> Placer::place_seam(const Layer *layer, const PrintRegion *region,
                                                       const ExtrusionLoop &loop, const bool flipped,
                                                       const Point &last_pos) const
{
    const PrintObject *po = layer->object();
    // Must not be called with supprot layer.
    assert(dynamic_cast<const SupportLayer *>(layer) == nullptr);
    // Object layer IDs are incremented by the number of raft layers.
    assert(layer->id() >= po->slicing_parameters().raft_layers());
    const size_t layer_index = layer->id() - po->slicing_parameters().raft_layers();
    // Staggered inner seams is the object's own setting
    const bool staggered_inner_seams{po->config().staggered_inner_seams.value};

    if (po->config().seam_position.value == spNearest)
    {
        const std::vector<Perimeters::BoundedPerimeter> &perimeters{this->perimeters_per_layer.at(po)[layer_index]};
        // Same empty-precalc guard as the else branch below: a degenerate or overhang-sliver
        // layer can produce no perimeters here, and place_seam_near would index an empty vector
        // (pick_closest_bounding_box returns index 0 on an empty set). Fall back to the loop start.
        if (perimeters.empty())
            return loop.first_point();
        static const std::vector<std::optional<Vec2d>> no_columns;
        const auto columns_it{this->painted_columns_per_layer.find(po)};
        const std::vector<std::optional<Vec2d>> &columns{columns_it != this->painted_columns_per_layer.end() &&
                                                                 layer_index < columns_it->second.size()
                                                             ? columns_it->second[layer_index]
                                                             : no_columns};
        const auto [seam_choice, perimeter_index] = place_seam_near(perimeters, columns, loop, last_pos,
                                                                    this->params.max_nearest_detour);
        return finalize_seam_position(loop, region, seam_choice, perimeters[perimeter_index].perimeter,
                                      staggered_inner_seams, flipped);
    }
    else
    {
        const std::vector<SeamPerimeterChoice> &seams_on_perimeters{this->seams_per_object.at(po)[layer_index]};

        // A loop can reach gcode emission on a layer for which seam precalculation produced no
        // choices (a degenerate or overhang sliver the perimeter-creation step filtered out).
        // choose_closest_seam would index an empty vector; fall back to the loop start instead.
        if (seams_on_perimeters.empty())
            return loop.first_point();

        // Special case.
        // If there are only two perimeters and the current perimeter is hole (clockwise).
        const int perimeter_count{get_perimeter_count(layer)};
        const bool has_2_or_3_perimeters{perimeter_count == 2 || perimeter_count == 3};
        if (has_2_or_3_perimeters)
        {
            if (seams_on_perimeters.size() == 2 &&
                seams_on_perimeters[0].perimeter.is_hole != seams_on_perimeters[1].perimeter.is_hole)
            {
                const SeamPerimeterChoice &seam_perimeter_choice{
                    seams_on_perimeters[0].perimeter.is_hole ? seams_on_perimeters[1] : seams_on_perimeters[0]};
                return finalize_seam_position(loop, region, seam_perimeter_choice.choice,
                                              seam_perimeter_choice.perimeter, staggered_inner_seams, flipped);
            }
        }

        const SeamPerimeterChoice &seam_perimeter_choice{
            choose_closest_seam(seams_on_perimeters, Geometry::to_polygon(loop))};
        return finalize_seam_position(loop, region, seam_perimeter_choice.choice, seam_perimeter_choice.perimeter,
                                      staggered_inner_seams, flipped);
    }
}
} // namespace Luminary::Seams
