///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2019 - 2023 Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "GLGizmoPainterBase.hpp"

#include "DSKY/GUI/I18N.hpp"

namespace DSKY
{
using namespace Luminary;

class GLGizmoSeam : public GLGizmoPainterBase
{
public:
    GLGizmoSeam(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id)
        : GLGizmoPainterBase(parent, icon_filename, sprite_id)
    {
    }

    void render_painter_gizmo() override;

protected:
    void on_render_input_window(float x, float y, float bottom_limit) override;
    std::string on_get_name() const override;
    PainterGizmoType get_painter_type() const override;

    wxString handle_snapshot_action_name(bool control_down, Button button_down) const override;

    // The brush paints a straightened seam when Straighten is ticked, a freehand one otherwise; a
    // line is always straightened.
    TriangleStateType get_left_button_state_type() const override
    {
        return m_straighten ? TriangleStateType::ENFORCER : TriangleStateType::SEAM_FREEHAND;
    }
    TriangleStateType get_line_left_button_state_type() const override { return TriangleStateType::ENFORCER; }
    ColorRGBA get_cursor_sphere_left_button_color() const override;
    ColorRGBA get_line_preview_left_color() const override;

    std::string get_gizmo_entering_text() const override { return _u8L("Entering Seam painting"); }
    std::string get_gizmo_leaving_text() const override { return _u8L("Leaving Seam painting"); }
    std::string get_action_snapshot_name() const override { return _u8L("Paint-on seam editing"); }

private:
    bool on_init() override;

    void update_model_object() const override;
    void update_from_model_object() override;

    mutable int m_popup_render_count = 0;
    mutable float m_popup_width = 0.0f;
    mutable float m_popup_height = 0.0f;

    void on_opening() override
    {
        m_popup_render_count = 0;
        m_popup_width = 0.0f;
        m_popup_height = 0.0f;
    }
    void on_shutdown() override;

    // Brush paints straightened seam paint (fitted to straight segments across the layers) instead
    // of freehand paint.
    bool m_straighten = false;

    // This map holds all translated description texts, so they can be easily referenced during layout calculations
    // etc. When language changes, GUI is recreated and this class constructed again, so the change takes effect.
    std::map<std::string, std::string> m_desc;
};

} // namespace DSKY
