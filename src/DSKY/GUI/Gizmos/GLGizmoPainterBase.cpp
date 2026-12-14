///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2019 - 2023 Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, Enrico Turri @enricoturri1966, Vojtěch Bubník @bubnikv, Filip Sykala @Jony01, Lukáš Hejl @hejllukas
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "GLGizmoPainterBase.hpp"
#include "DSKY/GUI/GLCanvas3D.hpp"
#include "DSKY/GUI/Gizmos/GLGizmosCommon.hpp"

#include <glad/gl.h>

#include "DSKY/GUI/Camera.hpp"
#include "DSKY/GUI/I18N.hpp"
#include "DSKY/GUI/EventTypes.hpp"
#include "DSKY/GUI/EventBridge.hpp"
#include "DSKY/GUI/OpenGLManager.hpp"
#include "DSKY/Utils/UndoRedo.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"

#include <boost/format.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <optional>
#include <luminary/mesh/slicer/TriangleMeshSlicer.hpp>

namespace DSKY
{
using namespace Luminary;

std::shared_ptr<GLModel> GLGizmoPainterBase::s_sphere = nullptr;

// The painter's mesh index counts model parts only; modifiers and negative volumes may sit between them
// in mo->volumes.
static const ModelVolume *model_part_by_mesh_idx(const ModelObject *mo, int mesh_idx)
{
    int idx = -1;
    for (const ModelVolume *mv : mo->volumes)
        if (mv->is_model_part() && ++idx == mesh_idx)
            return mv;
    return nullptr;
}

GLGizmoPainterBase::GLGizmoPainterBase(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id)
    : GLGizmoBase(parent, icon_filename, sprite_id)
{
}

GLGizmoPainterBase::~GLGizmoPainterBase()
{
    if (s_sphere != nullptr)
        s_sphere.reset();
}

void GLGizmoPainterBase::data_changed(bool is_serializing)
{
    if (m_state != On)
        return;

    const ModelObject *mo = m_c->selection_info() ? m_c->selection_info()->model_object() : nullptr;
    const Selection &selection = m_parent.get_selection();
    if (mo && selection.is_from_single_instance() &&
        (m_schedule_update || mo->id() != m_old_mo_id || mo->volumes.size() != m_old_volumes_size))
    {
        update_from_model_object();
        m_old_mo_id = mo->id();
        m_old_volumes_size = mo->volumes.size();
        m_schedule_update = false;
    }
}

GLGizmoPainterBase::ClippingPlaneDataWrapper GLGizmoPainterBase::get_clipping_plane_data() const
{
    ClippingPlaneDataWrapper clp_data_out{{0.f, 0.f, 1.f, FLT_MAX}, {-FLT_MAX, FLT_MAX}};
    // Take care of the clipping plane. The normal of the clipping plane is
    // saved with opposite sign than we need to pass to OpenGL
    if (bool clipping_plane_active = m_c->object_clipper()->get_position() != 0.; clipping_plane_active)
    {
        const ClippingPlane *clp = m_c->object_clipper()->get_clipping_plane();
        for (size_t i = 0; i < 3; ++i)
            clp_data_out.clp_dataf[i] = -1.f * float(clp->get_data()[i]);
        clp_data_out.clp_dataf[3] = float(clp->get_data()[3]);
    }

    // z_range is calculated in the same way as in GLCanvas3D::_render_objects(GLVolumeCollection::ERenderType type)
    if (m_c->get_canvas()->get_use_clipping_planes())
    {
        const std::array<ClippingPlane, 2> &clps = m_c->get_canvas()->get_clipping_planes();
        clp_data_out.z_range = {float(-clps[0].get_data()[3]), float(clps[1].get_data()[3])};
    }

    return clp_data_out;
}

void GLGizmoPainterBase::render_triangles(const Selection &selection) const
{
    // Use the same model shader as _render_objects so painted triangles
    // share the same depth values as the base object.
    auto *shader = m_parent.get_model_shader();
    if (!shader)
        return;
    shader->start_using();
    shader->set_uniform("slope.actived", false);
    shader->set_uniform("print_volume.type", 0);
    shader->set_uniform("use_color_clip_plane", false);
    shader->set_uniform("clipping_plane", this->get_clipping_plane_data().clp_dataf);
    ScopeGuard guard(
        [shader]()
        {
            if (shader)
                shader->stop_using();
        });

    const ModelObject *mo = m_c->selection_info()->model_object();
    int mesh_id = -1;
    for (const ModelVolume *mv : mo->volumes)
    {
        if (!mv->is_model_part())
            continue;

        ++mesh_id;

        const Transform3d trafo_matrix =
            mo->instances[selection.get_instance_idx()]->get_transformation().get_matrix() * mv->get_matrix();

        bool is_left_handed = trafo_matrix.matrix().determinant() < 0.;
        if (is_left_handed)
            glsafe(::glFrontFace(GL_CW));

        const Camera &camera = m_parent.get_camera();
        const Transform3d &view_matrix = camera.get_view_matrix();
        shader->set_uniform("view_model_matrix", view_matrix * trafo_matrix);
        shader->set_uniform("projection_matrix", camera.get_projection_matrix());
        const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) *
                                            trafo_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
        shader->set_uniform("view_normal_matrix", view_normal_matrix);

        // For printers with multiple extruders, it is necessary to pass trafo_matrix
        // to the shader input variable print_box.volume_world_matrix before
        // rendering the painted triangles. When this matrix is not set, the
        // wrong transformation matrix is used for "Clipping of view".
        shader->set_uniform("volume_world_matrix", trafo_matrix);

        m_triangle_selectors[mesh_id]->set_shader_getters([this](const std::string &name)
                                                          { return m_parent.get_shader(name); },
                                                          [this]() { return m_parent.get_current_shader(); });
        m_triangle_selectors[mesh_id]->render(m_imgui, trafo_matrix, m_parent.get_camera());
        if (is_left_handed)
            glsafe(::glFrontFace(GL_CCW));
    }
}

void GLGizmoPainterBase::render_cursor()
{
    // First check that the mouse pointer is on an object.
    const ModelObject *mo = m_c->selection_info()->model_object();
    const Selection &selection = m_parent.get_selection();
    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
    const Camera &camera = m_parent.get_camera();

    // Precalculate transformations of individual meshes.
    std::vector<Transform3d> trafo_matrices;
    for (const ModelVolume *mv : mo->volumes)
    {
        if (mv->is_model_part())
            trafo_matrices.emplace_back(mi->get_transformation().get_matrix() * mv->get_matrix());
    }
    // Raycast and return if there's no hit.
    update_raycast_cache(m_parent.get_local_mouse_position(), camera, trafo_matrices);
    if (m_rr.mesh_id == -1)
        return;

    if (m_tool_type == ToolType::BRUSH)
    {
        if (m_cursor_type == TriangleSelector::CursorType::SPHERE)
            render_cursor_sphere(trafo_matrices[m_rr.mesh_id]);
        else if (m_cursor_type == TriangleSelector::CursorType::CIRCLE)
            render_cursor_circle();
    }
    else if (m_tool_type == ToolType::HEIGHT_RANGE)
    {
        render_cursor_height_range(trafo_matrices[m_rr.mesh_id]);
    }

    // Add line preview rendering
    if (m_line_start_set)
    {
        render_line_preview();
    }
}

void GLGizmoPainterBase::render_cursor_circle()
{
    // The circle draws into the scene viewport, which the strip insets from the canvas.
    const std::array<int, 4> &scene_viewport = m_parent.get_camera().get_viewport();
    if (scene_viewport[2] <= 0 || scene_viewport[3] <= 0)
        return;

    const float vp_inv_width = 1.0f / float(scene_viewport[2]);
    const float vp_inv_height = 1.0f / float(scene_viewport[3]);

    const Vec2d center = m_parent.get_local_mouse_position();
    const Vec2d center_ndc = m_parent.canvas_to_scene_ndc(center);
    const float zoom = float(m_parent.get_camera().get_zoom());
    const float radius = m_cursor_radius * zoom;

    if (!OpenGLManager::get_gl_info().is_core_profile())
        glsafe(::glLineWidth(1.5f * m_imgui->get_style_scaling()));

    glsafe(::glDisable(GL_DEPTH_TEST));

    if (!m_circle.is_initialized() || !m_old_center.isApprox(center) ||
        std::abs(m_old_cursor_radius - radius) > EPSILON)
    {
        m_old_cursor_radius = radius;
        m_old_center = center;
        m_circle.reset();

        GLModel::Geometry init_data;
        unsigned int steps_count = 0;
        if (OpenGLManager::get_gl_info().is_core_profile())
        {
            steps_count = (unsigned int) (2 * (4 + int(252 * (zoom - 1.0f) / (250.0f - 1.0f))));
            init_data.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P2};
        }
        else
        {
            steps_count = 32;
            init_data.format = {GLModel::Geometry::EPrimitiveType::LineLoop, GLModel::Geometry::EVertexLayout::P2};
        }
        const float step_size = 2.0f * float(PI) / float(steps_count);
        init_data.color = {0.0f, 1.0f, 0.3f, 1.0f};
        init_data.reserve_vertices(steps_count);
        init_data.reserve_indices(steps_count);

        // vertices + indices
        for (unsigned int i = 0; i < steps_count; ++i)
        {
            if (OpenGLManager::get_gl_info().is_core_profile())
            {
                if (i % 2 != 0)
                    continue;

                const float angle_i = float(i) * step_size;
                const unsigned int j = (i + 1) % steps_count;
                const float angle_j = float(j) * step_size;
                const Vec2d v_i(::cos(angle_i), ::sin(angle_i));
                const Vec2d v_j(::cos(angle_j), ::sin(angle_j));
                init_data.add_vertex(Vec2f(v_i.x(), v_i.y()));
                init_data.add_vertex(Vec2f(v_j.x(), v_j.y()));
                const size_t vcount = init_data.vertices_count();
                init_data.add_line(vcount - 2, vcount - 1);
            }
            else
            {
                const float angle = float(i) * step_size;
                const Vec2d vertex_ndc = m_parent.canvas_to_scene_ndc(
                    center + Vec2d(::cos(angle) * radius, ::sin(angle) * radius));
                init_data.add_vertex(Vec2f(float(vertex_ndc.x()), float(vertex_ndc.y())));
                init_data.add_index(i);
            }
        }

        m_circle.init_from(std::move(init_data));
    }

    GLShaderProgram *shader = OpenGLManager::get_gl_info().is_core_profile() ? m_parent.get_shader("dashed_thick_lines")
                                                                             : m_parent.get_shader("flat");
    if (shader != nullptr)
    {
        shader->start_using();
        if (OpenGLManager::get_gl_info().is_core_profile())
        {
            const Transform3d view_model_matrix =
                Geometry::translation_transform(Vec3d(center_ndc.x(), center_ndc.y(), 0.0)) *
                Geometry::scale_transform(Vec3d(2.0f * radius * vp_inv_width, 2.0f * radius * vp_inv_height, 1.0f));
            shader->set_uniform("view_model_matrix", view_model_matrix);
        }
        else
            shader->set_uniform("view_model_matrix", Transform3d::Identity());
        shader->set_uniform("projection_matrix", Transform3d::Identity());
        if (OpenGLManager::get_gl_info().is_core_profile())
        {
            const std::array<int, 4> &viewport = m_parent.get_camera().get_viewport();
            shader->set_uniform("viewport_size", Vec2d(double(viewport[2]), double(viewport[3])));
            shader->set_uniform("width", 0.25f);
            shader->set_uniform("gap_size", 0.0f);
        }
        m_circle.render();
        shader->stop_using();
    }

    glsafe(::glEnable(GL_DEPTH_TEST));
}

