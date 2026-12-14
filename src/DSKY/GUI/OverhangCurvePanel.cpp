///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "OverhangCurvePanel.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <wx/arrstr.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/event.h>

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/UIColors.hpp"
#include "format.hpp"

namespace DSKY
{

namespace
{

// The plot with its tick labels, in em
constexpr double PLOT_BLOCK_EM = 14.;
// The legend line under it, in em
constexpr double LEGEND_EM = 2.;
// The room for the speed legend's second row and the distance between its rows' centres, in em: the three entries
// wrap onto it where the drawn width is too narrow for them
constexpr double LEGEND_ROW_EM = 1.6;
// The widest the drawing gets, in em; a wider panel leaves the rest to the right as background
constexpr double MAX_DRAWN_WIDTH_EM = 56.;
// A typed point's radius, in em
constexpr double POINT_RADIUS_EM = 0.3;
// The radius of the hover dot on each curve, in em
constexpr double READOUT_DOT_RADIUS_EM = 0.25;
// The hover readout box's padding and its gap from the guide, in em
constexpr double READOUT_PAD_EM = 0.5;
// The speed line's sampling step, in % overhang (the model samples the same); the fan line holds every whole percent
constexpr int LINE_STEP_PERCENT = 2;
// The fan line's samples, one per whole percent from 0 to 100% overhang
constexpr size_t FAN_LINE_SAMPLES = 101;
// How far the fill of the layer's fan range moves from the surface background toward the label colour
constexpr double FAN_BAND_SHADE = 0.12;

int em_scaled(double ems, int em)
{
    return int(std::lround(ems * em));
}

// The sampled speed line at a whole percent: the sample on a sampled percent, linear between the two samples around
// any other, as the line is drawn
double line_value_at(const std::vector<double> &line, int percent)
{
    const size_t last = line.size() - 1;
    const size_t below = std::min(last, size_t(percent / LINE_STEP_PERCENT));
    const size_t above = std::min(last, below + 1);
    const double t = double(percent % LINE_STEP_PERCENT) / LINE_STEP_PERCENT;
    return line[below] + (line[above] - line[below]) * t;
}

// True when the kind's line at a whole percent is held at its printed 0% point by a band typed above the wall's speed:
// on such a band's percent (an odd one falls between two samples, which may leave the line just under the point), or
// between such a band and a neighbouring point while the line stays at the 0% point
bool capped_at_wall_speed(const OverhangCurveKind &kind, int percent, double speed)
{
    if (percent <= 0)
        return false;
    for (const OverhangCurveModelPoint &point : kind.points)
        if (point.capped && point.overhang_percent == percent)
            return true;
    // The line's samples pass through float, so the clamped ones match the anchor only within a float's rounding
    if (std::abs(speed - kind.printed_anchor) > 0.05)
        return false;
    for (size_t i = 1; i < kind.points.size(); ++i)
    {
        const OverhangCurveModelPoint &below = kind.points[i - 1];
        const OverhangCurveModelPoint &above = kind.points[i];
        if (percent >= below.overhang_percent && percent <= above.overhang_percent && (below.capped || above.capped))
            return true;
    }
    return false;
}

// `from` moved toward `to` by `t` (0 to 1), channel by channel: a shade that differs from `from` in every palette
wxColour mix_colour(const wxColour &from, const wxColour &to, double t)
{
    auto channel = [t](unsigned char a, unsigned char b)
    {
        return (unsigned char) std::clamp(int(std::lround(a + (b - a) * t)), 0, 255);
    };
    return wxColour(channel(from.Red(), to.Red()), channel(from.Green(), to.Green()), channel(from.Blue(), to.Blue()));
}

// A point of the plot: overhang percent across, a 0 to 1 fraction up
wxPoint plot_point(const wxRect &plot, double percent, double fraction)
{
    fraction = std::clamp(fraction, 0., 1.);
    return wxPoint(plot.GetLeft() + int(std::lround(plot.GetWidth() * percent / 100.)),
                   plot.GetBottom() - int(std::lround(plot.GetHeight() * fraction)));
}

// The text broken at spaces into lines no wider than `width` in the DC's font; a word wider than that is broken
// between characters
std::vector<wxString> wrap_text(wxDC &dc, const wxString &text, int width)
{
    std::vector<wxString> lines;
    wxString line;
    auto fits = [&dc, width](const wxString &candidate)
    {
        return dc.GetTextExtent(candidate).GetWidth() <= width;
    };
    for (const wxString &word : wxSplit(text, ' ', '\0'))
    {
        const wxString candidate = line.empty() ? word : line + " " + word;
        if (fits(candidate))
        {
            line = candidate;
            continue;
        }
        if (!line.empty())
            lines.push_back(line);
        line.clear();
        for (const wxUniChar c : word)
        {
            if (!line.empty() && !fits(line + c))
            {
                lines.push_back(line);
                line.clear();
            }
            line += c;
        }
    }
    if (!line.empty())
        lines.push_back(line);
    return lines;
}

// Lines centred in the plot on a box of the background colour, in the DC's font
void draw_note(wxDC &dc, const wxRect &plot, const std::vector<wxString> &lines, const wxColour &background,
               const wxColour &label, int em)
{
    if (lines.empty())
        return;
    int width = 0;
    int line_height = 0;
    for (const wxString &line : lines)
    {
        const wxSize extent = dc.GetTextExtent(line);
        width = std::max(width, extent.GetWidth());
        line_height = std::max(line_height, extent.GetHeight());
    }
    const int height = line_height * int(lines.size());
    const int pad = em_scaled(0.4, em);
    const wxPoint at(plot.GetLeft() + (plot.GetWidth() - width) / 2, plot.GetTop() + (plot.GetHeight() - height) / 2);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(background));
    dc.DrawRectangle(at.x - pad, at.y - pad, width + 2 * pad, height + 2 * pad);
    dc.SetTextForeground(label);
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const int line_width = dc.GetTextExtent(lines[i]).GetWidth();
        dc.DrawText(lines[i], plot.GetLeft() + (plot.GetWidth() - line_width) / 2, at.y + int(i) * line_height);
    }
}

