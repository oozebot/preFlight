///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2019 - 2023 Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, David Kocík @kocikdav, Filip Sykala @Jony01, Vojtěch Bubník @bubnikv, Lukáš Hejl @hejllukas
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "luminary/core/Prelude.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "GLGizmosManager.hpp"
#include "DSKY/GUI/InputEvents_wx.hpp"
#include "DSKY/GUI/ThemePalette.hpp"
#include "DSKY/GUI/GLCanvas3D.hpp"
#include "DSKY/GUI/3DScene.hpp"
#include "DSKY/GUI/Camera.hpp"
#include "DSKY/GUI/GUI_App.hpp"
#include "DSKY/GUI/GUI_ObjectManipulation.hpp"
#include "DSKY/GUI/GUI_ObjectList.hpp"
#include "DSKY/GUI/Plater.hpp"
#include "DSKY/Utils/UndoRedo.hpp"
#include "DSKY/GUI/NotificationManager.hpp"

#include "DSKY/GUI/Gizmos/GLGizmoMove.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoScale.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoRotate.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoFlatten.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoFdmSupports.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoFuzzySkin.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoCut.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoSeam.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoSimplify.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoEmboss.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoBrimEars.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoSVG.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoMeasure.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoAlign.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoRelief.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoCounterboreBridge.hpp"
#include "DSKY/GUI/Gizmos/GLGizmoColorMixing.hpp"

#include "luminary/core/format.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"

#include <wx/glcanvas.h>