void GLGizmoPainterBase::render_cursor_sphere(const Transform3d &trafo) const
{
    if (s_sphere == nullptr)
    {
        s_sphere = std::make_shared<GLModel>();
        s_sphere->init_from(its_make_sphere(1.0, double(PI) / 12.0));
    }

    GLShaderProgram *shader = m_parent.get_shader("flat");
    if (shader == nullptr)
        return;

    const Transform3d complete_scaling_matrix_inverse =
        Geometry::Transformation(trafo).get_scaling_factor_matrix().inverse();

    ColorRGBA render_color = {0.0f, 0.0f, 0.0f, 0.25f};
    if (m_button_down == Button::Left)
        render_color = this->get_cursor_sphere_left_button_color();
    else if (m_button_down == Button::Right)
        render_color = this->get_cursor_sphere_right_button_color();

    shader->start_using();

    const Camera &camera = m_parent.get_camera();
    Transform3d view_model_matrix = camera.get_view_matrix() * trafo *
                                    Geometry::translation_transform(m_rr.hit.cast<double>()) *
                                    complete_scaling_matrix_inverse *
                                    Geometry::scale_transform(m_cursor_radius * Vec3d::Ones());

    shader->set_uniform("view_model_matrix", view_model_matrix);
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());

    const bool is_left_handed = Geometry::Transformation(view_model_matrix).is_left_handed();
    if (is_left_handed)
        glsafe(::glFrontFace(GL_CW));

    assert(s_sphere != nullptr);
    s_sphere->set_color(render_color);
    s_sphere->render();

    if (is_left_handed)
        glsafe(::glFrontFace(GL_CCW));

    shader->stop_using();
}

void GLGizmoPainterBase::render_cursor_height_range(const Transform3d &trafo) const
{
    const ModelObject &model_object = *m_c->selection_info()->model_object();
    const Vec3f mesh_hit_world = (trafo * m_rr.hit.cast<double>()).cast<float>();

    const std::array<float, 2> z_range = {mesh_hit_world.z() - m_height_range_z_range / 2.f,
                                          mesh_hit_world.z() + m_height_range_z_range / 2.f};

    struct SlicedPolygonsAtZ
    {
        float z;
        Polygons polygons;
    };

    std::vector<SlicedPolygonsAtZ> sliced_polygons_per_z;
    for (const float z : z_range)
    {
        sliced_polygons_per_z.push_back(
            {z, slice_mesh(model_object.volumes[m_rr.mesh_id]->mesh().its, z, MeshSlicingParams(trafo))});
    }

    const size_t max_vertices_cnt = std::accumulate(sliced_polygons_per_z.cbegin(), sliced_polygons_per_z.cend(), 0,
                                                    [](const size_t sum, const SlicedPolygonsAtZ &polygons_at_z)
                                                    { return sum + count_points(polygons_at_z.polygons); });

    GLModel::Geometry z_range_geometry;
    z_range_geometry.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
    z_range_geometry.reserve_vertices(max_vertices_cnt);
    z_range_geometry.reserve_indices(max_vertices_cnt);
    z_range_geometry.color = ColorRGBA::WHITE();

    size_t vertices_cnt = 0;
    for (const SlicedPolygonsAtZ &polygons_at_z : sliced_polygons_per_z)
    {
        for (const Luminary::Polygon &polygon : polygons_at_z.polygons)
        {
            for (const Point &pt : polygon.points)
                z_range_geometry.add_vertex(Vec3f(unscaled<float>(pt.x()), unscaled<float>(pt.y()), polygons_at_z.z));

            for (size_t pt_idx = 1; pt_idx < polygon.points.size(); ++pt_idx)
                z_range_geometry.add_line(vertices_cnt + pt_idx - 1, vertices_cnt + pt_idx);

            z_range_geometry.add_line(vertices_cnt + polygon.points.size() - 1, vertices_cnt);

            vertices_cnt += polygon.points.size();
        }
    }

    GLModel z_range_model;
    if (!z_range_geometry.is_empty())
        z_range_model.init_from(std::move(z_range_geometry));

    const Camera &camera = m_parent.get_camera();
    const Transform3d view_model_matrix = camera.get_view_matrix();

    GLShaderProgram *shader = m_parent.get_shader("mm_contour");
    if (shader == nullptr)
        return;

    shader->start_using();
    shader->set_uniform("offset", OpenGLManager::get_gl_info().is_mesa() ? 0.0005 : 0.00001);
    shader->set_uniform("view_model_matrix", view_model_matrix);
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    ScopeGuard guard(
        [shader]()
        {
            if (shader)
                shader->stop_using();
        });

    const bool is_left_handed = Geometry::Transformation(view_model_matrix).is_left_handed();
    if (is_left_handed)
        glsafe(::glFrontFace(GL_CW));

    z_range_model.render();

    if (is_left_handed)
        glsafe(::glFrontFace(GL_CCW));

    shader->stop_using();
}

bool GLGizmoPainterBase::is_mesh_point_clipped(const Vec3d &point, const Transform3d &trafo) const
{
    if (m_c->object_clipper()->get_position() == 0.)
        return false;

    const Vec3d transformed_point = trafo * point;
    return m_c->object_clipper()->get_clipping_plane()->is_point_clipped(transformed_point);
}

// Interpolate points between the previous and current mouse positions, which are then projected onto the object.
// Returned projected mouse positions are grouped by mesh_idx. It may contain multiple std::vector<GLGizmoPainterBase::ProjectedMousePosition>
// with the same mesh_idx, but all items in std::vector<GLGizmoPainterBase::ProjectedMousePosition> always have the same mesh_idx.
std::vector<std::vector<GLGizmoPainterBase::ProjectedMousePosition>> GLGizmoPainterBase::get_projected_mouse_positions(
    const Vec2d &mouse_position, const double resolution, const std::vector<Transform3d> &trafo_matrices) const
{
    // List of mouse positions that will be used as seeds for painting.
    std::vector<Vec2d> mouse_positions{mouse_position};
    if (m_last_mouse_click != Vec2d::Zero())
    {
        // In case current mouse position is far from the last one,
        // add several positions from between into the list, so there
        // are no gaps in the painted region.
        if (size_t patches_in_between = size_t((mouse_position - m_last_mouse_click).norm() / resolution);
            patches_in_between > 0)
        {
            const Vec2d diff = (m_last_mouse_click - mouse_position) / (patches_in_between + 1);
            for (size_t patch_idx = 1; patch_idx <= patches_in_between; ++patch_idx)
                mouse_positions.emplace_back(mouse_position + patch_idx * diff);
            mouse_positions.emplace_back(m_last_mouse_click);
        }
    }

    const Camera &camera = m_parent.get_camera();
    std::vector<ProjectedMousePosition> mesh_hit_points;
    mesh_hit_points.reserve(mouse_positions.size());

    // In mesh_hit_points only the last item could have mesh_id == -1, any other items mustn't.
    for (const Vec2d &mp : mouse_positions)
    {
        update_raycast_cache(mp, camera, trafo_matrices);
        mesh_hit_points.push_back({m_rr.hit, m_rr.mesh_id, m_rr.facet});
        if (m_rr.mesh_id == -1)
            break;
    }

    // Divide mesh_hit_points into groups with the same mesh_idx. It may contain multiple groups with the same mesh_idx.
    std::vector<std::vector<ProjectedMousePosition>> mesh_hit_points_by_mesh;
    for (size_t prev_mesh_hit_point = 0, curr_mesh_hit_point = 0; curr_mesh_hit_point < mesh_hit_points.size();
         ++curr_mesh_hit_point)
    {
        size_t next_mesh_hit_point = curr_mesh_hit_point + 1;
        if (next_mesh_hit_point >= mesh_hit_points.size() ||
            mesh_hit_points[curr_mesh_hit_point].mesh_idx != mesh_hit_points[next_mesh_hit_point].mesh_idx)
        {
            mesh_hit_points_by_mesh.emplace_back();
            mesh_hit_points_by_mesh.back().insert(mesh_hit_points_by_mesh.back().end(),
                                                  mesh_hit_points.begin() + int(prev_mesh_hit_point),
                                                  mesh_hit_points.begin() + int(next_mesh_hit_point));
            prev_mesh_hit_point = next_mesh_hit_point;
        }
    }

    auto on_same_facet = [](std::vector<ProjectedMousePosition> &hit_points) -> bool
    {
        for (const ProjectedMousePosition &mesh_hit_point : hit_points)
            if (mesh_hit_point.facet_idx != hit_points.front().facet_idx)
                return false;
        return true;
    };

    struct Plane
    {
        Vec3d origin;
        Vec3d first_axis;
        Vec3d second_axis;
    };
    auto find_plane = [](std::vector<ProjectedMousePosition> &hit_points) -> std::optional<Plane>
    {
        assert(hit_points.size() >= 3);
        for (size_t third_idx = 2; third_idx < hit_points.size(); ++third_idx)
        {
            const Vec3d &first_point = hit_points[third_idx - 2].mesh_hit.cast<double>();
            const Vec3d &second_point = hit_points[third_idx - 1].mesh_hit.cast<double>();
            const Vec3d &third_point = hit_points[third_idx].mesh_hit.cast<double>();

            const Vec3d first_vec = first_point - second_point;
            const Vec3d second_vec = third_point - second_point;

            // If three points aren't collinear, then there exists only one plane going through all points.
            if (first_vec.cross(second_vec).squaredNorm() > sqr(EPSILON))
            {
                const Vec3d first_axis_vec_n = first_vec.normalized();
                // Make second_vec perpendicular to first_axis_vec_n using Gram-Schmidt orthogonalization process
                const Vec3d second_axis_vec_n =
                    (second_vec - (first_vec.dot(second_vec) / first_vec.dot(first_vec)) * first_vec).normalized();
                return Plane{second_point, first_axis_vec_n, second_axis_vec_n};
            }
        }

        return std::nullopt;
    };

    for (std::vector<ProjectedMousePosition> &hit_points : mesh_hit_points_by_mesh)
    {
        assert(!hit_points.empty());
        if (hit_points.back().mesh_idx == -1)
            break;

        if (hit_points.size() <= 2)
            continue;

        if (on_same_facet(hit_points))
        {
            hit_points = {hit_points.front(), hit_points.back()};
        }
        else if (std::optional<Plane> plane = find_plane(hit_points); plane)
        {
            Luminary::Polyline polyline;
            polyline.points.reserve(hit_points.size());
            // Project hit_points into its plane to simplified them in the next step.
            for (auto &hit_point : hit_points)
            {
                const Vec3d &point = hit_point.mesh_hit.cast<double>();
                const double x_cord = plane->first_axis.dot(point - plane->origin);
                const double y_cord = plane->second_axis.dot(point - plane->origin);
                polyline.points.emplace_back(scale_(x_cord), scale_(y_cord));
            }

            polyline.simplify(scale_(m_cursor_radius) / 10.);

            const int mesh_idx = hit_points.front().mesh_idx;
            std::vector<ProjectedMousePosition> new_hit_points;
            new_hit_points.reserve(polyline.points.size());
            // Project 2D simplified hit_points beck to 3D.
            for (const Point &point : polyline.points)
            {
                const double x_cord = unscale<double>(point.x());
                const double y_cord = unscale<double>(point.y());
                const Vec3d new_hit_point = plane->origin + x_cord * plane->first_axis + y_cord * plane->second_axis;
                const int facet_idx = m_c->raycaster()->raycasters()[mesh_idx]->get_closest_facet(
                    new_hit_point.cast<float>());
                new_hit_points.push_back({new_hit_point.cast<float>(), mesh_idx, size_t(facet_idx)});
            }

            hit_points = new_hit_points;
        }
        else
        {
            hit_points = {hit_points.front(), hit_points.back()};
        }
    }

    return mesh_hit_points_by_mesh;
}