struct LegendEntry
{
    wxColour colour;
    wxString name;
    // A hollow point outlined in `colour` as the swatch instead of a line
    bool hollow_point{false};
};

// The legend under the plot in the DC's font: the entries in order on rows no wider than the drawn width, at most
// `max_rows` of them (the last takes every entry left), each row centred, the first centred on `legend_center`
void draw_legend(wxDC &dc, const std::vector<LegendEntry> &entries, int width, int em, const wxColour &background,
                 const wxColour &label, int line_width, int radius, int legend_center, size_t max_rows)
{
    const int line_swatch = em_scaled(1.6, em);
    const int swatch_gap = em_scaled(0.5, em);
    const int entry_gap = em_scaled(1.5, em);
    const int row_pitch = em_scaled(LEGEND_ROW_EM, em);
    // The pen of a typed point on the plot
    const int point_pen = std::max(1, line_width / 2 + 1);
    auto swatch_width = [&](const LegendEntry &entry)
    {
        return entry.hollow_point ? 2 * radius + point_pen : line_swatch;
    };

    struct Row
    {
        size_t begin;
        size_t end;
        int width;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const int entry_width = swatch_width(entries[i]) + swatch_gap + dc.GetTextExtent(entries[i].name).GetWidth();
        if (!rows.empty() && (rows.back().width + entry_gap + entry_width <= width || rows.size() >= max_rows))
        {
            rows.back().end = i + 1;
            rows.back().width += entry_gap + entry_width;
        }
        else
            rows.push_back({i, i + 1, entry_width});
    }

    dc.SetTextForeground(label);
    for (size_t r = 0; r < rows.size(); ++r)
    {
        const int center_y = legend_center + int(r) * row_pitch;
        int x = std::max(0, (width - rows[r].width) / 2);
        for (size_t i = rows[r].begin; i < rows[r].end; ++i)
        {
            const LegendEntry &entry = entries[i];
            if (entry.hollow_point)
            {
                dc.SetPen(wxPen(entry.colour, point_pen));
                dc.SetBrush(wxBrush(background));
                dc.DrawCircle(x + swatch_width(entry) / 2, center_y, radius);
            }
            else
            {
                dc.SetPen(wxPen(entry.colour, line_width));
                dc.DrawLine(x, center_y, x + line_swatch, center_y);
            }
            x += swatch_width(entry) + swatch_gap;
            const wxSize extent = dc.GetTextExtent(entry.name);
            dc.DrawText(entry.name, x, center_y - extent.GetHeight() / 2);
            x += extent.GetWidth() + entry_gap;
        }
    }
}

