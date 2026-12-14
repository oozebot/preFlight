///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2019 - 2023 Pavel Mikuš @Godrak, Lukáš Matěna @lukasmatena, Enrico Turri @enricoturri1966, Vojtěch Bubník @bubnikv, Lukáš Hejl @hejllukas, Filip Sykala @Jony01
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "GLGizmoBase.hpp"

#include "DSKY/GUI/GLModel.hpp"

#include "luminary/core/ObjectID.hpp"
#include "luminary/mesh/paint/TriangleSelector.hpp"
#include "luminary/model/scene/Model.hpp"

#include <cereal/types/vector.hpp>
#include <glad/gl.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <wx/string.h>

namespace DSKY
{
using namespace Luminary;

enum class GizmoEventType : unsigned char;
class ClippingPlane;
struct Camera;
class Selection;

enum class PainterGizmoType
{
    FDM_SUPPORTS,
    SEAM,
    MM_SEGMENTATION,
    FUZZY_SKIN,
    COUNTERBORE_BRIDGE,
    COLOR_MIXING
};

class TriangleSelectorGUI : public TriangleSelector
{
public:
    explicit TriangleSelectorGUI(const TriangleMesh &mesh) : TriangleSelector(mesh) {}
    virtual ~TriangleSelectorGUI() = default;

    using ShaderGetterFn = std::function<GLShaderProgram *(const std::string &)>;
    using CurrentShaderGetterFn = std::function<GLShaderProgram *()>;
    void set_shader_getters(ShaderGetterFn get_shader, CurrentShaderGetterFn get_current_shader)
    {
        m_get_shader = std::move(get_shader);
        m_get_current_shader = std::move(get_current_shader);
    }

    virtual void render(ImGuiWrapper *imgui, const Transform3d &matrix, const Camera &camera);
    void render(const Transform3d &matrix, const Camera &camera) { this->render(nullptr, matrix, camera); }

    void request_update_render_data() { m_update_render_data = true; }

    // Draws one paint state in a color other than its default, for this selector only.
    void set_state_color(TriangleStateType state, const ColorRGBA &color)
    {
        if (size_t(state) < m_state_color_overrides.size())
            m_state_color_overrides[size_t(state)] = color;
    }

#ifdef PREFLIGHT_TRIANGLE_SELECTOR_DEBUG
    void render_debug(ImGuiWrapper *imgui);
    bool m_show_triangles{false};
    bool m_show_invalid{false};
#endif // PREFLIGHT_TRIANGLE_SELECTOR_DEBUG

protected:
    bool m_update_render_data = false;
    ShaderGetterFn m_get_shader;
    CurrentShaderGetterFn m_get_current_shader;

    static ColorRGBA get_seed_fill_color(const ColorRGBA &base_color);

private:
    void update_render_data();

    GLModel m_iva_enforcers;
    GLModel m_iva_blockers;
    GLModel m_iva_organic_enforcers;       // Green
    GLModel m_iva_grid_enforcers;          // Orange
    std::array<GLModel, 5> m_iva_extended; // States 5-9 (counterbore bridge_layers encoding)
    // Seed fill preview: one buffer per state index (0-9)
    std::array<GLModel, 10> m_iva_seed_fills;
    // Per state index (0-9), a color replacing the default one.
    std::array<std::optional<ColorRGBA>, 10> m_state_color_overrides;
#ifdef PREFLIGHT_TRIANGLE_SELECTOR_DEBUG
    std::array<GLModel, 3> m_varrays;
#endif // PREFLIGHT_TRIANGLE_SELECTOR_DEBUG

protected:
    GLModel m_paint_contour;

    void update_paint_contour();
    void render_paint_contour(const Transform3d &matrix, const Camera &camera);
};

// Following class is a base class for a gizmo with ability to paint on mesh
// using circular blush (such as FDM supports gizmo and seam painting gizmo).
// The purpose is not to duplicate code related to mesh painting.
class GLGizmoPainterBase : public GLGizmoBase
{
private:
    void on_render() override {}

protected:
    ObjectID m_old_mo_id;
    size_t m_old_volumes_size = 0;

private:
public:
    GLGizmoPainterBase(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id);
    ~GLGizmoPainterBase() override;
    void data_changed(bool is_serializing) override;
    virtual bool gizmo_event(GizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down,
                             bool control_down);