// Following function is called from GLCanvas3D to inform the gizmo about a mouse/keyboard event.
// The gizmo has an opportunity to react - if it does, it should return true so that the Canvas3D is
// aware that the event was reacted to and stops trying to make different sense of it. If the gizmo
// concludes that the event was not intended for it, it should return false.
bool GLGizmoPainterBase::gizmo_event(GizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down,
                                     bool control_down)
{
    if (action == GizmoEventType::MouseWheelUp || action == GizmoEventType::MouseWheelDown)
    {
        // On Windows Right ALT could be reported as Left ALT + Control.
        // In such cases, we want to prioritize ALT over Control.
        if (!alt_down && control_down)
        {
            double pos = m_c->object_clipper()->get_position();
            pos = action == GizmoEventType::MouseWheelDown ? std::max(0., pos - 0.01) : std::min(1., pos + 0.01);
            m_c->object_clipper()->set_position_by_ratio(pos, true);
            return true;
        }
        else if (alt_down)
        {
            if (m_tool_type == ToolType::BRUSH && (m_cursor_type == TriangleSelector::CursorType::SPHERE ||
                                                   m_cursor_type == TriangleSelector::CursorType::CIRCLE))
            {
                m_cursor_radius = action == GizmoEventType::MouseWheelDown
                                      ? std::max(m_cursor_radius - this->get_cursor_radius_step(),
                                                 this->get_cursor_radius_min())
                                      : std::min(m_cursor_radius + this->get_cursor_radius_step(),
                                                 this->get_cursor_radius_max());
                m_parent.set_as_dirty();
                return true;
            }
            else if (m_tool_type == ToolType::SMART_FILL || m_tool_type == ToolType::BUCKET_FILL)
            {
                float &fill_angle = (m_tool_type == ToolType::SMART_FILL) ? m_smart_fill_angle : m_bucket_fill_angle;
                fill_angle = (action == GizmoEventType::MouseWheelDown)
                                 ? std::max(fill_angle - SmartFillAngleStep, SmartFillAngleMin)
                                 : std::min(fill_angle + SmartFillAngleStep, SmartFillAngleMax);

                m_parent.set_as_dirty();
                if (m_rr.mesh_id != -1)
                {
                    const Selection &selection = m_parent.get_selection();
                    const ModelObject *mo = m_c->selection_info()->model_object();
                    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
                    const Transform3d trafo_matrix = mi->get_transformation().get_matrix() *
                                                     mo->volumes[m_rr.mesh_id]->get_matrix();
                    const TriangleSelector::ClippingPlane &clipping_plane =
                        this->get_clipping_plane_in_volume_coordinates(trafo_matrix);

                    if (m_tool_type == ToolType::SMART_FILL)
                    {
                        const Transform3d trafo_matrix_not_translate = mi->get_transformation().get_matrix_no_offset() *
                                                                       mo->volumes[m_rr.mesh_id]->get_matrix_no_offset();
                        m_triangle_selectors[m_rr.mesh_id]->seed_fill_select_triangles(
                            m_rr.hit, int(m_rr.facet), trafo_matrix_not_translate, clipping_plane, m_smart_fill_angle,
                            SmartFillGapArea, m_paint_on_overhangs_only ? m_highlight_by_angle_threshold_deg : 0.f,
                            TriangleSelector::ForceReselection::YES);
                    }
                    else
                    {
                        assert(m_tool_type == ToolType::BUCKET_FILL);
                        m_triangle_selectors[m_rr.mesh_id]->bucket_fill_select_triangles(
                            m_rr.hit, int(m_rr.facet), clipping_plane, m_bucket_fill_angle, BucketFillGapArea,
                            TriangleSelector::BucketFillPropagate::YES, TriangleSelector::ForceReselection::YES);
                    }

                    m_triangle_selectors[m_rr.mesh_id]->request_update_render_data();
                    m_seed_fill_last_mesh_id = m_rr.mesh_id;
                }
                return true;
            }
            else if (m_tool_type == ToolType::HEIGHT_RANGE)
            {
                m_height_range_z_range = action == GizmoEventType::MouseWheelDown
                                             ? std::max(m_height_range_z_range - HeightRangeZRangeStep,
                                                        HeightRangeZRangeMin)
                                             : std::min(m_height_range_z_range + HeightRangeZRangeStep,
                                                        HeightRangeZRangeMax);
                m_parent.set_as_dirty();
                return true;
            }

            return false;
        }
    }

    if (action == GizmoEventType::ResetClippingPlane)
    {
        m_c->object_clipper()->set_position_by_ratio(-1., false);
        return true;
    }

    if (action == GizmoEventType::Escape)
    {
        if (m_line_start_set)
        {
            // Cancel line drawing mode but stay in the gizmo
            reset_line_drawing_state();
            m_parent.set_as_dirty();
            return true; // We handled it, don't exit the gizmo
        }
        // If not in line mode, return false to allow default behavior
        return false;
    }

    // Start line with Ctrl+click, or continue line if already started
    // This allows Shift+Left to be used for erasing (consistent with other painting gizmos)
    bool is_line_action = (control_down && !m_line_start_set &&
                           (action == GizmoEventType::LeftDown || action == GizmoEventType::RightDown)) ||
                          (m_line_start_set &&
                           (action == GizmoEventType::LeftDown || action == GizmoEventType::RightDown ||
                            action == GizmoEventType::Moving));

    if (is_line_action && m_tool_type == ToolType::BRUSH)
    {
        if (action == GizmoEventType::LeftDown || action == GizmoEventType::RightDown)
        {
            // Get the current mouse hit position
            const Camera &camera = m_parent.get_camera();
            const Selection &selection = m_parent.get_selection();
            const ModelObject *mo = m_c->selection_info()->model_object();
            const ModelInstance *mi = mo->instances[selection.get_instance_idx()];

            // Precalculate transformations
            std::vector<Transform3d> trafo_matrices;
            for (const ModelVolume *mv : mo->volumes)
                if (mv->is_model_part())
                    trafo_matrices.emplace_back(mi->get_transformation().get_matrix() * mv->get_matrix());

            // Update raycast to get current position
            update_raycast_cache(mouse_position, camera, trafo_matrices);

            if (m_rr.mesh_id == -1)
                return false; // No valid hit

            if (!m_line_start_set)
            {
                // First click - set start point
                m_line_start_pos = m_rr.hit;
                m_line_start_mesh_idx = m_rr.mesh_id;
                m_line_start_facet_idx = m_rr.facet;
                m_line_start_set = true;
                // The arming click is not a stroke: m_button_down stays clear so the release
                // after it does not take a zero-delta snapshot or start a drag.
                m_line_button_type = (action == GizmoEventType::LeftDown) ? Button::Left : Button::Right;
                m_parent.set_as_dirty();
                return true;
            }
            else
            {
                // Second click - draw line
                if (m_rr.mesh_id == m_line_start_mesh_idx)
                { // Only draw on same mesh
                    if (const std::optional<LinePath> path = build_line_path(m_rr.hit, m_rr.facet, control_down))
                    {
                        paint_line_path(*path);

                        // Take snapshot for undo
                        wxString action_name = _L("Paint line");
                        m_parent.take_gizmo_snapshot(std::string(action_name.ToUTF8().data()));
                        update_model_object();
                    }
                }

                // Reset for next line
                m_line_start_set = false;
                m_line_preview.reset();
                m_button_down = Button::None;
                m_line_button_type = Button::None;
                m_line_snapped = false;
                m_parent.set_as_dirty();
                return true;
            }
        }

        if (action == GizmoEventType::Moving && m_line_start_set)
        {
            // Update preview while moving
            m_line_snap_held = control_down;
            update_line_preview(mouse_position);
            return false;
        }
    }

    if (action == GizmoEventType::LeftDown || action == GizmoEventType::RightDown ||
        (action == GizmoEventType::Dragging && m_button_down != Button::None))
    {
        if (m_triangle_selectors.empty())
            return false;

        // Shift+Left acts as eraser (sets to NONE)
        // Note: Ctrl+Click starts line mode (handled above), Shift+Left erases
        TriangleStateType new_state = TriangleStateType::NONE;
        if (!shift_down)
        {
            if (action == GizmoEventType::Dragging)
                new_state = m_button_down == Button::Left ? this->get_left_button_state_type()
                                                          : this->get_right_button_state_type();
            else
                new_state = action == GizmoEventType::LeftDown ? this->get_left_button_state_type()
                                                               : this->get_right_button_state_type();
        }

        const Camera &camera = m_parent.get_camera();
        const Selection &selection = m_parent.get_selection();
        const ModelObject *mo = m_c->selection_info()->model_object();
        const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
        const Transform3d instance_trafo = mi->get_transformation().get_matrix();
        const Transform3d instance_trafo_not_translate = mi->get_transformation().get_matrix_no_offset();

        // Precalculate transformations of individual meshes.
        std::vector<Transform3d> trafo_matrices;
        std::vector<Transform3d> trafo_matrices_not_translate;
        for (const ModelVolume *mv : mo->volumes)
            if (mv->is_model_part())
            {
                trafo_matrices.emplace_back(instance_trafo * mv->get_matrix());
                trafo_matrices_not_translate.emplace_back(instance_trafo_not_translate * mv->get_matrix_no_offset());
            }

        std::vector<std::vector<ProjectedMousePosition>> projected_mouse_positions_by_mesh =
            get_projected_mouse_positions(mouse_position, 1., trafo_matrices);
        m_last_mouse_click = Vec2d::Zero(); // only actual hits should be saved

        for (const std::vector<ProjectedMousePosition> &projected_mouse_positions : projected_mouse_positions_by_mesh)
        {
            assert(!projected_mouse_positions.empty());
            const int mesh_idx = projected_mouse_positions.front().mesh_idx;
            const bool dragging_while_painting = (action == GizmoEventType::Dragging && m_button_down != Button::None);

            // The mouse button click detection is enabled when there is a valid hit.
            // Missing the object entirely
            // shall not capture the mouse.
            if (mesh_idx != -1)
                if (m_button_down == Button::None)
                    m_button_down = ((action == GizmoEventType::LeftDown) ? Button::Left : Button::Right);

            // In case we have no valid hit, we can return. The event will be stopped when
            // dragging while painting (to prevent scene rotations and moving the object)
            if (mesh_idx == -1)
                return dragging_while_painting;

            const Transform3d &trafo_matrix = trafo_matrices[mesh_idx];
            const Transform3d &trafo_matrix_not_translate = trafo_matrices_not_translate[mesh_idx];

            // Calculate direction from camera to the hit (in mesh coords):
            Vec3f camera_pos = (trafo_matrix.inverse() * camera.get_position()).cast<float>();

            assert(mesh_idx < int(m_triangle_selectors.size()));
            const TriangleSelector::ClippingPlane &clp = this->get_clipping_plane_in_volume_coordinates(trafo_matrix);
            if (m_tool_type == ToolType::SMART_FILL || m_tool_type == ToolType::BUCKET_FILL ||
                (m_tool_type == ToolType::BRUSH && m_cursor_type == TriangleSelector::CursorType::POINTER))
            {
                for (const ProjectedMousePosition &projected_mouse_position : projected_mouse_positions)
                {
                    assert(projected_mouse_position.mesh_idx == mesh_idx);
                    const Vec3f mesh_hit = projected_mouse_position.mesh_hit;
                    const int facet_idx = int(projected_mouse_position.facet_idx);

                    m_triangle_selectors[mesh_idx]->seed_fill_apply_on_triangles(new_state);

                    if (m_tool_type == ToolType::SMART_FILL)
                    {
                        m_triangle_selectors[mesh_idx]->seed_fill_select_triangles(
                            mesh_hit, facet_idx, trafo_matrix_not_translate, clp, m_smart_fill_angle, SmartFillGapArea,
                            (m_paint_on_overhangs_only ? m_highlight_by_angle_threshold_deg : 0.f),
                            TriangleSelector::ForceReselection::YES);
                    }
                    else if (m_tool_type == ToolType::BRUSH && m_cursor_type == TriangleSelector::CursorType::POINTER)
                    {
                        m_triangle_selectors[mesh_idx]->bucket_fill_select_triangles(
                            mesh_hit, facet_idx, clp, m_bucket_fill_angle, BucketFillGapArea,
                            TriangleSelector::BucketFillPropagate::NO, TriangleSelector::ForceReselection::YES);
                    }
                    else if (m_tool_type == ToolType::BUCKET_FILL)
                    {
                        m_triangle_selectors[mesh_idx]->bucket_fill_select_triangles(
                            mesh_hit, facet_idx, clp, m_bucket_fill_angle, BucketFillGapArea,
                            TriangleSelector::BucketFillPropagate::YES, TriangleSelector::ForceReselection::YES);
                    }

                    m_seed_fill_last_mesh_id = -1;
                }
            }
            else if (m_tool_type == ToolType::BRUSH)
            {
                assert(m_cursor_type == TriangleSelector::CursorType::CIRCLE ||
                       m_cursor_type == TriangleSelector::CursorType::SPHERE);

                if (projected_mouse_positions.size() == 1)
                {
                    const ProjectedMousePosition &first_position = projected_mouse_positions.front();
                    std::unique_ptr<TriangleSelector::Cursor> cursor =
                        TriangleSelector::SinglePointCursor::cursor_factory(first_position.mesh_hit, camera_pos,
                                                                            m_cursor_radius, m_cursor_type,
                                                                            trafo_matrix, clp);
                    m_triangle_selectors[mesh_idx]->select_patch(int(first_position.facet_idx), std::move(cursor),
                                                                 new_state, trafo_matrix_not_translate,
                                                                 m_triangle_splitting_enabled,
                                                                 m_paint_on_overhangs_only
                                                                     ? m_highlight_by_angle_threshold_deg
                                                                     : 0.f);
                }
                else
                {
                    for (auto first_position_it = projected_mouse_positions.cbegin();
                         first_position_it != projected_mouse_positions.cend() - 1; ++first_position_it)
                    {
                        auto second_position_it = first_position_it + 1;
                        std::unique_ptr<TriangleSelector::Cursor> cursor =
                            TriangleSelector::DoublePointCursor::cursor_factory(first_position_it->mesh_hit,
                                                                                second_position_it->mesh_hit,
                                                                                camera_pos, m_cursor_radius,
                                                                                m_cursor_type, trafo_matrix, clp);
                        m_triangle_selectors[mesh_idx]->select_patch(
                            int(first_position_it->facet_idx), std::move(cursor), new_state, trafo_matrix_not_translate,
                            m_triangle_splitting_enabled,
                            m_paint_on_overhangs_only ? m_highlight_by_angle_threshold_deg : 0.f);
                    }
                }
            }
            else if (m_tool_type == ToolType::HEIGHT_RANGE)
            {
                for (const ProjectedMousePosition &projected_mouse_position : projected_mouse_positions)
                {
                    const Vec3f &mesh_hit = projected_mouse_position.mesh_hit;
                    const int facet_idx = int(projected_mouse_position.facet_idx);
                    const BoundingBoxf3 mesh_bbox =
                        mo->volumes[projected_mouse_position.mesh_idx]->mesh().bounding_box();

                    std::unique_ptr<TriangleSelector::Cursor> cursor = std::make_unique<TriangleSelector::HeightRange>(
                        mesh_hit, mesh_bbox, m_height_range_z_range, trafo_matrix, clp);
                    m_triangle_selectors[mesh_idx]->select_patch(facet_idx, std::move(cursor), new_state,
                                                                 trafo_matrix_not_translate,
                                                                 m_triangle_splitting_enabled,
                                                                 m_paint_on_overhangs_only
                                                                     ? m_highlight_by_angle_threshold_deg
                                                                     : 0.f);
                }
            }

            m_triangle_selectors[mesh_idx]->request_update_render_data();
            m_last_mouse_click = mouse_position;
        }

        return true;
    }

    if (action == GizmoEventType::Moving &&
        (m_tool_type == ToolType::SMART_FILL || m_tool_type == ToolType::BUCKET_FILL ||
         (m_tool_type == ToolType::BRUSH && m_cursor_type == TriangleSelector::CursorType::POINTER)))
    {
        if (m_triangle_selectors.empty())
            return false;

        const Camera &camera = m_parent.get_camera();
        const Selection &selection = m_parent.get_selection();
        const ModelObject *mo = m_c->selection_info()->model_object();
        const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
        const Transform3d instance_trafo = mi->get_transformation().get_matrix();
        const Transform3d instance_trafo_not_translate = mi->get_transformation().get_matrix_no_offset();

        // Precalculate transformations of individual meshes.
        std::vector<Transform3d> trafo_matrices;
        std::vector<Transform3d> trafo_matrices_not_translate;
        for (const ModelVolume *mv : mo->volumes)
            if (mv->is_model_part())
            {
                trafo_matrices.emplace_back(instance_trafo * mv->get_matrix());
                trafo_matrices_not_translate.emplace_back(instance_trafo_not_translate * mv->get_matrix_no_offset());
            }

        // Now "click" into all the prepared points and spill paint around them.
        update_raycast_cache(mouse_position, camera, trafo_matrices);

        auto seed_fill_unselect_all = [this]()
        {
            for (auto &triangle_selector : m_triangle_selectors)
            {
                triangle_selector->seed_fill_unselect_all_triangles();
                triangle_selector->request_update_render_data();
            }
        };

        if (m_rr.mesh_id == -1)
        {
            // Clean selected by seed fill for all triangles in all meshes when a mouse isn't pointing on any mesh.
            seed_fill_unselect_all();
            m_seed_fill_last_mesh_id = -1;

            // In case we have no valid hit, we can return.
            return false;
        }

        // The mouse moved from one object's volume to another one. So it is needed to unselect all triangles selected by seed fill.
        if (m_rr.mesh_id != m_seed_fill_last_mesh_id)
            seed_fill_unselect_all();

        const Transform3d &trafo_matrix = trafo_matrices[m_rr.mesh_id];
        const Transform3d &trafo_matrix_not_translate = trafo_matrices_not_translate[m_rr.mesh_id];

        assert(m_rr.mesh_id < int(m_triangle_selectors.size()));
        const TriangleSelector::ClippingPlane &clp = this->get_clipping_plane_in_volume_coordinates(trafo_matrix);
        if (m_tool_type == ToolType::SMART_FILL)
            m_triangle_selectors[m_rr.mesh_id]->seed_fill_select_triangles(
                m_rr.hit, int(m_rr.facet), trafo_matrix_not_translate, clp, m_smart_fill_angle, SmartFillGapArea,
                m_paint_on_overhangs_only ? m_highlight_by_angle_threshold_deg : 0.f);
        else if (m_tool_type == ToolType::BRUSH && m_cursor_type == TriangleSelector::CursorType::POINTER)
            m_triangle_selectors[m_rr.mesh_id]->bucket_fill_select_triangles(m_rr.hit, int(m_rr.facet), clp,
                                                                             m_bucket_fill_angle, BucketFillGapArea,
                                                                             TriangleSelector::BucketFillPropagate::NO);
        else if (m_tool_type == ToolType::BUCKET_FILL)
            m_triangle_selectors[m_rr.mesh_id]->bucket_fill_select_triangles(m_rr.hit, int(m_rr.facet), clp,
                                                                             m_bucket_fill_angle, BucketFillGapArea,
                                                                             TriangleSelector::BucketFillPropagate::YES);
        m_triangle_selectors[m_rr.mesh_id]->request_update_render_data();
        m_seed_fill_last_mesh_id = m_rr.mesh_id;
        return true;
    }

    if ((action == GizmoEventType::LeftUp || action == GizmoEventType::RightUp) && m_button_down != Button::None)
    {
        // Take snapshot and update ModelVolume data.
        // Shift is the eraser (the stroke painted NONE); Ctrl arms the line tool.
        wxString action_name = this->handle_snapshot_action_name(shift_down, m_button_down);
        m_parent.take_gizmo_snapshot(std::string(action_name.ToUTF8().data()));
        update_model_object();

        m_button_down = Button::None;
        m_last_mouse_click = Vec2d::Zero();
        return true;
    }

    return false;
}