// Where a curve crosses the hover guide
struct ReadoutDot
{
    wxPoint position;
    wxColour colour;
};

// The hover readout: a dot on each curve at the guide, and the lines in a box beside the guide, on its right or on its
// left when the right would leave the plot, centred on the pointer's height, in the DC's font
void draw_readout(wxDC &dc, const wxRect &plot, int guide_x, int pointer_y, const std::vector<ReadoutDot> &dots,
                  const std::vector<wxString> &lines, const wxColour &background, const wxColour &label,
                  const wxColour &grid, int em)
{
    const int dot_radius = std::max(2, em_scaled(READOUT_DOT_RADIUS_EM, em));
    dc.SetPen(*wxTRANSPARENT_PEN);
    for (const ReadoutDot &dot : dots)
    {
        dc.SetBrush(wxBrush(dot.colour));
        dc.DrawCircle(dot.position, dot_radius);
    }

    int text_width = 0;
    int line_height = 0;
    for (const wxString &line : lines)
    {
        const wxSize extent = dc.GetTextExtent(line);
        text_width = std::max(text_width, extent.GetWidth());
        line_height = std::max(line_height, extent.GetHeight());
    }
    const int pad = em_scaled(READOUT_PAD_EM, em);
    const int box_width = text_width + 2 * pad;
    const int box_height = line_height * int(lines.size()) + 2 * pad;
    int x = guide_x + pad;
    if (x + box_width > plot.GetRight())
        x = guide_x - pad - box_width;
    x = std::max(plot.GetLeft(), x);
    const int y = std::clamp(pointer_y - box_height / 2, plot.GetTop(),
                             std::max(plot.GetTop(), plot.GetBottom() - box_height));
    dc.SetPen(wxPen(grid, 1));
    dc.SetBrush(wxBrush(background));
    dc.DrawRectangle(x, y, box_width, box_height);
    dc.SetTextForeground(label);
    for (size_t i = 0; i < lines.size(); ++i)
        dc.DrawText(lines[i], x + pad, y + pad + int(i) * line_height);
}

// The readout's first line: the hovered overhang
wxString readout_title(int percent)
{
    return wxString::Format("%d%% ", percent) + _L("overhang");
}

} // namespace

OverhangCurvePanel::OverhangCurvePanel(wxWindow *parent, ColourAccessor background, ColourAccessor label)
    : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE)
    , m_background(std::move(background))
    , m_label(std::move(label))
    , m_em(wxGetApp().em_unit())
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    // Width 1 so the graph never sets the group's width; it stretches to the group
    SetMinSize(wxSize(1, panel_height()));

    Bind(wxEVT_PAINT, &OverhangCurvePanel::on_paint, this);
    Bind(wxEVT_MOTION, &OverhangCurvePanel::on_motion, this);
    Bind(wxEVT_LEAVE_WINDOW, &OverhangCurvePanel::on_leave, this);
    Bind(wxEVT_SIZE,
         [this](wxSizeEvent &event)
         {
             event.Skip();
             Refresh();
         });
#if wxCHECK_VERSION(3, 1, 3)
    // The application's em unit follows the new scale once the top window has handled the change
    Bind(wxEVT_DPI_CHANGED,
         [this](wxDPIChangedEvent &event)
         {
             event.Skip();
             CallAfter([this]() { msw_rescale(); });
         });
#endif
}

void OverhangCurvePanel::set_model(const OverhangCurveModel &model, bool enabled)
{
    m_model = model;
    m_enabled = enabled;
    set_fan_mode(false);
    // A graph greyed while hovered drops its readout
    if (!m_enabled)
        m_hover_percent = -1;
    Refresh();
}

void OverhangCurvePanel::set_fan_model(const OverhangFanModel &model)
{
    set_fan_mode(true);
    m_fan_model = model;
    m_fan_off_text = overhang_fan_curve_off_text(model);
    m_enabled = m_fan_off_text.empty();
    if (!m_enabled)
        m_hover_percent = -1;
    Refresh();
}

void OverhangCurvePanel::msw_rescale()
{
    m_em = wxGetApp().em_unit();
    SetMinSize(wxSize(1, panel_height()));
    InvalidateBestSize();
    Refresh();
}

wxSize OverhangCurvePanel::DoGetBestSize() const
{
    return wxSize(1, panel_height());
}

