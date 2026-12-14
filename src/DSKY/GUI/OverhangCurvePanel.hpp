///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <functional>

#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/window.h>

#include "OverhangSpeedOrder.hpp"

class wxDC;
class wxMouseEvent;
class wxPaintEvent;

namespace DSKY
{

// The read-only graph of the two overhang speed curves under the Dynamic overhang speeds group: overhang 0 to 100%
// across, the printed speed as a percentage of the printed 0% point up, with a legend under the plot. In fan mode,
// under the Dynamic fan speeds group, it draws instead the fan percent the engine requests, raised to the cooling
// buffer's floor, over the floor line or the range of the layer's fan, with no legend. Every pixel is painted from
// palette accessors at paint time, so a dark or theme pass that recolours the window changes nothing.
class OverhangCurvePanel : public wxWindow
{
public:
    using ColourAccessor = std::function<wxColour()>;

    // `background` and `label` are the surface's own background and label colours
    OverhangCurvePanel(wxWindow *parent, ColourAccessor background, ColourAccessor label);

    // Stores the curves and repaints in speed mode. With `enabled` false (the group's toggle off) the curves are drawn
    // greyed under a line saying so; the graph keeps its place.
    void set_model(const OverhangCurveModel &model, bool enabled);
    // Stores the fan curve and repaints in fan mode. While the bands do not print (the toggle off, manual fan
    // controls on) the curve is drawn greyed under a line saying why; the graph keeps its place.
    void set_fan_model(const OverhangFanModel &model);
    // Recomputes the em-based height at the current scale
    void msw_rescale();

protected:
    wxSize DoGetBestSize() const override;

private:
    void on_paint(wxPaintEvent &event);
    void on_motion(wxMouseEvent &event);
    void on_leave(wxMouseEvent &event);

    // Sets the mode and the height that goes with it
    void set_fan_mode(bool fan_mode);
    int panel_height() const;
    // The panel's width, capped so a wide group does not stretch the graph into a strip
    int drawn_width() const;
    wxRect plot_rect(wxDC &dc) const;
    // The fan curve, its floor (a line, or the layer's fan range under automatic cooling) and its points, into the plot
    void paint_fan_curve(wxDC &dc, const wxRect &plot, const wxColour &background, const wxColour &label,
                         const wxColour &grid, const wxColour &disabled, int line_width, int radius);

    ColourAccessor m_background;
    ColourAccessor m_label;
    OverhangCurveModel m_model;
    bool m_fan_mode{false};
    OverhangFanModel m_fan_model;
    // Why the fan bands do not print; empty while they do
    wxString m_fan_off_text;
    bool m_enabled{false};
    int m_em{10};
    // The plot of the last paint, read by the hover
    wxRect m_plot;
    // The hovered overhang in whole percent, -1 while the pointer is off the plot
    int m_hover_percent{-1};
    // The pointer's height when the hovered percent last changed; the readout box is centred on it
    int m_hover_y{0};
};

} // namespace DSKY