bool GLGizmoPainterBase::on_mouse(const MouseInput &mouse)
{
    Vec2i mouse_coord((int) mouse.x, (int) mouse.y);
    Vec2d mouse_pos = mouse_coord.cast<double>();

    if (mouse.type == MouseEventType::Motion && !mouse.dragging)
    {
        gizmo_event(GizmoEventType::Moving, mouse_pos, mouse.shift, mouse.alt, mouse.cmd);
        return false;
    }

    bool control_down = mouse.cmd;

    const Selection &selection = m_parent.get_selection();
    int selected_object_idx = selection.get_object_idx();
    if (mouse.type == MouseEventType::LeftDown)
    {
        if (gizmo_event(GizmoEventType::LeftDown, mouse_pos, mouse.shift, mouse.alt, control_down))
            return true;
    }
    else if (mouse.type == MouseEventType::RightDown)
    {
        if (selected_object_idx != -1 &&
            gizmo_event(GizmoEventType::RightDown, mouse_pos, mouse.shift, mouse.alt, control_down))
            return true;
    }
    else if (mouse.dragging)
    {
        if (m_parent.get_move_volume_id() != -1)
            return true;
        if (gizmo_event(GizmoEventType::Dragging, mouse_pos, mouse.shift, mouse.alt, control_down))
        {
            m_parent.set_as_dirty();
            return true;
        }
    }
    else if (mouse.type == MouseEventType::LeftUp)
    {
        if (!m_parent.is_mouse_dragging())
        {
            gizmo_event(GizmoEventType::LeftUp, mouse_pos, mouse.shift, mouse.alt, control_down);
            return true;
        }
    }
    else if (mouse.type == MouseEventType::RightUp)
    {
        if (!m_parent.is_mouse_dragging())
        {
            gizmo_event(GizmoEventType::RightUp, mouse_pos, mouse.shift, mouse.alt, control_down);
            return true;
        }
    }
    return false;
}