void OverhangCurvePanel::set_fan_mode(bool fan_mode)
{
    if (m_fan_mode == fan_mode)
        return;
    m_fan_mode = fan_mode;
    // The height follows the mode; the surface lays out after it sets the model
    SetMinSize(wxSize(1, panel_height()));
    InvalidateBestSize();
}

int OverhangCurvePanel::panel_height() const
{
    // The one-curve fan graph has no legend; the speed legend keeps room for a second row
    if (m_fan_mode)
        return em_scaled(PLOT_BLOCK_EM, m_em);
    return em_scaled(PLOT_BLOCK_EM + LEGEND_EM + LEGEND_ROW_EM, m_em);
}

int OverhangCurvePanel::drawn_width() const
{
    return std::min(GetClientSize().GetWidth(), em_scaled(MAX_DRAWN_WIDTH_EM, m_em));
}

wxRect OverhangCurvePanel::plot_rect(wxDC &dc) const
{
    // Room on the left for the widest Y tick label, under the plot for the X tick labels; the axes carry no captions,
    // the hover readout names the values
    dc.SetFont(wxGetApp().small_font());
    const wxSize tick = dc.GetTextExtent("100%");
    const int left = tick.GetWidth() + em_scaled(0.6, m_em);
    const int top = em_scaled(0.6, m_em);
    const int right = drawn_width() - em_scaled(1., m_em);
    const int bottom = em_scaled(PLOT_BLOCK_EM, m_em) - (tick.GetHeight() + em_scaled(0.3, m_em));
    return wxRect(wxPoint(left, top), wxPoint(std::max(left + 1, right), std::max(top + 1, bottom)));
}

