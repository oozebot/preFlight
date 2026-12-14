///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "ITimer.hpp"
#include "InputEvents.hpp"

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace DSKY
{

struct Camera;

// A round button in a lower corner of the 3D view. Resting the pointer on it opens six round bubbles, one for each
// flat view, and clicking the button itself picks the Iso view. The control is drawn on ImGui's background draw list
// and its circles are hit tested here. It is not an ImGui window, so it takes no focus and every ImGui window lies
// over it.
class ViewButton
{
public:
    // The Preview's moves slider, in canvas pixels
    struct SliderRect
    {
        float left{0.0f};
        float right{0.0f};
        float top{0.0f};
    };

    // Where the control can go, in canvas pixels from the top left corner
    struct Placement
    {
        float scale{1.0f};
        // The edges of the free view between the panels
        float view_left{0.0f};
        float view_right{0.0f};
        float view_height{0.0f};
        // The control goes in the lower right corner, mirrored, instead of the lower left
        bool mirrored{false};
        // The inner edge of the layer height bar on the control's side, while the bar is drawn
        std::optional<float> bar_edge;
        std::optional<SliderRect> moves_slider;
    };

    struct Response
    {
        // The event belongs to the control, so neither the gizmos nor the scene see it
        bool consumed{false};
        // The view this event picked, by the name Camera::select_view takes
        const char *view{nullptr};
    };

    // The timer runs the delays before opening and closing. is_shown says whether the canvas is still on screen,
    // and changed asks for a new frame.
    void init(std::unique_ptr<ITimer> timer, std::function<bool()> is_shown, std::function<void()> changed);

    // imgui_took says that an ImGui window has the mouse for this event
    Response on_mouse(const MouseInput &mouse, bool imgui_took, const Placement &placement);
    void render(const Placement &placement, const Camera &camera);
    // Closes the bubbles at once and forgets a press, for a canvas that is hidden
    void close();

    // The bubbles are open or about to change, or a press is held
    bool is_active() const { return m_open || m_pending != Pending::None || m_pressed >= 0; }
    // The last mouse event left the pointer to the control, so nothing behind it is hovered
    bool has_pointer() const { return m_has_pointer; }

private:
    // The button and its six bubbles
    static constexpr int SPOT_COUNT = 7;

    struct Center
    {
        float x{0.0f};
        float y{0.0f};
    };

    struct Circles
    {
        // False while the free view is too small for the control
        bool room{false};
        std::array<Center, SPOT_COUNT> centers;
        float button_radius{0.0f};
        float bubble_radius{0.0f};
    };

    enum class Pending : unsigned char
    {
        None,
        Open,
        Close
    };

    Circles _arrange(const Placement &placement);
    // The circle under the point, or -1. The bubbles count only while they are open.
    int _hit(const Circles &circles, double x, double y) const;
    // True on the bubble that was just picked, for as long as a press can be the second click of a double click
    bool _on_picked_bubble(const Circles &circles, double x, double y) const;
    void _schedule(Pending pending, int delay_ms);
    void _cancel();
    void _on_timer();

    std::unique_ptr<ITimer> m_timer;
    std::function<bool()> m_is_shown;
    std::function<void()> m_changed;
    Pending m_pending{Pending::None};
    bool m_open{false};
    // The circle a left press is held on, or -1
    int m_pressed{-1};
    // The circle drawn as hovered, or -1
    int m_hovered{-1};
    // The bubble of the last pick, or -1, and until when a second click on it belongs to the control
    int m_picked{-1};
    std::chrono::steady_clock::time_point m_picked_until{};
    // A second click is held, which is kept from the scene and picks nothing
    bool m_second_click{false};
    bool m_has_pointer{false};
    bool m_no_room{false};
};

} // namespace DSKY