void GLGizmoPainterBase::update_raycast_cache(const Vec2d &mouse_position, const Camera &camera,
                                              const std::vector<Transform3d> &trafo_matrices) const
{
    if (m_rr.mouse_position == mouse_position)
    {
        // Same query as last time - the answer is already in the cache.
        return;
    }

    Vec3f normal = Vec3f::Zero();
    Vec3f hit = Vec3f::Zero();
    size_t facet = 0;
    Vec3f closest_hit = Vec3f::Zero();
    double closest_hit_squared_distance = std::numeric_limits<double>::max();
    size_t closest_facet = 0;
    int closest_hit_mesh_id = -1;

    // Cast a ray on all meshes, pick the closest hit and save it for the respective mesh
    for (int mesh_id = 0; mesh_id < int(trafo_matrices.size()); ++mesh_id)
    {
        if (m_c->raycaster()->raycasters()[mesh_id]->unproject_on_mesh(mouse_position, trafo_matrices[mesh_id], camera,
                                                                       hit, normal,
                                                                       m_c->object_clipper()->get_clipping_plane(),
                                                                       &facet, false))
        {
            // In case this hit is clipped, skip it.
            if (is_mesh_point_clipped(hit.cast<double>(), trafo_matrices[mesh_id]))
                continue;

            // Is this hit the closest to the camera so far?
            double hit_squared_distance =
                (camera.get_position() - trafo_matrices[mesh_id] * hit.cast<double>()).squaredNorm();
            if (hit_squared_distance < closest_hit_squared_distance)
            {
                closest_hit_squared_distance = hit_squared_distance;
                closest_facet = facet;
                closest_hit_mesh_id = mesh_id;
                closest_hit = hit;
            }
        }
    }

    m_rr = {mouse_position, closest_hit_mesh_id, closest_hit, closest_facet};
}

bool GLGizmoPainterBase::on_is_activable() const
{
    const Selection &selection = m_parent.get_selection();

    if (m_parent.preset_bundle()->printers.get_edited_preset().printer_technology() != ptFFF ||
        !selection.is_single_full_instance() || m_parent.get_mode() == comSimple)
        return false;

    // Check that none of the selected volumes is outside.
    const Selection::IndicesList &list = selection.get_volume_idxs();
    return std::all_of(list.cbegin(), list.cend(),
                       [&selection](unsigned int idx) { return !selection.get_volume(idx)->is_outside; });
}

bool GLGizmoPainterBase::on_is_selectable() const
{
    return (m_parent.preset_bundle()->printers.get_edited_preset().printer_technology() == ptFFF &&
            m_parent.get_mode() != comSimple);
}

CommonGizmosDataID GLGizmoPainterBase::on_get_requirements() const
{
    return CommonGizmosDataID(int(CommonGizmosDataID::SelectionInfo) | int(CommonGizmosDataID::InstancesHider) |
                              int(CommonGizmosDataID::Raycaster) | int(CommonGizmosDataID::ObjectClipper));
}

void GLGizmoPainterBase::on_set_state()
{
    if (m_state == m_old_state)
        return;

    if (m_state == On && m_old_state != On)
    { // the gizmo was just turned on
        on_opening();
    }
    if (m_state == Off && m_old_state != Off)
    { // the gizmo was just turned Off
        // we are actually shutting down
        on_shutdown();
        m_old_mo_id = -1;
        //m_iva.release_geometry();
        m_triangle_selectors.clear();
        reset_line_drawing_state();
    }
    m_old_state = m_state;
}

void GLGizmoPainterBase::on_load(cereal::BinaryInputArchive &)
{
    // We should update the gizmo from current ModelObject, but it is not
    // possible at this point. That would require having updated selection and
    // common gizmos data, which is not done at this point. Instead, save
    // a flag to do the update in set_painter_gizmo_data, which will be called
    // soon after.
    m_schedule_update = true;
}

TriangleSelector::ClippingPlane GLGizmoPainterBase::get_clipping_plane_in_volume_coordinates(
    const Transform3d &trafo) const
{
    const ::DSKY::ClippingPlane *const clipping_plane = m_c->object_clipper()->get_clipping_plane();
    if (clipping_plane == nullptr || !clipping_plane->is_active())
        return {};

    const Vec3d clp_normal = clipping_plane->get_normal();
    const double clp_offset = clipping_plane->get_offset();

    const Transform3d trafo_normal = Transform3d(trafo.linear().transpose());
    const Transform3d trafo_inv = trafo.inverse();

    Vec3d point_on_plane = clp_normal * clp_offset;
    Vec3d point_on_plane_transformed = trafo_inv * point_on_plane;
    Vec3d normal_transformed = trafo_normal * clp_normal;
    auto offset_transformed = float(point_on_plane_transformed.dot(normal_transformed));

    return TriangleSelector::ClippingPlane({float(normal_transformed.x()), float(normal_transformed.y()),
                                            float(normal_transformed.z()), offset_transformed});
}

ColorRGBA TriangleSelectorGUI::get_seed_fill_color(const ColorRGBA &base_color)
{
    return saturate(base_color, 0.75f);
}

