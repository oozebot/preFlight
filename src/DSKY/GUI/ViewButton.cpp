///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

#include "ViewButton.hpp"
#include "Camera.hpp"
#include "ImGuiPureWrap.hpp"
#include "ThemePalette.hpp"

#include <imgui/imgui.h>

#include <cmath>
#include <iterator>
#include <utility>

namespace DSKY
{
namespace
{

// Sizes at 100% scaling, in pixels
constexpr float BUTTON_RADIUS = 24.0f;
constexpr float BUBBLE_RADIUS = 22.0f;
constexpr float NEAR_DISTANCE = 61.0f;
constexpr float FAR_DISTANCE = 107.0f;
constexpr float MARGIN = 14.0f;
constexpr float SLIDER_GAP = 4.0f;
// From the free view's edge to the far side of the open control
constexpr float OPEN_REACH = MARGIN + BUTTON_RADIUS + FAR_DISTANCE + BUBBLE_RADIUS;
// The bubbles stay open while the pointer is this close to the button's center
constexpr float KEEP_OPEN_RADIUS = FAR_DISTANCE + BUBBLE_RADIUS + BUTTON_RADIUS;
// A free view smaller than this has no room for the control
constexpr float MIN_VIEW_WIDTH = 320.0f;
constexpr float MIN_VIEW_HEIGHT = 200.0f;

constexpr int OPEN_DELAY_MS = 90;
constexpr int CLOSE_DELAY_MS = 250;
constexpr int DOUBLE_CLICK_MS = 500;
constexpr int CIRCLE_SEGMENTS = 48;

// The icon is a cube drawn in a box this many units wide, shown at this share of the circle's diameter
constexpr float ICON_BOX = 24.0f;
constexpr float ICON_SHARE = 0.625f;

enum CubePoint
{
    CUBE_T,
    CUBE_UR,
    CUBE_LR,
    CUBE_B,
    CUBE_LL,
    CUBE_UL,
    CUBE_C,
    CUBE_POINT_COUNT
};
// The first six points are the cube's outline
constexpr int CUBE_OUTLINE_COUNT = CUBE_C;
constexpr float CUBE_POINTS[CUBE_POINT_COUNT][2] = {{12, 2}, {21, 7}, {21, 17}, {12, 22}, {3, 17}, {3, 7}, {12, 12}};

// The cube is seen as in the Iso view, from the front left and above. Each face lists its corners clockwise on
// screen, which ImGui needs to smooth the edges of a filled shape.
using Face = std::array<int, 4>;
constexpr Face TOP_FACE{CUBE_T, CUBE_UR, CUBE_C, CUBE_UL};
constexpr Face FRONT_FACE{CUBE_C, CUBE_UR, CUBE_LR, CUBE_B};
constexpr Face LEFT_FACE{CUBE_UL, CUBE_C, CUBE_B, CUBE_LL};
// The three hidden faces
constexpr Face BOTTOM_FACE{CUBE_LL, CUBE_C, CUBE_LR, CUBE_B};
constexpr Face REAR_FACE{CUBE_T, CUBE_C, CUBE_LL, CUBE_UL};
constexpr Face RIGHT_FACE{CUBE_T, CUBE_UR, CUBE_LR, CUBE_C};

struct Spot
{
    // The name Camera::select_view takes
    const char *view;
    // The direction of the spot's line from the button, toward the free view and upward
    float across;
    float up;
    // From the button's center
    float distance;
    Face face;
};

constexpr float HALF_ROOT_2 = 0.70710678f;

// The button comes first. It stands for Iso and fills three faces of its own.
constexpr Spot SPOTS[] = {
    {"iso", 0.0f, 0.0f, 0.0f, TOP_FACE},
    {"top", 0.0f, 1.0f, NEAR_DISTANCE, TOP_FACE},
    {"bottom", 0.0f, 1.0f, FAR_DISTANCE, BOTTOM_FACE},
    {"left", HALF_ROOT_2, HALF_ROOT_2, NEAR_DISTANCE, LEFT_FACE},
    {"right", HALF_ROOT_2, HALF_ROOT_2, FAR_DISTANCE, RIGHT_FACE},
    {"front", 1.0f, 0.0f, NEAR_DISTANCE, FRONT_FACE},
    {"rear", 1.0f, 0.0f, FAR_DISTANCE, REAR_FACE},
};

ImU32 to_u32(const RGBAf &color)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, color.a));
}