void OverhangCurvePanel::on_paint(wxPaintEvent &)
{
    wxAutoBufferedPaintDC paint_dc(this);
    wxGCDC dc(paint_dc);

    // The drawing is left-aligned and capped in width; the background is cleared over the whole panel
    const int width = drawn_width();
    const int em = m_em;
    // Every colour from the accessors at paint time: the window's own colours are whatever the last dark pass set
    const wxColour background = m_background ? m_background() : UIColors::ContentBackground();
    const wxColour label = m_label ? m_label() : UIColors::ContentForeground();
    const wxColour grid = UIColors::StaticBoxBorder();
    const wxColour disabled = UIColors::InputForegroundDisabled();

    dc.SetBackground(wxBrush(background));
    dc.Clear();

    const wxRect plot = plot_rect(dc);
    auto to_screen = [&plot](double percent, double fraction)
    {
        return plot_point(plot, percent, fraction);
    };

    // Grid and ticks every 25% on both axes
    dc.SetFont(wxGetApp().small_font());
    dc.SetTextForeground(label);
    dc.SetPen(wxPen(grid, 1));
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    const int tick_gap = em_scaled(0.3, em);
    for (int i = 0; i <= 4; ++i)
    {
        const wxString text = wxString::Format("%d%%", 25 * i);
        const wxSize extent = dc.GetTextExtent(text);

        const wxPoint x_at = to_screen(25. * i, 0.);
        dc.DrawLine(x_at.x, plot.GetTop(), x_at.x, plot.GetBottom());
        const int x_text = std::clamp(x_at.x - extent.GetWidth() / 2, 0, std::max(0, width - extent.GetWidth()));
        dc.DrawText(text, x_text, plot.GetBottom() + tick_gap);

        const wxPoint y_at = to_screen(0., 0.25 * i);
        dc.DrawLine(plot.GetLeft(), y_at.y, plot.GetRight(), y_at.y);
        dc.DrawText(text, plot.GetLeft() - tick_gap - extent.GetWidth(), y_at.y - extent.GetHeight() / 2);
    }

    // The hover guide under the curves; its dots and readout are drawn over them
    m_plot = plot;
    const bool hovered = m_hover_percent >= 0;
    const int guide_x = to_screen(m_hover_percent, 0.).x;
    std::vector<ReadoutDot> readout_dots;
    std::vector<wxString> readout_lines;
    if (hovered)
    {
        dc.SetPen(wxPen(grid, 1, wxPENSTYLE_SHORT_DASH));
        dc.DrawLine(guide_x, plot.GetTop(), guide_x, plot.GetBottom());
        readout_lines.push_back(readout_title(m_hover_percent));
    }

    const int line_width = std::max(2, em / 5);
    const int radius = std::max(2, em_scaled(POINT_RADIUS_EM, em));
    const int legend_center = em_scaled(PLOT_BLOCK_EM + LEGEND_EM / 2., em);

    if (m_fan_mode)
    {
        paint_fan_curve(dc, plot, background, label, grid, disabled, line_width, radius);
        const wxColour fan_colour = m_enabled ? UIColors::AccentPrimary() : disabled;
        dc.SetFont(wxGetApp().normal_font());
        if (!m_enabled)
            draw_note(dc, plot, wrap_text(dc, m_fan_off_text, std::max(1, plot.GetWidth() - 2 * em_scaled(0.4, em))),
                      background, label, em);
        if (hovered)
        {
            const OverhangFanModel &fan_model = m_fan_model;
            if (fan_model.line.size() == FAN_LINE_SAMPLES)
            {
                // The drawn line's own sample, so the dot sits on the curve and the number is what the engine requests
                const int fan = fan_model.line[size_t(m_hover_percent)];
                readout_dots.push_back({to_screen(m_hover_percent, std::clamp(fan, 0, 100) / 100.), fan_colour});
                readout_lines.push_back(_L("Fan") + ": " + wxString::Format("%d%%", fan));
                // Under automatic cooling the printed fan is the higher of this value and the layer's fan, which is 0
                // on a slow layer and within band_low to band_high on a short one: say on which layers this value holds
                if (fan_model.floor == OverhangFanModel::Floor::LayerFan)
                {
                    if (fan >= fan_model.band_high)
                        readout_lines.push_back(_L("on every layer"));
                    else if (fan >= fan_model.band_low)
                        readout_lines.push_back(
                            format_wxstr(_L("at least; up to %1%%% on a short layer"), fan_model.band_high));
                    else
                        readout_lines.push_back(
                            format_wxstr(_L("on a slow layer; auto cooling takes over on a short one (%1% to %2%%%)"),
                                         fan_model.band_low, fan_model.band_high));
                }
            }
            draw_readout(dc, plot, guide_x, m_hover_y, readout_dots, readout_lines, background, label, grid, em);
        }
        return;
    }

    // The two curves, perimeters under external perimeters, each relative to its own printed 0% point
    struct DrawnKind
    {
        const OverhangCurveKind *kind;
        wxColour accent;
        wxString name;
    };
    const DrawnKind kinds[2] = {{&m_model.inner, UIColors::AccentPrimary(), _L("Perimeters")},
                                {&m_model.external, UIColors::AccentSecondary(), _L("External perimeters")}};
    for (const DrawnKind &drawn : kinds)
    {
        const OverhangCurveKind &kind = *drawn.kind;
        if (kind.printed_anchor <= 0 || kind.line.empty())
            continue;
        // Each kind keeps its own colour so it stays identifiable; the warning line below the bands says when a
        // curve is out of order
        const wxColour colour = m_enabled ? drawn.accent : disabled;

        std::vector<wxPoint> line;
        line.reserve(kind.line.size());
        for (size_t i = 0; i < kind.line.size(); ++i)
            line.push_back(to_screen(double(i * LINE_STEP_PERCENT), kind.line[i] / kind.printed_anchor));
        dc.SetPen(wxPen(colour, line_width));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawLines(int(line.size()), line.data());

        // A typed band filled; a dropped band and a band capped at the wall's speed hollow
        for (const OverhangCurveModelPoint &point : kind.points)
        {
            if (point.overhang_percent <= 0)
                continue;
            const wxPoint at = to_screen(point.overhang_percent, point.speed / kind.printed_anchor);
            const bool hollow = point.dropped || point.capped;
            dc.SetPen(wxPen(colour, std::max(1, line_width / 2 + 1)));
            dc.SetBrush(wxBrush(hollow ? background : colour));
            dc.DrawCircle(at, radius);
        }

        // The printed speed at the hovered overhang and its share of the printed 0% point, and why the line is held at
        // that point where a band typed above the wall's speed holds it there
        if (hovered)
        {
            const double speed = line_value_at(kind.line, m_hover_percent);
            readout_dots.push_back({to_screen(m_hover_percent, speed / kind.printed_anchor), colour});
            wxString readout = drawn.name + ": " +
                               wxString::Format("%ld mm/s (%ld%%)", std::lround(speed),
                                                std::lround(100. * speed / kind.printed_anchor));
            if (capped_at_wall_speed(kind, m_hover_percent, speed))
                readout += " " + _L("capped at wall speed");
            readout_lines.push_back(readout);
        }
    }

    // Toggle off: the curves stay greyed in place under a line saying why
    dc.SetFont(wxGetApp().normal_font());
    if (!m_enabled)
        draw_note(dc, plot, {_L("Dynamic overhang speeds are off")}, background, label, em);
    if (hovered)
        draw_readout(dc, plot, guide_x, m_hover_y, readout_dots, readout_lines, background, label, grid, em);

    // The legend under the plot, centred; the hollow point names the drawn bands capped at the wall's speed
    std::vector<LegendEntry> entries;
    bool any_capped = false;
    for (const DrawnKind &drawn : kinds)
    {
        entries.push_back({m_enabled ? drawn.accent : disabled, drawn.name});
        const OverhangCurveKind &kind = *drawn.kind;
        if (kind.printed_anchor <= 0 || kind.line.empty())
            continue;
        for (const OverhangCurveModelPoint &point : kind.points)
            if (point.capped && point.overhang_percent > 0)
                any_capped = true;
    }
    if (any_capped)
        entries.push_back({m_enabled ? label : disabled, _L("capped at wall speed"), true});
    draw_legend(dc, entries, width, em, background, label, line_width, radius, legend_center, 2);
}