void TriangleSelectorGUI::render(ImGuiWrapper *imgui, const Transform3d &matrix, const Camera &camera)
{
    // Colors indexed by state value (0-9). 0=unused, 1=ENFORCER, 2=BLOCKER, 3=ORGANIC, 4=GRID, 5=BAOBAB, 6-9=extended.
    static const std::array<ColorRGBA, 10> default_state_colors = {{
        GLVolume::NEUTRAL_COLOR,    // 0: NONE
        {0.47f, 0.47f, 1.0f, 1.0f}, // 1: Enforcer - blue
        {1.0f, 0.44f, 0.44f, 1.0f}, // 2: Blocker - red
        {0.3f, 0.7f, 0.3f, 1.0f},   // 3: Organic - green
        {0.6f, 0.3f, 0.85f, 1.0f},  // 4: Grid - purple
        {0.8f, 0.42f, 0.2f, 1.0f},  // 5: Baobab - terracotta
        {0.2f, 0.75f, 0.75f, 1.0f}, // 6: teal
        {0.9f, 0.85f, 0.15f, 1.0f}, // 7: yellow
        {0.9f, 0.35f, 0.65f, 1.0f}, // 8: pink
        {0.35f, 0.55f, 0.8f, 1.0f}, // 9: steel blue
    }};
    std::array<ColorRGBA, 10> state_colors = default_state_colors;
    for (size_t i = 0; i < state_colors.size(); ++i)
        if (m_state_color_overrides[i])
            state_colors[i] = *m_state_color_overrides[i];

    if (m_update_render_data)
    {
        update_render_data();
        m_update_render_data = false;
    }

    auto *shader = m_get_current_shader ? m_get_current_shader() : nullptr;
    if (!shader)
        return;

    assert(shader->get_name() == "gouraud" || shader->get_name() == "phong");

    for (auto iva :
         {std::make_pair(&m_iva_enforcers, state_colors[1]), std::make_pair(&m_iva_blockers, state_colors[2]),
          std::make_pair(&m_iva_organic_enforcers, state_colors[3]),
          std::make_pair(&m_iva_grid_enforcers, state_colors[4])})
    {
        iva.first->set_color(iva.second);
        iva.first->render();
    }

    // Render extended state buffers (states 5-9)
    for (size_t i = 0; i < m_iva_extended.size(); ++i)
    {
        m_iva_extended[i].set_color(state_colors[5 + i]);
        m_iva_extended[i].render();
    }

    // Seed fill preview
    for (size_t i = 0; i < m_iva_seed_fills.size(); ++i)
    {
        const ColorRGBA &color = TriangleSelectorGUI::get_seed_fill_color(state_colors[i]);
        m_iva_seed_fills[i].set_color(color);
        m_iva_seed_fills[i].render();
    }

    render_paint_contour(matrix, camera);

#ifdef PREFLIGHT_TRIANGLE_SELECTOR_DEBUG
    if (imgui)
        render_debug(imgui);
    else
        assert(false); // If you want debug output, pass ptr to ImGuiWrapper.
#endif                 // PREFLIGHT_TRIANGLE_SELECTOR_DEBUG
}

void TriangleSelectorGUI::update_render_data()
{
    // Counters for committed state buffers: [0]=enforcer, [1]=blocker, [2]=organic, [3]=grid, [4..8]=extended(5-9)
    std::array<int, 9> committed_cnt{};
    std::array<int, 10> seed_fill_cnt{};

    for (auto *iva : {&m_iva_enforcers, &m_iva_blockers, &m_iva_organic_enforcers, &m_iva_grid_enforcers})
        iva->reset();
    for (auto &iva : m_iva_extended)
        iva.reset();
    for (auto &iva : m_iva_seed_fills)
        iva.reset();

    // Geometry data: 4 named + 5 extended (states 5-9) + 10 seed fill (states 0-9)
    static const auto tri_format = GLModel::Geometry::Format{GLModel::Geometry::EPrimitiveType::Triangles,
                                                             GLModel::Geometry::EVertexLayout::P3N3};
    std::array<GLModel::Geometry, 9> committed_data;
    for (auto &d : committed_data)
        d.format = tri_format;
    std::array<GLModel::Geometry, 10> seed_data;
    for (auto &d : seed_data)
        d.format = tri_format;

    // small value used to offset triangles along their normal to avoid z-fighting
    static const float offset = 0.001f;

    for (const Triangle &tr : m_triangles)
    {
        if (!tr.valid() || tr.is_split() ||
            (tr.get_state() == TriangleStateType::NONE && !tr.is_selected_by_seed_fill()))
            continue;

        int tr_state = int(tr.get_state());

        // Select geometry buffer and counter
        GLModel::Geometry *iva;
        int *cnt;
        if (tr.is_selected_by_seed_fill())
        {
            int idx = std::clamp(tr_state, 0, 9);
            iva = &seed_data[idx];
            cnt = &seed_fill_cnt[idx];
        }
        else
        {
            // Map state to committed buffer index:
            // 1=enforcer(0), 2=blocker(1), 3=organic(2), 4=grid(3), 5-9=extended(4-8)
            int idx;
            switch (tr_state)
            {
            case 1:
                idx = 0;
                break;
            case 2:
                idx = 1;
                break;
            case 3:
                idx = 2;
                break;
            case 4:
                idx = 3;
                break;
            default:
                idx = (tr_state >= 5 && tr_state <= 9) ? tr_state - 1 : 0;
                break;
            }
            iva = &committed_data[idx];
            cnt = &committed_cnt[idx];
        }

        const Vec3f &v0 = m_vertices[tr.verts_idxs[0]].v;
        const Vec3f &v1 = m_vertices[tr.verts_idxs[1]].v;
        const Vec3f &v2 = m_vertices[tr.verts_idxs[2]].v;
        const Vec3f n = (v1 - v0).cross(v2 - v1).normalized();
        const Vec3f offset_n = offset * n;
        iva->add_vertex(v0 + offset_n, n);
        iva->add_vertex(v1 + offset_n, n);
        iva->add_vertex(v2 + offset_n, n);
        iva->add_triangle((unsigned int) *cnt, (unsigned int) *cnt + 1, (unsigned int) *cnt + 2);
        *cnt += 3;
    }

    // Upload committed buffers: [0]=enforcer, [1]=blocker, [2]=organic, [3]=grid
    GLModel *committed_models[] = {&m_iva_enforcers, &m_iva_blockers, &m_iva_organic_enforcers, &m_iva_grid_enforcers};
    for (int i = 0; i < 4; ++i)
        if (!committed_data[i].is_empty())
            committed_models[i]->init_from(std::move(committed_data[i]));
    // [4..8] = extended states 5-9
    for (int i = 0; i < 5; ++i)
        if (!committed_data[4 + i].is_empty())
            m_iva_extended[i].init_from(std::move(committed_data[4 + i]));
    // Seed fill
    for (size_t i = 0; i < m_iva_seed_fills.size(); ++i)
        if (!seed_data[i].is_empty())
            m_iva_seed_fills[i].init_from(std::move(seed_data[i]));

    update_paint_contour();
}

#ifdef PREFLIGHT_TRIANGLE_SELECTOR_DEBUG
void TriangleSelectorGUI::render_debug(ImGuiWrapper *imgui)
{
    imgui->begin(std::string("TriangleSelector dialog (DEV ONLY)"),
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);
    static float edge_limit = 1.f;
    imgui->text("Edge limit (mm): ");
    imgui->slider_float("", &edge_limit, 0.1f, 8.f);
    set_edge_limit(edge_limit);
    imgui->checkbox("Show split triangles: ", m_show_triangles);
    imgui->checkbox("Show invalid triangles: ", m_show_invalid);

    int valid_triangles = m_triangles.size() - m_invalid_triangles;
    imgui->text("Valid triangles: " + std::to_string(valid_triangles) + "/" + std::to_string(m_triangles.size()));
    imgui->text("Vertices: " + std::to_string(m_vertices.size()));
    if (imgui->button("Force garbage collection"))
        garbage_collect();

    if (imgui->button("Serialize - deserialize"))
    {
        auto map = serialize();
        deserialize(map);
    }

    imgui->end();

    if (!m_show_triangles)
        return;

    enum vtype
    {
        ORIGINAL = 0,
        SPLIT,
        INVALID
    };

    for (auto &va : m_varrays)
        va.reset();

    std::array<int, 3> cnts;

    ::glScalef(1.01f, 1.01f, 1.01f);

    std::array<GLModel::Geometry, 3> varrays_data;
    for (auto &data : varrays_data)
        data.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3,
                       GLModel::Geometry::EIndexType::UINT};

    for (int tr_id = 0; tr_id < int(m_triangles.size()); ++tr_id)
    {
        const Triangle &tr = m_triangles[tr_id];
        GLModel::Geometry *va = nullptr;
        int *cnt = nullptr;
        if (tr_id < m_orig_size_indices)
        {
            va = &varrays_data[ORIGINAL];
            cnt = &cnts[ORIGINAL];
        }
        else if (tr.valid())
        {
            va = &varrays_data[SPLIT];
            cnt = &cnts[SPLIT];
        }
        else
        {
            if (!m_show_invalid)
                continue;
            va = &varrays_data[INVALID];
            cnt = &cnts[INVALID];
        }

        for (int i = 0; i < 3; ++i)
        {
            va->add_vertex(m_vertices[tr.verts_idxs[i]].v, Vec3f(0.0f, 0.0f, 1.0f));
        }
        va->add_uint_triangle((unsigned int) *cnt, (unsigned int) *cnt + 1, (unsigned int) *cnt + 2);
        *cnt += 3;
    }

    for (int i = 0; i < 3; ++i)
    {
        if (!varrays_data[i].is_empty())
            m_varrays[i].init_from(std::move(varrays_data[i]));
    }

    GLShaderProgram *curr_shader = m_get_current_shader ? m_get_current_shader() : nullptr;
    if (curr_shader != nullptr)
        curr_shader->stop_using();

    GLShaderProgram *shader = m_get_shader ? m_get_shader("flat") : nullptr;
    if (shader != nullptr)
    {
        shader->start_using();

        const Camera &camera = m_parent.get_camera();
        shader->set_uniform("view_model_matrix", camera.get_view_matrix());
        shader->set_uniform("projection_matrix", camera.get_projection_matrix());

        ::glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        for (vtype i : {ORIGINAL, SPLIT, INVALID})
        {
            GLModel &va = m_varrays[i];
            switch (i)
            {
            case ORIGINAL:
                va.set_color({0.0f, 0.0f, 1.0f, 1.0f});
                break;
            case SPLIT:
                va.set_color({1.0f, 0.0f, 0.0f, 1.0f});
                break;
            case INVALID:
                va.set_color({1.0f, 1.0f, 0.0f, 1.0f});
                break;
            }
            va.render();
        }
        ::glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

        shader->stop_using();
    }

    if (curr_shader != nullptr)
        curr_shader->start_using();
}
#endif // PREFLIGHT_TRIANGLE_SELECTOR_DEBUG