namespace DSKY
{
using namespace Luminary;

const float GLGizmosManager::Default_Icons_Size = 52; // 64;

GLGizmosManager::GLGizmosManager(GLCanvas3D &parent)
    : m_parent(parent)
    , m_enabled(false)
    , m_icons_texture_dirty(true)
    , m_current(Undefined)
    , m_hover(Undefined)
    , m_tooltip("")
    , m_serializing(false)
{
}

std::vector<size_t> GLGizmosManager::get_selectable_idxs() const
{
    std::vector<size_t> out;
    out.reserve(m_gizmos.size());
    for (size_t i = 0; i < m_gizmos.size(); ++i)
        if (m_gizmos[i]->is_selectable())
            out.push_back(i);
    return out;
}

GLGizmosManager::EType GLGizmosManager::get_gizmo_from_mouse(const Vec2d &mouse_pos) const
{
    if (!m_enabled)
        return Undefined;

    float cnv_h = (float) m_parent.get_canvas_size().get_height();
    float height = get_scaled_total_height();
    float icons_size = m_layout.scaled_icons_size();
    float border = m_layout.scaled_border();
    float stride_y = m_layout.scaled_stride_y();
    float gap_x = m_layout.scaled_gap_x();
    float top_y = 0.5f * (cnv_h - height) + border;

    // is mouse horizontally in the area?
    float cnv_w = (float) m_parent.get_canvas_size().get_width();
    const bool legacy = wxGetApp().legacy_prepare_layout();
    float left_edge = legacy ? border : cnv_w - (border + gap_x + icons_size);
    float right_edge = legacy ? border + gap_x + icons_size : cnv_w - border;
    if (left_edge <= (float) mouse_pos(0) && (float) mouse_pos(0) <= right_edge)
    {
        // which icon is it on?
        size_t from_top = (size_t) ((float) mouse_pos(1) - top_y) / stride_y;
        // is it really on the icon or already past the border?
        if ((float) mouse_pos(1) <= top_y + from_top * stride_y + icons_size)
        {
            std::vector<size_t> selectable = get_selectable_idxs();
            if (from_top < selectable.size())
                return static_cast<EType>(selectable[from_top]);
        }
    }
    return Undefined;
}

bool GLGizmosManager::init()
{
    m_background_texture.metadata.filename = "toolbar_background.png";
    m_background_texture.metadata.left = 16;
    m_background_texture.metadata.top = 16;
    m_background_texture.metadata.right = 16;
    m_background_texture.metadata.bottom = 16;

    if (!m_background_texture.metadata.filename.empty())
    {
        if (!m_background_texture.texture.load_from_file(resources_dir() + "/icons/" +
                                                             m_background_texture.metadata.filename,
                                                         false, GLTexture::SingleThreaded, false))
            return false;
    }

    // Order of gizmos in the vector must match order in EType!
    m_gizmos.emplace_back(new GLGizmoMove3D(m_parent, "move.svg", 0));
    m_gizmos.emplace_back(new GLGizmoScale3D(m_parent, "scale.svg", 1));
    m_gizmos.emplace_back(new GLGizmoRotate3D(m_parent, "rotate.svg", 2));
    m_gizmos.emplace_back(new GLGizmoFlatten(m_parent, "place.svg", 3));
    m_gizmos.emplace_back(new GLGizmoCut3D(m_parent, "cut.svg", 4));
    m_gizmos.emplace_back(new GLGizmoFdmSupports(m_parent, "fdm_supports.svg", 5));
    m_gizmos.emplace_back(new GLGizmoSeam(m_parent, "seam.svg", 6));
    m_gizmos.emplace_back(new GLGizmoFuzzySkin(m_parent, "fuzzy_skin_painting.svg", 7));
    m_gizmos.emplace_back(new GLGizmoCounterboreBridge(m_parent, "counterbore.svg", 8));
    m_gizmos.emplace_back(new GLGizmoAlign(m_parent, "align.svg", 9));
    m_gizmos.emplace_back(new GLGizmoColorMixing(m_parent, "mmu_segmentation.svg", 10));
    m_gizmos.emplace_back(new GLGizmoMeasure(m_parent, "measure.svg", 11));
    m_gizmos.emplace_back(new GLGizmoEmboss(m_parent));
    m_gizmos.emplace_back(new GLGizmoSVG(m_parent));
    m_gizmos.emplace_back(new GLGizmoSimplify(m_parent));
    m_gizmos.emplace_back(new GLGizmoBrimEars(m_parent, "brim_ears.svg", 12));
    m_gizmos.emplace_back(new GLGizmoRelief(m_parent));

    m_common_gizmos_data.reset(new CommonGizmosDataPool(&m_parent));

    for (auto &gizmo : m_gizmos)
    {
        if (!gizmo->init())
        {
            m_gizmos.clear();
            return false;
        }
        gizmo->set_common_data_pool(m_common_gizmos_data.get());
    }

    m_current = Undefined;
    m_hover = Undefined;
    m_highlight = std::pair<EType, bool>(Undefined, false);

    return true;
}

bool GLGizmosManager::init_arrow(const std::string &filename)
{
    if (m_arrow_texture.get_id() != 0)
        return true;

    const std::string path = resources_dir() + "/icons/";
    return (!filename.empty()) ? m_arrow_texture.load_from_svg_file(path + filename, false, false, false, 512) : false;
}

void GLGizmosManager::set_overlay_icon_size(float size)
{
    if (m_layout.icons_size != size)
    {
        m_layout.icons_size = size;
        m_icons_texture_dirty = true;
    }
}

void GLGizmosManager::set_overlay_scale(float scale)
{
    if (m_layout.scale != scale)
    {
        m_layout.scale = scale;
        m_icons_texture_dirty = true;
    }
}

void GLGizmosManager::refresh_on_off_state()
{
    if (m_serializing || m_current == Undefined || m_gizmos.empty())
        return;

    // FS: Why update data after Undefined gizmo activation?
    if (!m_gizmos[m_current]->is_activable() && activate_gizmo(Undefined))
        update_data();
}

void GLGizmosManager::reset_all_states()
{
    if (!m_enabled || m_serializing)
        return;

    const EType current = get_current_type();
    if (current != Undefined)
    {
        // Don't close Relief gizmo on deselect - it works without selection
        if (current == Relief)
            return;

        // close any open gizmo
        open_gizmo(current);
    }

    activate_gizmo(Undefined);
    m_hover = Undefined;
}

bool GLGizmosManager::open_gizmo(EType type)
{
    int idx = static_cast<int>(type);

    // re-open same type cause closing
    if (m_current == type)
        type = Undefined;

    if (m_gizmos[idx]->is_activable() && activate_gizmo(type))
    {
        // remove update data into gizmo itself
        update_data();
        return true;
    }
    return false;
}

bool GLGizmosManager::check_gizmos_closed_except(EType type) const
{
    if (get_current_type() != type && get_current_type() != Undefined)
    {
        m_parent.get_notification_manager()->push_notification(
            NotificationType::CustomSupportsAndSeamRemovedAfterRepair,
            NotificationManager::NotificationLevel::PrintInfoNotificationLevel,
            _u8L("ERROR: Please close all manipulators available from "
                 "the left toolbar first"));
        return false;
    }
    return true;
}

void GLGizmosManager::set_hover_id(int id)
{
    if (!m_enabled || m_current == Undefined)
        return;

    m_gizmos[m_current]->set_hover_id(id);
}

void GLGizmosManager::update_data()
{
    if (!m_enabled)
        return;
    if (m_common_gizmos_data)
        m_common_gizmos_data->update(get_current() ? get_current()->get_requirements() : CommonGizmosDataID(0));
    if (m_current != Undefined)
        m_gizmos[m_current]->data_changed(m_serializing);
}

bool GLGizmosManager::is_running() const
{
    if (!m_enabled)
        return false;

    //GLGizmoBase* curr = get_current();
    //return (curr != nullptr) ? (curr->get_state() == GLGizmoBase::On) : false;
    return m_current != Undefined;
}

bool GLGizmosManager::handle_shortcut(int key)
{
    if (!m_enabled)
        return false;

    auto is_key = [pressed_key = key](int gizmo_key)
    {
        return (gizmo_key == pressed_key - 64) || (gizmo_key == pressed_key - 96);
    };
    // allowe open shortcut even when selection is empty
    if (GLGizmoBase *gizmo_emboss = m_gizmos[Emboss].get(); is_key(gizmo_emboss->get_shortcut_key()))
    {
        dynamic_cast<GLGizmoEmboss *>(gizmo_emboss)->on_shortcut_key();
        return true;
    }

    if (m_parent.get_selection().is_empty())
        return false;

    auto is_gizmo = [is_key](const std::unique_ptr<GLGizmoBase> &gizmo)
    {
        return gizmo->is_activable() && is_key(gizmo->get_shortcut_key());
    };
    auto it = std::find_if(m_gizmos.begin(), m_gizmos.end(), is_gizmo);

    if (it == m_gizmos.end())
        return false;

    EType gizmo_type = EType(it - m_gizmos.begin());
    return open_gizmo(gizmo_type);
}

bool GLGizmosManager::is_dragging() const
{
    if (!m_enabled || m_current == Undefined)
        return false;

    return m_gizmos[m_current]->is_dragging();
}

// Returns true if the gizmo used the event to do something, false otherwise.
bool GLGizmosManager::gizmo_event(GizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down,
                                  bool control_down)
{
    if (!m_enabled || m_gizmos.empty())
        return false;

    if (m_current == FdmSupports)
        return dynamic_cast<GLGizmoFdmSupports *>(m_gizmos[FdmSupports].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == Seam)
        return dynamic_cast<GLGizmoSeam *>(m_gizmos[Seam].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == Measure)
        return dynamic_cast<GLGizmoMeasure *>(m_gizmos[Measure].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == Cut)
        return dynamic_cast<GLGizmoCut3D *>(m_gizmos[Cut].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == FuzzySkin)
        return dynamic_cast<GLGizmoFuzzySkin *>(m_gizmos[FuzzySkin].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == BrimEars)
        return dynamic_cast<GLGizmoBrimEars *>(m_gizmos[BrimEars].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else if (m_current == ColorMixing)
        return dynamic_cast<GLGizmoColorMixing *>(m_gizmos[ColorMixing].get())
            ->gizmo_event(action, mouse_position, shift_down, alt_down, control_down);
    else
        return false;
}

ClippingPlane GLGizmosManager::get_clipping_plane() const
{
    if (!m_common_gizmos_data || !m_common_gizmos_data->object_clipper() ||
        m_common_gizmos_data->object_clipper()->get_position() == 0.)
        return ClippingPlane::ClipsNothing();
    else
    {
        const ClippingPlane &clp = *m_common_gizmos_data->object_clipper()->get_clipping_plane();
        return ClippingPlane(-clp.get_normal(), clp.get_data()[3]);
    }
}

bool GLGizmosManager::wants_reslice_supports_on_undo() const
{
    return false;
}

void GLGizmosManager::render_current_gizmo() const
{
    if (!m_enabled || m_current == Undefined)
        return;

    m_gizmos[m_current]->render();
}

void GLGizmosManager::render_painter_gizmo()
{
    // This function shall only be called when current gizmo is
    // derived from GLGizmoPainterBase.

    if (!m_enabled || m_current == Undefined)
        return;

    auto *gizmo = dynamic_cast<GLGizmoPainterBase *>(get_current());
    assert(gizmo); // check the precondition
    gizmo->render_painter_gizmo();
}

void GLGizmosManager::render_always_visible_overlays() const
{
    if (!m_enabled)
        return;

    // Iterate through all gizmos and call render_when_inactive for non-current gizmos
    for (size_t i = 0; i < m_gizmos.size(); ++i)
    {
        if (i != m_current && m_gizmos[i] != nullptr)
        {
            m_gizmos[i]->render_when_inactive();
        }
    }
}

void GLGizmosManager::render_overlay()
{
    if (!m_enabled)
        return;

    if (m_icons_texture_dirty)
        generate_icons_texture();

    do_render_overlay();
}

std::string GLGizmosManager::get_tooltip() const
{
    if (!m_tooltip.empty())
        return m_tooltip;

    const GLGizmoBase *curr = get_current();
    return (curr != nullptr) ? curr->get_tooltip() : "";
}

bool GLGizmosManager::on_mouse_wheel(const MouseInput &mouse)
{
    bool processed = false;

    if (m_current == FdmSupports || m_current == Seam || m_current == ColorMixing || m_current == FuzzySkin ||
        m_current == BrimEars || m_current == CounterboreBridge)
    {
        float rot = (mouse.wheel_delta != 0) ? (float) mouse.wheel_rotation / (float) mouse.wheel_delta : 0.f;
        if (gizmo_event((rot > 0.f ? GizmoEventType::MouseWheelUp : GizmoEventType::MouseWheelDown), Vec2d::Zero(),
                        mouse.shift, mouse.alt, mouse.ctrl))
            processed = true;
    }

    return processed;
}

bool GLGizmosManager::gizmos_toolbar_on_mouse(const MouseInput &mouse)
{
    assert(m_enabled);
    struct MouseCapture
    {
        bool left = false;
        bool middle = false;
        bool right = false;
        bool exist_tooltip = false;
        MouseCapture() = default;
        bool any() const { return left || middle || right; }
        void reset()
        {
            left = false;
            middle = false;
            right = false;
        }
    };
    static MouseCapture mc;

    Vec2d mouse_pos(mouse.x, mouse.y);
    EType gizmo = get_gizmo_from_mouse(mouse_pos);
    bool selected_gizmo = gizmo != Undefined;

    if (mouse.type == MouseEventType::Motion && !mouse.dragging)
    {
        assert(!mc.any());
        if (selected_gizmo)
        {
            mc.exist_tooltip = true;
            update_hover_state(gizmo);
            return false;
        }
        else if (mc.exist_tooltip)
        {
            mc.exist_tooltip = false;
            update_hover_state(Undefined);
            return false;
        }
        return false;
    }

    if (selected_gizmo)
    {
        if (mouse.type == MouseEventType::LeftDown || mouse.type == MouseEventType::LeftDClick)
        {
            mc.left = true;
            open_gizmo(gizmo);
            return true;
        }
        else if (mouse.type == MouseEventType::RightDown)
        {
            mc.right = true;
            return true;
        }
        else if (mouse.type == MouseEventType::MiddleDown)
        {
            mc.middle = true;
            return true;
        }
    }

    if (mc.any())
    {
        if (mouse.dragging)
        {
            if (!selected_gizmo && mc.exist_tooltip)
            {
                mc.exist_tooltip = false;
                update_hover_state(Undefined);
            }
            return true;
        }
        else if (mc.left && mouse.type == MouseEventType::LeftUp)
        {
            mc.left = false;
            return true;
        }
        else if (mc.right && mouse.type == MouseEventType::RightUp)
        {
            mc.right = false;
            return true;
        }
        else if (mc.middle && mouse.type == MouseEventType::MiddleUp)
        {
            mc.middle = false;
            return true;
        }
        if (mouse.type == MouseEventType::Leave)
            mc.reset();
    }
    return false;
}

bool GLGizmosManager::on_mouse(const MouseInput &mouse)
{
    if (!m_enabled)
        return false;

    if (gizmos_toolbar_on_mouse(mouse))
        return true;

    if (m_current != Undefined && m_gizmos[m_current]->on_mouse(mouse))
        return true;

    return false;
}

bool GLGizmosManager::on_char(const KeyInput &key)
{
    int keyCode = key.key_code;
    bool processed = false;

    if (key.ctrl)
    {
        switch (keyCode)
        {
#ifdef __APPLE__
        case 'a':
        case 'A':
#else
        case WXK_CONTROL_A:
#endif
        {
            if ((m_current == Cut) && gizmo_event(GizmoEventType::SelectAll))
                processed = true;
            break;
        }
        }
    }
    else if (!key.shift && !key.ctrl && !key.alt && !key.meta)
    {
        switch (keyCode)
        {
        case WXK_ESCAPE:
        {
            if (m_current != Undefined)
            {
                if ((m_current == Measure || m_current == Seam) && gizmo_event(GizmoEventType::Escape))
                {
                }
                else
                    reset_all_states();
                processed = true;
            }
            break;
        }
        case WXK_RETURN:
            break;
        case 'r':
        case 'R':
        {
            if ((m_current == FdmSupports || m_current == Seam || m_current == ColorMixing || m_current == FuzzySkin) &&
                gizmo_event(GizmoEventType::ResetClippingPlane))
                processed = true;
            break;
        }
        case WXK_BACK:
        case WXK_DELETE:
        {
            if ((m_current == Cut || m_current == Measure || m_current == BrimEars) &&
                gizmo_event(GizmoEventType::Delete))
                processed = true;
            break;
        }
        case 'A':
        case 'a':
            break;
        case 'M':
        case 'm':
            break;
        case 'F':
        case 'f':
        {
            if (m_current == Scale)
            {
                if (!is_dragging())
                    m_parent.event_poster()->postEvent(CanvasEventType::ScaleSelectionToFitPrintVolume);
                processed = true;
            }
            break;
        }
        }
    }

    if (!processed && !key.shift && !key.ctrl && !key.alt && !key.meta)
    {
        if (handle_shortcut(keyCode))
            processed = true;
    }

    if (processed)
        m_parent.set_as_dirty();

    return processed;
}

bool GLGizmosManager::process_delete_key()
{
    // Mirrors the Delete handling in on_char(): the gizmos that use the Delete key to manage their
    // own selection must get the key instead of the object being deleted. The object list and the
    // Edit menu's Delete item reach object deletion without going through the canvas, so they call
    // this first to give the active gizmo a chance to consume the key.
    if (m_current == Cut || m_current == Measure || m_current == BrimEars)
    {
        if (gizmo_event(GizmoEventType::Delete))
        {
            m_parent.set_as_dirty();
            return true;
        }
    }
    return false;
}

bool GLGizmosManager::on_key(const KeyInput &key)
{
    const int keyCode = key.key_code;
    bool processed = false;

    // A painting tool's line snaps while Ctrl is held. The key itself updates the preview, so the mouse
    // need not move; the canvas still handles the key as usual.
    if (keyCode == WXK_CONTROL && key.type != KeyEventType::Char)
        if (auto *painter = dynamic_cast<GLGizmoPainterBase *>(get_current()))
            painter->set_line_snap_held(key.type == KeyEventType::KeyDown);

    if (key.type == KeyEventType::KeyUp)
    {
        if (m_current == Cut)
        {
            GLGizmoBase *gizmo = get_current();
            const bool is_editing = gizmo->is_in_editing_mode();
            const bool is_rectangle_dragging = gizmo->is_selection_rectangle_dragging();

            if (keyCode == WXK_SHIFT)
            {
                if (gizmo_event(GizmoEventType::ShiftUp) || (is_editing && is_rectangle_dragging))
                    processed = true;
            }
            else if (keyCode == WXK_ALT)
            {
                if (gizmo_event(GizmoEventType::AltUp) || (is_editing && is_rectangle_dragging))
                    processed = true;
            }
        }
        else if (m_current == Measure)
        {
            if (keyCode == WXK_CONTROL)
                gizmo_event(GizmoEventType::CtrlUp, Vec2d::Zero(), key.shift, key.alt, key.cmd);
            else if (keyCode == WXK_SHIFT)
                gizmo_event(GizmoEventType::ShiftUp, Vec2d::Zero(), key.shift, key.alt, key.cmd);
        }
    }
    else if (key.type == KeyEventType::KeyDown)
    {
        if (m_current == Cut)
        {
            auto do_move = [this, &processed](double delta_z)
            {
                GLGizmoCut3D *cut = dynamic_cast<GLGizmoCut3D *>(get_current());
                cut->shift_cut(delta_z);
                processed = true;
            };

            switch (keyCode)
            {
            case WXK_NUMPAD_UP:
            case WXK_UP:
                do_move(1.0);
                break;
            case WXK_NUMPAD_DOWN:
            case WXK_DOWN:
                do_move(-1.0);
                break;
            case WXK_SHIFT:
            case WXK_ALT:
                processed = get_current()->is_in_editing_mode();
            default:
                break;
            }
        }
        else if (m_current == Simplify && keyCode == WXK_ESCAPE)
        {
            GLGizmoSimplify *simplify = dynamic_cast<GLGizmoSimplify *>(get_current());
            if (simplify != nullptr)
                processed = simplify->on_esc_key_down();
        }
        else if (m_current == Measure)
        {
            if (keyCode == WXK_CONTROL)
                gizmo_event(GizmoEventType::CtrlDown, Vec2d::Zero(), key.shift, key.alt, key.cmd);
            else if (keyCode == WXK_SHIFT)
                gizmo_event(GizmoEventType::ShiftDown, Vec2d::Zero(), key.shift, key.alt, key.cmd);
        }
    }

    if (processed)
        m_parent.set_as_dirty();

    return processed;
}

void GLGizmosManager::update_after_undo_redo(const UndoRedo::Snapshot &snapshot)
{
    update_data();
    m_serializing = false;
}

void GLGizmosManager::render_background(float left, float top, float right, float bottom, float border_w,
                                        float border_h) const
{
    const unsigned int tex_id = m_background_texture.texture.get_id();
    const float tex_width = float(m_background_texture.texture.get_width());
    const float tex_height = float(m_background_texture.texture.get_height());
    if (tex_id != 0 && tex_width > 0 && tex_height > 0)
    {
        const float inv_tex_width = (tex_width != 0.0f) ? 1.0f / tex_width : 0.0f;
        const float inv_tex_height = (tex_height != 0.0f) ? 1.0f / tex_height : 0.0f;

        const float internal_left = left + border_w;
        const float internal_right = right - border_w;
        const float internal_top = top - border_h;
        const float internal_bottom = bottom + border_h;

        const float left_uv = 0.0f;
        const float right_uv = 1.0f;
        const float top_uv = 1.0f;
        const float bottom_uv = 0.0f;

        const float internal_left_uv = float(m_background_texture.metadata.left) * inv_tex_width;
        const float internal_right_uv = 1.0f - float(m_background_texture.metadata.right) * inv_tex_width;
        const float internal_top_uv = 1.0f - float(m_background_texture.metadata.top) * inv_tex_height;
        const float internal_bottom_uv = float(m_background_texture.metadata.bottom) * inv_tex_height;

        // The edge-flush side gets square corners, the interior side gets rounded corners.
        // Default layout: toolbar on right - right square, left rounded.
        // Legacy layout: toolbar on left - left square, right rounded.
        const bool legacy = wxGetApp().legacy_prepare_layout();

        // Square corner UVs: map interior (flat) texture region to produce no visible rounding
        const GLTexture::Quad_UVs square_uvs = {{internal_left_uv, internal_bottom_uv},
                                                {internal_right_uv, internal_bottom_uv},
                                                {internal_right_uv, internal_top_uv},
                                                {internal_left_uv, internal_top_uv}};

        // Rounded corner UVs for each position
        const GLTexture::Quad_UVs tl_round = {{left_uv, internal_top_uv},
                                              {internal_left_uv, internal_top_uv},
                                              {internal_left_uv, top_uv},
                                              {left_uv, top_uv}};
        const GLTexture::Quad_UVs tr_round = {{internal_right_uv, internal_top_uv},
                                              {right_uv, internal_top_uv},
                                              {right_uv, top_uv},
                                              {internal_right_uv, top_uv}};
        const GLTexture::Quad_UVs bl_round = {{left_uv, bottom_uv},
                                              {internal_left_uv, bottom_uv},
                                              {internal_left_uv, internal_bottom_uv},
                                              {left_uv, internal_bottom_uv}};
        const GLTexture::Quad_UVs br_round = {{internal_right_uv, bottom_uv},
                                              {right_uv, bottom_uv},
                                              {right_uv, internal_bottom_uv},
                                              {internal_right_uv, internal_bottom_uv}};

        // top-left corner
        GLTexture::render_sub_texture(tex_id, left, internal_left, internal_top, top, legacy ? square_uvs : tl_round);
        // top edge
        GLTexture::render_sub_texture(tex_id, internal_left, internal_right, internal_top, top,
                                      {{internal_left_uv, internal_top_uv},
                                       {internal_right_uv, internal_top_uv},
                                       {internal_right_uv, top_uv},
                                       {internal_left_uv, top_uv}});
        // top-right corner
        GLTexture::render_sub_texture(tex_id, internal_right, right, internal_top, top, legacy ? tr_round : square_uvs);

        // center-left edge
        GLTexture::render_sub_texture(tex_id, left, internal_left, internal_bottom, internal_top, square_uvs);
        // center
        GLTexture::render_sub_texture(tex_id, internal_left, internal_right, internal_bottom, internal_top, square_uvs);
        // center-right edge
        GLTexture::render_sub_texture(tex_id, internal_right, right, internal_bottom, internal_top, square_uvs);

        // bottom-left corner
        GLTexture::render_sub_texture(tex_id, left, internal_left, bottom, internal_bottom,
                                      legacy ? square_uvs : bl_round);
        // bottom edge
        GLTexture::render_sub_texture(tex_id, internal_left, internal_right, bottom, internal_bottom,
                                      {{internal_left_uv, bottom_uv},
                                       {internal_right_uv, bottom_uv},
                                       {internal_right_uv, internal_bottom_uv},
                                       {internal_left_uv, internal_bottom_uv}});
        // bottom-right corner
        GLTexture::render_sub_texture(tex_id, internal_right, right, bottom, internal_bottom,
                                      legacy ? br_round : square_uvs);
    }
}

void GLGizmosManager::render_arrow(const GLCanvas3D &parent, EType highlighted_type) const
{
    const std::vector<size_t> selectable_idxs = get_selectable_idxs();
    if (selectable_idxs.empty())
        return;

    const Size cnv_size = m_parent.get_canvas_size();
    const float cnv_w = (float) cnv_size.get_width();
    const float cnv_h = (float) cnv_size.get_height();

    if (cnv_w == 0 || cnv_h == 0)
        return;

    const float inv_cnv_w = 1.0f / cnv_w;
    const float inv_cnv_h = 1.0f / cnv_h;

    const float toolbar_width = 2.0f * get_scaled_total_width() * inv_cnv_w;
    const float top_x = 1.0f - toolbar_width;
    float top_y = get_scaled_total_height() * inv_cnv_h;

    const float icons_size_x = 2.0f * m_layout.scaled_icons_size() * inv_cnv_w;
    const float icons_size_y = 2.0f * m_layout.scaled_icons_size() * inv_cnv_h;
    const float stride_y = 2.0f * m_layout.scaled_stride_y() * inv_cnv_h;
    top_y -= stride_y;

    for (size_t idx : selectable_idxs)
    {
        if (idx == highlighted_type)
        {
            const int tex_width = m_arrow_texture.get_width();
            const int tex_height = m_arrow_texture.get_height();
            const unsigned int tex_id = m_arrow_texture.get_id();

            const float arrow_size_x = 2.0f * m_layout.scale * float(tex_height) * inv_cnv_w;
            const float arrow_size_y = 2.0f * m_layout.scale * float(tex_width) * inv_cnv_h;

            const float left_uv = 0.0f;
            const float right_uv = 1.0f;
            const float top_uv = 1.0f;
            const float bottom_uv = 0.0f;

            const float left = top_x + icons_size_x + 6.0f * m_layout.scaled_border() * inv_cnv_w;
            const float right = left + arrow_size_x * icons_size_y / arrow_size_y;

            GLTexture::render_sub_texture(
                tex_id, left, right, top_y, top_y + icons_size_y,
                {{left_uv, bottom_uv}, {left_uv, top_uv}, {right_uv, top_uv}, {right_uv, bottom_uv}});
            break;
        }
        top_y -= stride_y;
    }
}

void GLGizmosManager::do_render_overlay() const
{
    const std::vector<size_t> selectable_idxs = get_selectable_idxs();
    if (selectable_idxs.empty())
        return;

    const Size cnv_size = m_parent.get_canvas_size();
    const float cnv_w = (float) cnv_size.get_width();
    const float cnv_h = (float) cnv_size.get_height();

    if (cnv_w == 0 || cnv_h == 0)
        return;

    const float inv_cnv_w = 1.0f / cnv_w;
    const float inv_cnv_h = 1.0f / cnv_h;

    const float height = 2.0f * get_scaled_total_height() * inv_cnv_h;
    const float width = 2.0f * get_scaled_total_width() * inv_cnv_w;
    const float border_h = 2.0f * m_layout.scaled_border() * inv_cnv_h;
    const float border_w = 2.0f * m_layout.scaled_border() * inv_cnv_w;
    const float margin_w = border_w + m_layout.scaled_gap_x() * inv_cnv_w;

    const bool legacy = wxGetApp().legacy_prepare_layout();
    float top_x = legacy ? -1.0f : 1.0f - width;
    float top_y = 0.5f * height;

    // Render background with normal bounds
    // Themed solid backdrop, corners rounded only on the canvas-facing side; the side flips
    // with the Legacy layout (toolbar on the right by default, on the left in legacy). The active-gizmo
    // highlight below keeps the texture / brand color.
    {
        const DSKY::RGBAf &bg = DSKY::active_palette().toolbar_background;
        const float radius_x = 2.0f * 8.0f * inv_cnv_w;
        const float radius_y = 2.0f * 8.0f * inv_cnv_h;
        GLTexture::render_solid_quad(top_x, top_x + width, top_y - height, top_y, bg.r, bg.g, bg.b, bg.a, radius_x,
                                     radius_y, /*tl*/ !legacy, /*tr*/ legacy, /*bl*/ !legacy, /*br*/ legacy);
    }

    top_x += margin_w;
    top_y -= border_h;

    const float icons_size_x = 2.0f * m_layout.scaled_icons_size() * inv_cnv_w;
    const float icons_size_y = 2.0f * m_layout.scaled_icons_size() * inv_cnv_h;
    const float stride_y = 2.0f * m_layout.scaled_stride_y() * inv_cnv_h;

    const unsigned int icons_texture_id = m_icons_texture.get_id();
    const int tex_width = m_icons_texture.get_width();
    const int tex_height = m_icons_texture.get_height();

    if (icons_texture_id == 0 || tex_width <= 1 || tex_height <= 1)
        return;

    const float du = (float) (tex_width - 1) /
                     (6.0f * (float) tex_width); // 6 is the number of possible states if the icons
    // Count gizmos that contribute icons to the texture (non-empty icon filename)
    size_t icons_count = 0;
    for (const auto &g : m_gizmos)
        if (g && !g->get_icon_filename().empty())
            ++icons_count;
    const float dv = (float) (tex_height - 1) / (float) (icons_count * tex_height);

    // tiles in the texture are spaced by 1 pixel
    const float u_offset = 1.0f / (float) tex_width;
    const float v_offset = 1.0f / (float) tex_height;

    float current_y = FLT_MAX;
    for (size_t idx : selectable_idxs)
    {
        GLGizmoBase *gizmo = m_gizmos[idx].get();

        if (m_current == idx)
            render_background(top_x - margin_w, top_y + border_h, top_x + icons_size_x + margin_w,
                              top_y - icons_size_y - border_h, border_w, border_h);

        const unsigned int sprite_id = gizmo->get_sprite_id();
        // higlighted state needs to be decided first so its highlighting in every other state
        const int icon_idx = (m_highlight.first == idx ? (m_highlight.second ? 4 : 5)
                              : (m_current == idx)     ? 1
                                                       : ((m_hover == idx) ? 2 : (gizmo->is_activable() ? 0 : 3)));

        const float u_left = u_offset + icon_idx * du;
        const float u_right = u_left + du - u_offset;
        const float v_top = v_offset + sprite_id * dv;
        const float v_bottom = v_top + dv - v_offset;

        GLTexture::render_sub_texture(icons_texture_id, top_x, top_x + icons_size_x, top_y - icons_size_y, top_y,
                                      {{u_left, v_bottom}, {u_right, v_bottom}, {u_right, v_top}, {u_left, v_top}});
        if (idx == m_current || current_y == FLT_MAX)
        {
            // The FLT_MAX trick is here so that even non-selectable but activable
            // gizmos are passed some meaningful value.
            // Previously: current_y = 0.5f * cnv_h - 0.5f * top_y * cnv_h;
            // This was wrong because top_y is already in screen coordinates, not normalized
            current_y = 0.5f * cnv_h - top_y;
        }
        top_y -= stride_y;
    }

    if (m_current != Undefined)
    {
        // Calculate where the menu should be positioned (left of toolbar with gap)
        float toolbar_width = get_scaled_total_width();
        const float GAP = 2.0f; // 2px gap between menu and toolbar

        // Calculate Y position based on gizmo index to avoid accumulation errors
        const std::vector<size_t> selectable = get_selectable_idxs();
        size_t current_idx = 0;
        bool found_in_selectable = false;
        for (size_t i = 0; i < selectable.size(); ++i)
        {
            if (selectable[i] == static_cast<size_t>(m_current))
            {
                current_idx = i;
                found_in_selectable = true;
                break;
            }
        }

        // Declare variables needed for toolbar bottom calculation
        float height = get_scaled_total_height();
        float icons_size_y = m_layout.scaled_icons_size();
        float stride_y = m_layout.scaled_stride_y();
        float border = m_layout.scaled_border();
        float top_y = 0.5f * height + border;

        float window_x;
        if (!found_in_selectable)
        {
            // Gizmo is not in the side toolbar (e.g., Measure or BrimEars moved to top toolbar)
            // Get the button position from the appropriate toolbar
            std::pair<float, float> button_pos;
            float toolbar_height;

            if (m_current == BrimEars)
            {
                button_pos = m_parent.get_brimears_button_position();
                toolbar_height = m_parent.get_main_toolbar_height();
            }
            else
            {
                // Measure button is in undoredo toolbar
                button_pos = m_parent.get_measure_button_position();
                toolbar_height = m_parent.get_undoredo_toolbar_height();
            }

            window_x = button_pos.first;
            current_y = toolbar_height + 5.0f * m_layout.scale; // DPI-scaled offset below toolbar
        }
        else
        {
            // Calculate position directly without accumulation
            float gizmo_y = top_y - (current_idx * stride_y + 0.5f * icons_size_y);
            current_y = 0.5f * cnv_h - gizmo_y;
            current_y = std::round(current_y); // Round to prevent sub-pixel jumping
            // Position flyout adjacent to side toolbar
            window_x = legacy ? toolbar_width + GAP : cnv_w - toolbar_width - GAP;
        }

        // Calculate the bottom of the gizmo toolbar (where the last icon is)
        // Last icon index
        size_t last_idx = selectable.size() - 1;
        // Calculate last icon center Y position
        float last_gizmo_y = top_y - (last_idx * stride_y + 0.5f * icons_size_y);
        float last_gizmo_center_y = 0.5f * cnv_h - last_gizmo_y;
        // Add half icon size and border to get the actual toolbar bottom
        float toolbar_bottom_y = last_gizmo_center_y + 0.5f * icons_size_y + border;

        m_gizmos[m_current]->render_input_window(window_x, current_y, toolbar_bottom_y);
    }
}

float GLGizmosManager::get_scaled_total_height() const
{
    return 2.0f * m_layout.scaled_border() + (float) get_selectable_idxs().size() * m_layout.scaled_stride_y() -
           m_layout.scaled_gap_y();
}

float GLGizmosManager::get_scaled_total_width() const
{
    return 2.0f * m_layout.scaled_border() + m_layout.scaled_icons_size() + m_layout.scaled_gap_x();
}

GLGizmoBase *GLGizmosManager::get_current() const
{
    return ((m_current == Undefined) || m_gizmos.empty()) ? nullptr : m_gizmos[m_current].get();
}

GLGizmoBase *GLGizmosManager::get_gizmo(GLGizmosManager::EType type) const
{
    return ((type == Undefined) || m_gizmos.empty()) ? nullptr : m_gizmos[type].get();
}

GLGizmosManager::EType GLGizmosManager::get_gizmo_from_name(const std::string &gizmo_name) const
{
    std::vector<size_t> selectable_idxs = get_selectable_idxs();
    for (size_t idx = 0; idx < selectable_idxs.size(); ++idx)
    {
        std::string filename = m_gizmos[selectable_idxs[idx]]->get_icon_filename();
        filename = filename.substr(0, filename.find_first_of('.'));
        if (filename == gizmo_name)
            return (GLGizmosManager::EType) selectable_idxs[idx];
    }
    return GLGizmosManager::EType::Undefined;
}

bool GLGizmosManager::generate_icons_texture()
{
    std::string path = resources_dir() + "/icons/";
    std::vector<std::string> filenames;
    for (size_t idx = 0; idx < m_gizmos.size(); ++idx)
    {
        auto &gizmo = m_gizmos[idx];
        if (gizmo != nullptr)
        {
            const std::string &icon_filename = gizmo->get_icon_filename();
            if (!icon_filename.empty())
                filenames.push_back(path + icon_filename);
        }
    }

    std::vector<std::pair<int, bool>> states;
    states.push_back(std::make_pair(1, false)); // 0: Activable
    states.push_back(std::make_pair(0, false)); // 1: Selected (accent+white, dark bg drawn separately)
    states.push_back(std::make_pair(3, false)); // 2: Hovered (accent + themed non-accent)
    states.push_back(std::make_pair(2, false)); // 3: Disabled
    states.push_back(std::make_pair(0, false)); // 4: HighlightedShown
    states.push_back(std::make_pair(2, false)); // 5: HighlightedHidden

    unsigned int sprite_size_px = (unsigned int) m_layout.scaled_icons_size();
    //    // force even size
    //    if (sprite_size_px % 2 != 0)
    //        sprite_size_px += 1;

    bool res = m_icons_texture.load_from_svg_files_as_sprites_array(filenames, states, sprite_size_px, false);
    if (res)
        m_icons_texture_dirty = false;

    return res;
}

void GLGizmosManager::update_hover_state(const EType &type)
{
    assert(m_enabled);
    if (type == Undefined)
    {
        m_hover = Undefined;
        m_tooltip.clear();
        return;
    }

    const GLGizmoBase &hovered_gizmo = *m_gizmos[type];
    m_hover = hovered_gizmo.is_activable() ? type : Undefined;
    m_tooltip = hovered_gizmo.get_name();
}

// Activate given gizmo. Returns true if successful, false in case that current
// gizmo vetoed its deactivation.
bool GLGizmosManager::activate_gizmo(EType type)
{
    assert(!m_gizmos.empty());

    // While a calibration test is open only the Move gizmo turns on: every other is refused before it can change
    // anything
    if (type != Move && type != Undefined && wxGetApp().plater()->calibration_refuses("gizmo"))
        return false;

    // already activated
    if (m_current == type)
        return true;

    if (m_current != Undefined)
    {
        // clean up previous gizmo
        GLGizmoBase &old_gizmo = *m_gizmos[m_current];
        old_gizmo.set_state(GLGizmoBase::Off);
        if (old_gizmo.get_state() != GLGizmoBase::Off)
            return false; // gizmo refused to be turned off, do nothing.

        old_gizmo.unregister_raycasters_for_picking();

        if (!m_serializing && old_gizmo.wants_enter_leave_snapshots())
            m_parent.take_typed_snapshot(old_gizmo.get_gizmo_leaving_text(),
                                         static_cast<int>(UndoRedo::SnapshotType::LeavingGizmoWithAction));
    }

    if (type == Undefined)
    {
        // it is deactivation of gizmo
        m_current = Undefined;
        return true;
    }

    // set up new gizmo
    GLGizmoBase &new_gizmo = *m_gizmos[type];
    if (!new_gizmo.is_activable())
        return false;

    if (!m_serializing && new_gizmo.wants_enter_leave_snapshots())
        m_parent.take_typed_snapshot(new_gizmo.get_gizmo_entering_text(),
                                     static_cast<int>(UndoRedo::SnapshotType::EnteringGizmo));

    m_current = type;
    new_gizmo.set_state(GLGizmoBase::On);
    if (new_gizmo.get_state() != GLGizmoBase::On)
    {
        m_current = Undefined;
        return false; // gizmo refused to be turned on.
    }

    new_gizmo.register_raycasters_for_picking();

    // sucessful activation of gizmo
    return true;
}

bool GLGizmosManager::grabber_contains_mouse() const
{
    if (!m_enabled)
        return false;

    GLGizmoBase *curr = get_current();
    return (curr != nullptr) ? (curr->get_hover_id() != -1) : false;
}

bool GLGizmosManager::is_in_editing_mode(bool error_notification) const
{
    return false;
}

bool GLGizmosManager::is_hiding_instances() const
{
    return (m_common_gizmos_data && m_common_gizmos_data->instances_hider() &&
            m_common_gizmos_data->instances_hider()->is_valid());
}

} // namespace DSKY