ImU32 to_u32(const wxColour &color, float opacity = 1.0f)
{
    return IM_COL32(color.Red(), color.Green(), color.Blue(), int(std::lround(opacity * 255.0f)));
}

// A ring of this width lying just inside the circle. ImGui strokes half a pixel inside the radius it is given.
void add_ring(ImDrawList &list, const ImVec2 &center, float radius, float width, ImU32 color)
{
    list.AddCircle(center, radius - 0.5f * width + 0.5f, color, CIRCLE_SEGMENTS, width);
}

void add_cube(ImDrawList &list, int spot, const ImVec2 &center, float diameter, const ThemePalette &palette)
{
    const float unit = ICON_SHARE * diameter / ICON_BOX;
    std::array<ImVec2, CUBE_POINT_COUNT> points;
    for (int i = 0; i < CUBE_POINT_COUNT; ++i)
        points[i] = ImVec2(center.x + (CUBE_POINTS[i][0] - 0.5f * ICON_BOX) * unit,
                           center.y + (CUBE_POINTS[i][1] - 0.5f * ICON_BOX) * unit);

    const auto fill = [&](const Face &face, float opacity)
    {
        const ImVec2 corners[4] = {points[face[0]], points[face[1]], points[face[2]], points[face[3]]};
        list.AddConvexPolyFilled(corners, 4, to_u32(palette.accent_primary, opacity));
    };
    if (spot == 0)
    {
        fill(TOP_FACE, 1.0f);
        fill(LEFT_FACE, 0.65f);
        fill(FRONT_FACE, 0.4f);
    }
    else
        fill(SPOTS[spot].face, 0.95f);

    // The wireframe goes over the fill, so the edges of a hidden face are drawn across it
    const ImU32 wire = to_u32(palette.icon_enabled);
    list.AddPolyline(points.data(), CUBE_OUTLINE_COUNT, wire, ImDrawFlags_Closed, unit);
    for (const int end : {CUBE_UL, CUBE_UR, CUBE_B})
    {
        const ImVec2 edge[2] = {points[end], points[CUBE_C]};
        list.AddPolyline(edge, 2, wire, ImDrawFlags_None, unit);
    }
}

} // namespace

void ViewButton::init(std::unique_ptr<ITimer> timer, std::function<bool()> is_shown, std::function<void()> changed)
{
    m_timer = std::move(timer);
    m_is_shown = std::move(is_shown);
    m_changed = std::move(changed);
    if (m_timer)
        m_timer->setCallback([this]() { _on_timer(); });
}