void OverhangCurvePanel::paint_fan_curve(wxDC &dc, const wxRect &plot, const wxColour &background,
                                         const wxColour &label, const wxColour &grid, const wxColour &disabled,
                                         int line_width, int radius)
{
    const OverhangFanModel &fan = m_fan_model;
    if (fan.points.size() != 5 || fan.line.size() != FAN_LINE_SAMPLES)
        return;
    const int em = m_em;
    const wxColour colour = m_enabled ? UIColors::AccentPrimary() : disabled;
    const wxColour text_colour = m_enabled ? label : disabled;
    auto fraction = [](int percent)
    {
        return std::clamp(percent, 0, 100) / 100.;
    };
    auto to_screen = [&plot](double percent, double at)
    {
        return plot_point(plot, percent, at);
    };
    const int plot_left = to_screen(0., 0.).x;
    const int plot_right = to_screen(100., 0.).x;
    const bool layer_fan = fan.floor == OverhangFanModel::Floor::LayerFan;

    // Under automatic cooling the layer's fan, when it is not 0, lies somewhere in this range: filled a shade off the
    // background, the grid redrawn over the fill, dashed at both edges
    const int band_top = to_screen(0., fraction(fan.band_high)).y;
    const int band_bottom = to_screen(0., fraction(fan.band_low)).y;
    if (layer_fan)
    {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(mix_colour(background, text_colour, FAN_BAND_SHADE)));
        dc.DrawRectangle(plot_left, band_top, plot_right - plot_left, band_bottom - band_top);
        dc.SetPen(wxPen(grid, 1));
        for (int i = 0; i <= 4; ++i)
        {
            const int x = to_screen(25. * i, 0.).x;
            dc.DrawLine(x, band_top, x, band_bottom);
            const int y = to_screen(0., 0.25 * i).y;
            if (y > band_top && y < band_bottom)
                dc.DrawLine(plot.GetLeft(), y, plot.GetRight(), y);
        }
        dc.SetPen(wxPen(grid, 1, wxPENSTYLE_SHORT_DASH));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawLine(plot_left, band_top, plot_right, band_top);
        dc.DrawLine(plot_left, band_bottom, plot_right, band_bottom);
    }

    // The floor line, dashed across the plot: with automatic cooling off the one floor; under automatic cooling with the
    // fan not always on the 0 a slow layer's fan drops to (with the fan always on the range's lower edge is the floor)
    const bool floor_line = !layer_fan || !fan.fan_always_on;
    const int floor_y = to_screen(0., fraction(fan.floor_low)).y;
    if (floor_line)
    {
        dc.SetPen(wxPen(text_colour, 1, wxPENSTYLE_SHORT_DASH));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawLine(plot_left, floor_y, plot_right, floor_y);
    }

    // The engine's request at every whole percent, raised to the floor; its quantum shows as small steps
    std::vector<wxPoint> line;
    line.reserve(fan.line.size());
    for (size_t i = 0; i < fan.line.size(); ++i)
        line.push_back(to_screen(double(i), fraction(fan.line[i])));
    dc.SetPen(wxPen(colour, line_width));
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    dc.DrawLines(int(line.size()), line.data());

    // A typed band filled; the 0% point (the layer's own fan) and a band raised to the floor hollow
    for (const OverhangFanModelPoint &point : fan.points)
    {
        const wxPoint at = to_screen(point.overhang_percent, fraction(point.printed));
        dc.SetPen(wxPen(colour, std::max(1, line_width / 2 + 1)));
        dc.SetBrush(wxBrush(point.floored ? background : colour));
        dc.DrawCircle(at, radius);
    }

    // The labels at the right of the plot, in the small font
    dc.SetFont(wxGetApp().small_font());
    dc.SetTextForeground(text_colour);
    const int gap = em_scaled(0.3, em);
    auto label_at = [&](const wxString &text, int top)
    {
        const wxSize extent = dc.GetTextExtent(text);
        const int x = std::max(plot.GetLeft() + gap, plot.GetRight() - gap - extent.GetWidth());
        return wxRect(x, top, extent.GetWidth(), extent.GetHeight());
    };
    auto inside_plot = [&plot](const wxRect &rect)
    {
        return rect.GetTop() >= plot.GetTop() && rect.GetBottom() <= plot.GetBottom();
    };

    // The floor's label under its edge where it fits, else above it, the bands usually being above it: the fan off
    // when the floor is 0 (with the fan not always on, under either cooling state), else the floor's value; under
    // automatic cooling with the fan always on the range's lower edge is the floor
    const bool floor_labelled = floor_line || fan.fan_always_on;
    wxRect floor_label;
    if (floor_labelled)
    {
        const wxString floor_text = fan.fan_always_on ? format_wxstr(_L("floor: %1%%%"), fan.floor_low)
                                                      : _L("floor: fan off");
        const int edge_y = floor_line ? floor_y : band_bottom;
        floor_label = label_at(floor_text, edge_y + gap);
        if (!inside_plot(floor_label))
            floor_label = label_at(floor_text, edge_y - gap - floor_label.GetHeight());
        dc.DrawText(floor_text, floor_label.GetTopLeft());
    }

    // The range's label, naming its two edges (one value when they meet), above its upper edge where that fits, else
    // below its lower edge, else inside under the upper edge; a place that overlaps the floor's label is passed over
    // while another fits
    if (layer_fan)
    {
        const wxString band_text = fan.band_low == fan.band_high
                                       ? format_wxstr(_L("auto cooling: %1%%%"), fan.band_low)
                                       : format_wxstr(_L("auto cooling: %1% to %2%%%"), fan.band_low, fan.band_high);
        const int height = dc.GetTextExtent(band_text).GetHeight();
        const wxRect candidates[3] = {label_at(band_text, band_top - gap - height),
                                      label_at(band_text, band_bottom + gap), label_at(band_text, band_top + gap)};
        const wxRect *chosen = nullptr;
        for (const wxRect &candidate : candidates)
            if (inside_plot(candidate) && !(floor_labelled && candidate.Intersects(floor_label)))
            {
                chosen = &candidate;
                break;
            }
        if (chosen == nullptr)
            for (const wxRect &candidate : candidates)
                if (inside_plot(candidate))
                {
                    chosen = &candidate;
                    break;
                }
        if (chosen == nullptr)
            chosen = &candidates[2];
        dc.DrawText(band_text, chosen->GetTopLeft());
    }
}

void OverhangCurvePanel::on_motion(wxMouseEvent &event)
{
    event.Skip();
    const wxPoint at = event.GetPosition();
    // The plot spans the same pixels plot_point maps 0 to 100% onto. A greyed graph (its bands do not print) has no
    // readout: the note over the plot says why.
    const bool inside = m_enabled && m_plot.GetWidth() > 0 && at.x >= m_plot.GetLeft() &&
                        at.x <= m_plot.GetLeft() + m_plot.GetWidth() && at.y >= m_plot.GetTop() &&
                        at.y <= m_plot.GetBottom();
    const int percent = inside
                            ? std::clamp(int(std::lround(100. * (at.x - m_plot.GetLeft()) / m_plot.GetWidth())), 0, 100)
                            : -1;
    // Repaint only when the readout changes, not on every pixel
    if (percent == m_hover_percent)
        return;
    m_hover_percent = percent;
    m_hover_y = at.y;
    Refresh();
}

void OverhangCurvePanel::on_leave(wxMouseEvent &event)
{
    event.Skip();
    if (m_hover_percent < 0)
        return;
    m_hover_percent = -1;
    Refresh();
}

} // namespace DSKY