    // Following function renders the triangles and cursor. Having this separated
    // from usual on_render method allows to render them before transparent
    // objects, so they can be seen inside them. The usual on_render is called
    // after all volumes (including transparent ones) are rendered.
    virtual void render_painter_gizmo() = 0;

    virtual float get_cursor_radius_min() const { return CursorRadiusMin; }
    virtual float get_cursor_radius_max() const { return CursorRadiusMax; }
    virtual float get_cursor_radius_step() const { return CursorRadiusStep; }

    /// <summary>
    /// Implement when want to process mouse events in gizmo
    /// Click, Right click, move, drag, ...
    /// </summary>
    /// <param name="mouse_event">Keep information about mouse click</param>
    /// <returns>Return True when use the information and don't want to
    /// propagate it otherwise False.</returns>
    bool on_mouse(const MouseInput &mouse) override;

    // Ctrl pressed or let go while a line is being drawn.
    void set_line_snap_held(bool held);

protected:
    virtual void render_triangles(const Selection &selection) const;

    void render_cursor();
    void render_cursor_circle();
    void render_cursor_sphere(const Transform3d &trafo) const;
    void render_cursor_height_range(const Transform3d &trafo) const;

    virtual void update_model_object() const = 0;
    virtual void update_from_model_object() = 0;

    virtual ColorRGBA get_cursor_sphere_left_button_color() const { return {0.0f, 0.0f, 1.0f, 0.25f}; }
    virtual ColorRGBA get_cursor_sphere_right_button_color() const { return {1.0f, 0.0f, 0.0f, 0.25f}; }

    virtual TriangleStateType get_left_button_state_type() const { return TriangleStateType::ENFORCER; }
    virtual TriangleStateType get_right_button_state_type() const { return TriangleStateType::BLOCKER; }
    // The state a line drawn with the left button paints, and its preview color.
    virtual TriangleStateType get_line_left_button_state_type() const { return get_left_button_state_type(); }
    virtual ColorRGBA get_line_preview_left_color() const { return {0.2f, 0.2f, 1.0f, 1.0f}; }
    // The panel's hint row about angle snapping on a drawn line: its caption and its text.
    static std::pair<std::string, std::string> line_snap_hint();

    float m_cursor_radius = 1.0f;
    static constexpr float CursorRadiusMin = 0.05f; // cannot be zero
    static constexpr float CursorRadiusMax = 3.0f;
    static constexpr float CursorRadiusStep = 0.05f;

    // For each model-part volume, store status and division of the triangles.
    std::vector<std::unique_ptr<TriangleSelectorGUI>> m_triangle_selectors;

    TriangleSelector::CursorType m_cursor_type = TriangleSelector::CursorType::SPHERE;

    enum class ToolType
    {
        BRUSH,
        BUCKET_FILL,
        SMART_FILL,
        HEIGHT_RANGE
    };

    struct ProjectedMousePosition
    {
        Vec3f mesh_hit;
        int mesh_idx;
        size_t facet_idx;
    };

    bool m_triangle_splitting_enabled = true;
    ToolType m_tool_type = ToolType::BRUSH;
    float m_smart_fill_angle = 30.f;
    float m_bucket_fill_angle = 90.f;
    float m_height_range_z_range = 1.00f;

    bool m_paint_on_overhangs_only = false;
    float m_highlight_by_angle_threshold_deg = 0.f;

    GLModel m_circle;
    Vec2d m_old_center{Vec2d::Zero()};
    float m_old_cursor_radius{0.0f};

    static constexpr float SmartFillAngleMin = 0.0f;
    static constexpr float SmartFillAngleMax = 90.f;
    static constexpr float SmartFillAngleStep = 1.f;

    static constexpr float HeightRangeZRangeMin = 0.1f;
    static constexpr float HeightRangeZRangeMax = 10.f;
    static constexpr float HeightRangeZRangeStep = 0.1f;

    static constexpr float SmartFillGapArea = 0.02f;
    static constexpr float BucketFillGapArea = 0.02f;

    // It stores the value of the previous mesh_id to which the seed fill was applied.
    // It is used to detect when the mouse has moved from one volume to another one.
    int m_seed_fill_last_mesh_id = -1;