ViewButton::Response ViewButton::on_mouse(const MouseInput &mouse, bool imgui_took, const Placement &placement)
{
    Response response;
    const bool was_open = m_open;
    const int was_hovered = m_hovered;

    const Circles circles = _arrange(placement);
    if (!circles.room)
    {
        _cancel();
        m_open = false;
    }

    const bool in_canvas = mouse.type != MouseEventType::Leave;
    const bool any_button = mouse.left_down || mouse.right_down || mouse.middle_down;
    const int under = in_canvas ? _hit(circles, mouse.x, mouse.y) : -1;
    // An ImGui window lying over a circle takes the mouse from it
    const int hit = imgui_took ? -1 : under;

    // The left button is up and its release went somewhere else
    if (!mouse.left_down && mouse.type != MouseEventType::LeftUp)
    {
        m_pressed = -1;
        m_second_click = false;
    }

    if (mouse.type == MouseEventType::LeftDown || mouse.type == MouseEventType::LeftDClick)
    {
        // A left press on a circle belongs to the control until the release, whatever modifier is held
        m_pressed = hit;
        // The bubble is gone by the second click of a double click, which must not clear the selection behind it
        m_second_click = hit < 0 && !imgui_took && _on_picked_bubble(circles, mouse.x, mouse.y);
        response.consumed = hit >= 0 || m_second_click;
    }
    else if (m_second_click)
    {
        response.consumed = mouse.type == MouseEventType::LeftUp || mouse.type == MouseEventType::Motion;
        if (mouse.type == MouseEventType::LeftUp)
            m_second_click = false;
    }
    else if (m_pressed >= 0)
    {
        if (mouse.type == MouseEventType::LeftUp)
        {
            // The pick needs the release inside the circle that was pressed
            if (under == m_pressed)
            {
                response.view = SPOTS[m_pressed].view;
                // Picking with a bubble closes the bubbles. Picking with the button leaves them as they are.
                if (m_pressed > 0)
                {
                    m_open = false;
                    m_picked = m_pressed;
                    m_picked_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(DOUBLE_CLICK_MS);
                }
            }
            m_pressed = -1;
            response.consumed = true;
        }
        else if (mouse.type == MouseEventType::Motion)
            response.consumed = true;
        // The other buttons, and the pointer entering or leaving the canvas, still reach the scene
    }
    else
        // Only a move with no button held is kept from the scene, so a drag that began elsewhere passes over the control
        response.consumed = mouse.type == MouseEventType::Motion && !any_button && hit >= 0;

    if (!m_open)
    {
        // The pointer resting on the button opens the bubbles, but never while a mouse button is held
        if (hit == 0 && !any_button)
            _schedule(Pending::Open, OPEN_DELAY_MS);
        else
            _cancel();
    }
    else
    {
        bool within_reach = false;
        if (in_canvas && !imgui_took)
        {
            const double dx = mouse.x - circles.centers[0].x;
            const double dy = mouse.y - circles.centers[0].y;
            const double reach = KEEP_OPEN_RADIUS * placement.scale;
            within_reach = dx * dx + dy * dy <= reach * reach;
        }
        if (within_reach)
            _cancel();
        else
            _schedule(Pending::Close, CLOSE_DELAY_MS);
    }

    // A bubble that has just closed is no longer on screen
    const bool on_circle = hit == 0 || (hit > 0 && m_open);
    if (m_pressed >= 0)
        m_hovered = hit == m_pressed ? hit : -1;
    else
        m_hovered = on_circle && !any_button ? hit : -1;
    m_has_pointer = response.consumed && (m_pressed >= 0 || m_second_click || on_circle);

    if ((m_open != was_open || m_hovered != was_hovered) && m_changed)
        m_changed();
    return response;
}

void ViewButton::render(const Placement &placement, const Camera &camera)
{
    const Circles circles = _arrange(placement);
    if (!circles.room)
        return;

    const ThemePalette &palette = active_palette();
    // The background draw list lies under every ImGui window
    ImDrawList &list = *ImGui::GetBackgroundDrawList();
    const int count = m_open ? SPOT_COUNT : 1;
    for (int i = 0; i < count; ++i)
    {
        const ImVec2 center(circles.centers[i].x, circles.centers[i].y);
        const float radius = i == 0 ? circles.button_radius : circles.bubble_radius;
        const bool hovered = i == m_hovered;

        list.AddCircleFilled(center, radius, to_u32(hovered ? palette.imgui_frame_hover : palette.imgui_frame_bg),
                             CIRCLE_SEGMENTS);
        add_ring(list, center, radius, placement.scale,
                 hovered ? to_u32(palette.accent_primary) : to_u32(palette.imgui_border));
        add_cube(list, i, center, 2.0f * radius, palette);
        // The ring marks the camera's orientation, wherever the camera has been moved to
        if (camera.is_oriented_as(SPOTS[i].view))
            add_ring(list, center, radius, 2.0f * placement.scale, to_u32(palette.accent_primary));
    }
}