void TriangleSelectorGUI::update_paint_contour()
{
    m_paint_contour.reset();

    GLModel::Geometry init_data;
    const std::vector<Vec2i> contour_edges = this->get_seed_fill_contour();
    init_data.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
    init_data.reserve_vertices(2 * contour_edges.size());
    init_data.reserve_indices(2 * contour_edges.size());
    init_data.color = ColorRGBA::WHITE();

    // vertices + indices
    unsigned int vertices_count = 0;
    for (const Vec2i &edge : contour_edges)
    {
        init_data.add_vertex(m_vertices[edge(0)].v);
        init_data.add_vertex(m_vertices[edge(1)].v);
        vertices_count += 2;
        init_data.add_line(vertices_count - 2, vertices_count - 1);
    }

    if (!init_data.is_empty())
        m_paint_contour.init_from(std::move(init_data));
}

void TriangleSelectorGUI::render_paint_contour(const Transform3d &matrix, const Camera &camera)
{
    auto *curr_shader = m_get_current_shader ? m_get_current_shader() : nullptr;
    if (curr_shader != nullptr)
        curr_shader->stop_using();

    auto *contour_shader = m_get_shader ? m_get_shader("mm_contour") : nullptr;
    if (contour_shader != nullptr)
    {
        contour_shader->start_using();

        contour_shader->set_uniform("offset", OpenGLManager::get_gl_info().is_mesa() ? 0.0005 : 0.00001);
        contour_shader->set_uniform("view_model_matrix", camera.get_view_matrix() * matrix);
        contour_shader->set_uniform("projection_matrix", camera.get_projection_matrix());

        m_paint_contour.render();
        contour_shader->stop_using();
    }

    if (curr_shader != nullptr)
        curr_shader->start_using();
}

// The line runs straight between its two ends, but paint goes on the surface. Each step of the
// straight line is laid onto the model by a ray: through the camera for a free line, so it covers what
// is under it on screen, and from a fixed side for a snapped line, so the view angle does not move it.
std::optional<GLGizmoPainterBase::LinePath> GLGizmoPainterBase::build_line_path(const Vec3f &end, size_t end_facet,
                                                                                bool snap_held) const
{
    const ModelObject *mo = m_c->selection_info()->model_object();
    const Selection &selection = m_parent.get_selection();
    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
    const ModelVolume *mv = model_part_by_mesh_idx(mo, m_line_start_mesh_idx);
    const std::vector<const MeshRaycaster *> raycasters = m_c->raycaster()->raycasters();
    if (mv == nullptr || m_line_start_mesh_idx >= int(raycasters.size()))
        return std::nullopt;

    const AABBMesh &aabb_mesh = raycasters[m_line_start_mesh_idx]->get_aabb_mesh();
    const Transform3d trafo = mi->get_transformation().get_matrix() * mv->get_matrix();
    const Transform3d inverse = trafo.inverse();
    const Matrix3d normal_matrix = trafo.linear().inverse().transpose();
    const Camera &camera = m_parent.get_camera();
    const bool perspective = camera.get_type() == Camera::EType::Perspective;

    std::optional<LineSnap> snap;
    if (snap_held)
        snap = find_line_snap(end, end_facet, trafo);
    const Vec3d start_world = trafo * m_line_start_pos.cast<double>();
    const Vec3d end_world = snap ? snap->end : Vec3d(trafo * end.cast<double>());
    const double length = (end_world - start_world).norm();
    const double spacing = std::clamp(0.5 * double(m_cursor_radius), 0.05, 0.5);
    const int steps = std::clamp(int(std::ceil(length / spacing)), 1, 4000);
    // Surface points farther apart than this are not joined without a closer look between them.
    const double reach = 2. * std::max(spacing, length / steps);

    struct Sample
    {
        double t;
        Vec3d world;
        Vec3d normal; // world
        LinePoint point;
        bool behind; // more than a brush radius beyond the straight line
    };

    const auto cast = [&](const double t) -> std::optional<Sample>
    {
        const Vec3d on_line = start_world + (end_world - start_world) * t;
        const Vec3d dir = snap          ? snap->ray_dir
                          : perspective ? Vec3d((on_line - camera.get_position()).normalized())
                                        : Vec3d(camera.get_dir_forward());
        // Start far outside the model, on the side it is looked at from.
        const Vec3d origin = on_line - 10000. * dir;

        std::optional<Sample> best;
        double best_offset = std::numeric_limits<double>::max();
        for (const AABBMesh::hit_result &hit : aabb_mesh.query_ray_hits(inverse * origin, inverse.linear() * dir))
        {
            const Vec3d world = trafo * hit.position();
            if (world.z() < SINKING_Z_THRESHOLD || is_mesh_point_clipped(hit.position(), trafo))
                continue;

            const Vec3d normal = (normal_matrix * hit.normal()).normalized();
            const double offset = (world - on_line).dot(dir);
            if (snap)
            {
                // The surface facing the ray and nearest the line, so a ledge in front of it is passed by.
                if (normal.dot(dir) >= 0. || std::abs(offset) >= best_offset)
                    continue;
                best_offset = std::abs(offset);
            }
            best =
                Sample{t, world, normal, {hit.position().cast<float>(), hit.face()}, offset > double(m_cursor_radius)};
            if (!snap)
                break;
        }
        return best;
    };

    // Joins two samples, halving the step while they are far apart (a surface seen almost edge on).
    // False when they stay apart: the surface has a jump there.
    const auto connect = [&](const auto &self, const Sample &a, const Sample &b, int depth,
                             std::vector<LinePoint> &points) -> bool
    {
        if ((b.world - a.world).norm() <= reach)
        {
            points.push_back(b.point);
            return true;
        }
        if (depth == 6)
            return false;
        const std::optional<Sample> middle = cast(0.5 * (a.t + b.t));
        return middle && self(self, a, *middle, depth + 1, points) && self(self, *middle, b, depth + 1, points);
    };

    LinePath path;
    if (snap)
        path.snap_dir = snap->ray_dir;

    const Vec3d start_normal =
        (normal_matrix * raycasters[m_line_start_mesh_idx]->get_triangle_normal(m_line_start_facet_idx).cast<double>())
            .normalized();
    Sample last{0., start_world, start_normal, {m_line_start_pos, int(m_line_start_facet_idx)}, false};
    Vec3d surface_normal = start_normal; // of the last sample that was not behind the line
    path.runs.push_back({last.point});
    bool open = true;
    for (int i = 1; i <= steps; ++i)
    {
        const std::optional<Sample> sample = cast(double(i) / steps);
        if (!sample)
        {
            path.missed = true;
            open = false;
            continue;
        }

        // Far behind the line and turned more than 60 degrees away from the surface the line was on:
        // the inside of a hole or a slot, which the line crosses without painting.
        const bool inside_gap = sample->behind && sample->normal.dot(surface_normal) < 0.5;
        std::vector<LinePoint> joined;
        if (open && !inside_gap && connect(connect, last, *sample, 0, joined))
            path.runs.back().insert(path.runs.back().end(), joined.begin(), joined.end());
        else if (!sample->behind)
        {
            path.runs.push_back({sample->point});
            open = true;
        }
        else
        {
            path.skipped = true;
            open = false;
            continue;
        }

        last = *sample;
        if (!sample->behind)
            surface_normal = sample->normal;
    }

    return path;
}

void GLGizmoPainterBase::paint_line_path(const LinePath &path)
{
    // Get paint state (enforcer/blocker)
    const TriangleStateType new_state = m_line_button_type == Button::Left ? get_line_left_button_state_type()
                                                                           : get_right_button_state_type();

    const int mesh_idx = m_line_start_mesh_idx;
    const ModelObject *mo = m_c->selection_info()->model_object();
    const Selection &selection = m_parent.get_selection();
    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
    const ModelVolume *mv = model_part_by_mesh_idx(mo, mesh_idx);
    if (mv == nullptr || mesh_idx >= int(m_triangle_selectors.size()))
        return;

    if (path.missed)
        DBG_COUNT_LOAD("PAINT_LINE_NO_SURFACE");
    if (path.skipped)
        DBG_COUNT_LOAD("PAINT_LINE_SKIPPED_GAP");

    const Transform3d trafo_matrix = mi->get_transformation().get_matrix() * mv->get_matrix();
    const Transform3d trafo_matrix_not_translate = mi->get_transformation().get_matrix_no_offset() *
                                                   mv->get_matrix_no_offset();
    const TriangleSelector::ClippingPlane clp = get_clipping_plane_in_volume_coordinates(trafo_matrix);

    // The cursor takes its viewpoint in mesh coordinates. A snapped line is painted from the side it
    // was laid from, so the view angle does not change what the circle brush covers.
    const Vec3f camera_pos = (trafo_matrix.inverse() * m_parent.get_camera().get_position()).cast<float>();
    const Vec3f snap_back =
        path.snap_dir
            ? Vec3f((trafo_matrix.inverse().linear() * *path.snap_dir * -Camera::DefaultDistance).cast<float>())
            : Vec3f(Vec3f::Zero());
    const auto viewpoint = [&](const Vec3f &point) -> Vec3f
    {
        return path.snap_dir ? Vec3f(point + snap_back) : camera_pos;
    };

    // Points within a tenth of the brush radius of a straight piece are painted as that one piece.
    const double tolerance = std::max(0.005, 0.1 * double(m_cursor_radius));
    const auto is_straight = [&](const std::vector<LinePoint> &run, size_t from, size_t to) -> bool
    {
        const Vec3d a = trafo_matrix_not_translate * run[from].pos.cast<double>();
        const Vec3d ab = trafo_matrix_not_translate * run[to].pos.cast<double>() - a;
        const double length_sqr = ab.squaredNorm();
        for (size_t i = from + 1; i < to; ++i)
        {
            const Vec3d ap = trafo_matrix_not_translate * run[i].pos.cast<double>() - a;
            const double t = length_sqr > 0. ? std::clamp(ap.dot(ab) / length_sqr, 0., 1.) : 0.;
            if ((ap - t * ab).norm() > tolerance)
                return false;
        }
        return true;
    };

    for (const std::vector<LinePoint> &run : path.runs)
    {
        size_t from = 0;
        do
        {
            size_t to = std::min(from + 1, run.size() - 1);
            while (to + 1 < run.size() && is_straight(run, from, to + 1))
                ++to;

            const Vec3f &a = run[from].pos;
            const Vec3f &b = run[to].pos;
            std::unique_ptr<TriangleSelector::Cursor> cursor;
            if ((b - a).squaredNorm() < 1e-8f)
                cursor = TriangleSelector::SinglePointCursor::cursor_factory(a, viewpoint(a), m_cursor_radius,
                                                                             m_cursor_type, trafo_matrix, clp);
            else
                cursor = TriangleSelector::DoublePointCursor::cursor_factory(a, b, viewpoint(a), m_cursor_radius,
                                                                             m_cursor_type, trafo_matrix, clp);
            // A patch is flood filled from a seed facet, so each piece is seeded where it starts.
            m_triangle_selectors[mesh_idx]->select_patch(run[from].facet, std::move(cursor), new_state,
                                                         trafo_matrix_not_translate, m_triangle_splitting_enabled,
                                                         m_paint_on_overhangs_only ? m_highlight_by_angle_threshold_deg
                                                                                   : 0.f);
            from = to;
        } while (from + 1 < run.size());
    }

    m_triangle_selectors[mesh_idx]->request_update_render_data();
}