    enum class Button
    {
        None,
        Left,
        Right
    };

    struct ClippingPlaneDataWrapper
    {
        std::array<float, 4> clp_dataf;
        std::array<float, 2> z_range;
    };

    ClippingPlaneDataWrapper get_clipping_plane_data() const;

    TriangleSelector::ClippingPlane get_clipping_plane_in_volume_coordinates(const Transform3d &trafo) const;

    // Raycast helpers accessible to subclasses that need hit information (e.g. eyedropper).
    // Cache holds the result of the most recent query; reused during cursor rendering and
    // painting to avoid repeat raycasts on the same pixel.
    struct RaycastResult
    {
        Vec2d mouse_position;
        int mesh_id;
        Vec3f hit;
        size_t facet;
    };
    mutable RaycastResult m_rr = {Vec2d::Zero(), -1, Vec3f::Zero(), 0};

    void update_raycast_cache(const Vec2d &mouse_position, const Camera &camera,
                              const std::vector<Transform3d> &trafo_matrices) const;

private:
    std::vector<std::vector<ProjectedMousePosition>> get_projected_mouse_positions(
        const Vec2d &mouse_position, double resolution, const std::vector<Transform3d> &trafo_matrices) const;

    bool is_mesh_point_clipped(const Vec3d &point, const Transform3d &trafo) const;

    static std::shared_ptr<GLModel> s_sphere;

    bool m_schedule_update = false;
    Vec2d m_last_mouse_click = Vec2d::Zero();

    Button m_button_down = Button::None;
    EState m_old_state = Off; // to be able to see that the gizmo has just been closed (see on_set_state)

    // Line drawing state
    bool m_line_start_set = false;            // True when first click is done
    Vec3f m_line_start_pos;                   // Start point in mesh coordinates
    int m_line_start_mesh_idx = -1;           // Which mesh the line started on
    size_t m_line_start_facet_idx = 0;        // Which facet the line started on
    Button m_line_button_type = Button::None; // Which button started the line

    // Line preview visualization
    mutable GLModel m_line_preview;

    // Angle snapping, while Ctrl is held.
    static constexpr double LineSnapStepDegrees = 5.;
    bool m_line_snap_held = false; // Ctrl is down, as of the last mouse move or key event
    bool m_line_snapped = false;   // The preview shows a snapped line

    struct LineSnap
    {
        Vec3d end;     // World point the line runs to.
        Vec3d ray_dir; // World direction in which the line is laid onto the surface.
    };

    // A point of a drawn line on the surface, in mesh coordinates.
    struct LinePoint
    {
        Vec3f pos;
        int facet;
    };

    // What a drawn line paints: runs of neighboring surface points, with a new run after each gap.
    struct LinePath
    {
        std::vector<std::vector<LinePoint>> runs;
        std::optional<Vec3d> snap_dir; // LineSnap::ray_dir when the line snapped.
        bool missed = false;           // Part of the line had no surface under it.
        bool skipped = false;          // Part of the line had only the inside of a hole or slot under it.
    };

    // Helper methods
    void update_line_preview(const Vec2d &mouse_position);
    void render_line_preview() const;
    void reset_line_drawing_state();
    // end and end_facet are the cursor's hit on the mesh the line started on.
    std::optional<LineSnap> find_line_snap(const Vec3f &end, size_t end_facet, const Transform3d &trafo) const;
    std::optional<LinePath> build_line_path(const Vec3f &end, size_t end_facet, bool snap_held) const;
    void paint_line_path(const LinePath &path);

protected:
    void on_set_state() override;
    virtual void on_opening() = 0;
    virtual void on_shutdown() = 0;
    virtual PainterGizmoType get_painter_type() const = 0;

    bool on_is_activable() const override;
    bool on_is_selectable() const override;
    void on_load(cereal::BinaryInputArchive &ar) override;
    void on_save(cereal::BinaryOutputArchive &ar) const override {}
    CommonGizmosDataID on_get_requirements() const override;
    bool wants_enter_leave_snapshots() const override { return true; }

    virtual wxString handle_snapshot_action_name(bool control_down, Button button_down) const = 0;
};

} // namespace DSKY