void ViewButton::close()
{
    _cancel();
    m_open = false;
    m_pressed = -1;
    m_hovered = -1;
    m_picked = -1;
    m_second_click = false;
    m_has_pointer = false;
}

ViewButton::Circles ViewButton::_arrange(const Placement &placement)
{
    static_assert(std::size(SPOTS) == SPOT_COUNT);

    const float scale = placement.scale;
    Circles circles;
    circles.room = placement.view_right - placement.view_left >= MIN_VIEW_WIDTH * scale &&
                   placement.view_height >= MIN_VIEW_HEIGHT * scale;
    // Counted when the room is lost, not for every frame or event without it
    if (!circles.room && !m_no_room)
        DBG_COUNT_LOAD("VIEW_BUTTON_NO_ROOM");
    m_no_room = !circles.room;
    if (!circles.room)
        return circles;

    // The direction from the control's side of the free view into it
    const float inward = placement.mirrored ? -1.0f : 1.0f;
    const float view_edge = placement.mirrored ? placement.view_right : placement.view_left;
    const float x = placement.bar_edge.value_or(view_edge) + inward * (MARGIN + BUTTON_RADIUS) * scale;
    float y = placement.view_height - (MARGIN + BUTTON_RADIUS) * scale;
    // The button steps up above the moves slider when the open control would meet the slider
    if (placement.moves_slider)
    {
        const float slider_end = placement.mirrored ? placement.moves_slider->right : placement.moves_slider->left;
        if (inward * (slider_end - view_edge) < OPEN_REACH * scale)
            y = placement.moves_slider->top - (SLIDER_GAP + BUTTON_RADIUS) * scale;
    }

    // Rounded here once, so that drawing and hit testing use the same whole pixels
    for (int i = 0; i < SPOT_COUNT; ++i)
    {
        const Spot &spot = SPOTS[i];
        circles.centers[i] = {std::round(x + inward * spot.across * spot.distance * scale),
                              std::round(y - spot.up * spot.distance * scale)};
    }
    circles.button_radius = BUTTON_RADIUS * scale;
    circles.bubble_radius = BUBBLE_RADIUS * scale;
    return circles;
}

int ViewButton::_hit(const Circles &circles, double x, double y) const
{
    if (!circles.room)
        return -1;
    const int count = m_open ? SPOT_COUNT : 1;
    for (int i = 0; i < count; ++i)
    {
        const double radius = i == 0 ? circles.button_radius : circles.bubble_radius;
        const double dx = x - circles.centers[i].x;
        const double dy = y - circles.centers[i].y;
        if (dx * dx + dy * dy <= radius * radius)
            return i;
    }
    return -1;
}

bool ViewButton::_on_picked_bubble(const Circles &circles, double x, double y) const
{
    if (!circles.room || m_picked < 0 || std::chrono::steady_clock::now() >= m_picked_until)
        return false;
    const double dx = x - circles.centers[m_picked].x;
    const double dy = y - circles.centers[m_picked].y;
    return dx * dx + dy * dy <= double(circles.bubble_radius) * circles.bubble_radius;
}

void ViewButton::_schedule(Pending pending, int delay_ms)
{
    // A delay already running keeps the time it started from
    if (m_pending == pending)
        return;
    m_pending = pending;
    if (m_timer)
        m_timer->start(delay_ms, true);
}

void ViewButton::_cancel()
{
    m_pending = Pending::None;
    if (m_timer)
        m_timer->stop();
}

void ViewButton::_on_timer()
{
    const Pending pending = m_pending;
    m_pending = Pending::None;
    if (pending == Pending::None)
        return;
    if (m_is_shown && !m_is_shown())
    {
        close();
        return;
    }
    // An event can still be answered from the frame drawn before the pointer got here. The latest frame knows
    // whether an ImGui window is under the resting pointer.
    if (pending == Pending::Open && ImGuiPureWrap::want_mouse())
        return;
    m_open = pending == Pending::Open;
    if (m_changed)
        m_changed();
}

} // namespace DSKY