void GLGizmoPainterBase::update_line_preview(const Vec2d &mouse_position)
{
    if (!m_line_start_set)
        return;

    const Camera &camera = m_parent.get_camera();
    const Selection &selection = m_parent.get_selection();
    const ModelObject *mo = m_c->selection_info()->model_object();
    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];

    // Precalculate transformations
    std::vector<Transform3d> trafo_matrices;
    for (const ModelVolume *mv : mo->volumes)
        if (mv->is_model_part())
            trafo_matrices.emplace_back(mi->get_transformation().get_matrix() * mv->get_matrix());

    update_raycast_cache(mouse_position, camera, trafo_matrices);

    if (m_rr.mesh_id != m_line_start_mesh_idx || m_rr.mesh_id == -1)
    {
        m_line_preview.reset();
        m_line_snapped = false;
        return;
    }

    // The preview follows the same surface points the second click paints.
    const std::optional<LinePath> path = build_line_path(m_rr.hit, m_rr.facet, m_line_snap_held);
    m_line_snapped = path && path->snap_dir;

    // Create line geometry
    GLModel::Geometry init_data;
    init_data.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};

    unsigned int vertices_count = 0;
    if (path)
        for (const std::vector<LinePoint> &run : path->runs)
            for (size_t i = 0; i + 1 < run.size(); ++i)
            {
                init_data.add_vertex(run[i].pos);
                init_data.add_vertex(run[i + 1].pos);
                vertices_count += 2;
                init_data.add_line(vertices_count - 2, vertices_count - 1);
            }

    m_line_preview.reset();
    if (!init_data.is_empty())
        m_line_preview.init_from(std::move(init_data));
    m_parent.set_as_dirty();
}

void GLGizmoPainterBase::reset_line_drawing_state()
{
    m_line_start_set = false;
    m_line_preview.reset();
    m_line_button_type = Button::None;
    m_line_snapped = false;
}

std::pair<std::string, std::string> GLGizmoPainterBase::line_snap_hint()
{
#ifdef __APPLE__
    const std::string caption = _u8L("Hold Cmd while drawing") + ": ";
#else
    const std::string caption = _u8L("Hold Ctrl while drawing") + ": ";
#endif
    // TRN: %1% is the step of the angle snapping in degrees, such as 5.
    return {caption, (boost::format(_u8L("Snap to %1%° increments")) % LineSnapStepDegrees).str()};
}

void GLGizmoPainterBase::set_line_snap_held(bool held)
{
    if (m_line_snap_held == held)
        return;
    m_line_snap_held = held;
    if (m_line_start_set)
        update_line_preview(m_parent.get_local_mouse_position());
}

// Snaps the line's direction to a step of LineSnapStepDegrees. This works in world coordinates: a rotated
// instance or volume has a mesh Z that is not the bed's vertical. On a wall the angle is counted from
// vertical in the plane that faces the wall, so moving towards or away from the wall (over a fillet) does
// not count. On a flat top or bottom it is counted from the bed's X axis.
std::optional<GLGizmoPainterBase::LineSnap> GLGizmoPainterBase::find_line_snap(const Vec3f &end, size_t end_facet,
                                                                               const Transform3d &trafo) const
{
    const MeshRaycaster *raycaster = m_c->raycaster()->raycasters()[m_line_start_mesh_idx];
    const Matrix3d normal_matrix = trafo.linear().inverse().transpose();
    const Vec3d start_normal =
        (normal_matrix * raycaster->get_triangle_normal(m_line_start_facet_idx).cast<double>()).normalized();
    const Vec3d end_normal = (normal_matrix * raycaster->get_triangle_normal(end_facet).cast<double>()).normalized();

    // The horizontal direction out of the wall, from whichever end is on the steeper surface. The start
    // wins a near tie, so the plane does not turn as the cursor moves around a round wall.
    Vec3d out(start_normal.x(), start_normal.y(), 0.);
    const Vec3d end_out(end_normal.x(), end_normal.y(), 0.);
    if (end_out.norm() > out.norm() + 0.1)
        out = end_out;
    const bool wall = out.norm() >= 0.1; // Otherwise both ends are within 6 degrees of flat.

    // The axes of the plane the angle is counted in, zero degrees first, and the axis the plane faces.
    const Vec3d facing_axis = wall ? Vec3d(out.normalized()) : Vec3d(Vec3d::UnitZ());
    const Vec3d zero_axis = wall ? Vec3d(Vec3d::UnitZ()) : Vec3d(Vec3d::UnitX());
    const Vec3d quarter_axis = wall ? Vec3d(Vec3d::UnitZ().cross(facing_axis)) : Vec3d(Vec3d::UnitY());

    const Vec3d start_world = trafo * m_line_start_pos.cast<double>();
    const Vec3d delta = trafo * end.cast<double>() - start_world;
    const double along_zero = delta.dot(zero_axis);
    const double along_quarter = delta.dot(quarter_axis);

    // Don't snap if line is too short
    if (std::hypot(along_zero, along_quarter) < 0.001)
        return std::nullopt;

    const double step = LineSnapStepDegrees * PI / 180.;
    const double angle = std::round(std::atan2(along_quarter, along_zero) / step) * step;
    const Vec3d direction = std::cos(angle) * zero_axis + std::sin(angle) * quarter_axis;
    // The cursor projected onto the snapped direction, as far towards the viewer as the cursor's surface.
    const Vec3d end_world = start_world + delta.dot(direction) * direction + delta.dot(facing_axis) * facing_axis;

    // Lay the line onto the surface from midway between the directions the two ends face. On a wall, the
    // part of each that points sideways along the wall is left out.
    const auto towards = [&](const Vec3d &n) -> Vec3d
    {
        return wall ? Vec3d(n - n.dot(quarter_axis) * quarter_axis) : n;
    };
    Vec3d facing = towards(start_normal) + towards(end_normal);
    if (facing.norm() < 0.1)
        facing = facing_axis;

    return LineSnap{end_world, -facing.normalized()};
}

void GLGizmoPainterBase::render_line_preview() const
{
    if (!m_line_preview.is_initialized())
        return;

    GLShaderProgram *shader = m_parent.get_shader("flat");
    if (!shader)
        return;

    const ModelObject *mo = m_c->selection_info()->model_object();
    const Selection &selection = m_parent.get_selection();
    const ModelInstance *mi = mo->instances[selection.get_instance_idx()];
    const ModelVolume *mv = model_part_by_mesh_idx(mo, m_line_start_mesh_idx);
    if (mv == nullptr)
        return;

    const Transform3d trafo_matrix = mi->get_transformation().get_matrix() * mv->get_matrix();

    GLboolean depth_test_enabled = GL_FALSE;
    glsafe(::glGetBooleanv(GL_DEPTH_TEST, &depth_test_enabled));
    glsafe(::glDisable(GL_DEPTH_TEST));

    shader->start_using();
    shader->set_uniform("view_model_matrix", m_parent.get_camera().get_view_matrix() * trafo_matrix);
    shader->set_uniform("projection_matrix", m_parent.get_camera().get_projection_matrix());

    // Use paint color for preview based on which button started the line
    ColorRGBA color;
    if (m_line_button_type == Button::Left)
    {
        color = get_line_preview_left_color();
    }
    else if (m_line_button_type == Button::Right)
    {
        color = ColorRGBA(1.0f, 0.2f, 0.2f, 1.0f); // Bright red for blocker
    }
    else
    {
        // Fallback - shouldn't happen if line drawing is properly initialized
        color = ColorRGBA(0.8f, 0.8f, 0.2f, 1.0f); // Bright yellow to make it obvious
    }

    // Make line more opaque and thicker when snap is active
    const float scale = m_imgui->get_style_scaling();
    if (m_line_snapped)
    {
        color.a(1.0f);                       // Fully opaque when snapped
        glsafe(::glLineWidth(6.0f * scale)); // DPI-scaled extra thick line when snapped
    }
    else
    {
        color.a(0.9f);                       // More opaque for better visibility
        glsafe(::glLineWidth(5.0f * scale)); // DPI-scaled thicker line for prominence
    }

    shader->set_uniform("uniform_color", color);

    m_line_preview.set_color(color);

    m_line_preview.render();
    glsafe(::glLineWidth(1.0f * scale));

    shader->stop_using();

    if (depth_test_enabled)
    {
        glsafe(::glEnable(GL_DEPTH_TEST));
    }
}

} // namespace DSKY
