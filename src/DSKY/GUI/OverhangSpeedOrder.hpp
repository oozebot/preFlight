///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <vector>

#include <wx/string.h>
#include <wx/weakref.h>
#include <wx/window.h>

namespace Luminary
{
class DynamicPrintConfig;
class PresetBundle;
struct SettingRow;
} // namespace Luminary

namespace DSKY
{

class ogStaticText;

// One point of an overhang speed curve as a nominal wall prints it
struct OverhangCurveModelPoint
{
    int overhang_percent{0};
    // mm/s after the volumetric cap, never above the printed 0% point
    double speed{0.};
    // A band at 0, left out of the curve; its speed is what its neighbours interpolate to
    bool dropped{false};
    // A band typed above the wall's speed, printed at the wall's speed
    bool capped{false};
    // The band as its field holds it ("55%", "40 mm/s"); empty for the 0% point
    wxString typed;
};

// The overhang speed curve of one wall kind (perimeters or external perimeters) on a wall of the print's layer
// height, computed with the engine's own functions
struct OverhangCurveKind
{
    // The typed wall speed, mm/s; 0 when the wall is left to the flow
    double wall_speed{0.};
    // The 0% point as it prints (the anchor after the volumetric cap); 0 when no wall speed can be worked out
    double printed_anchor{0.};
    // What a percentage band is of, after the volumetric cap
    double reference{0.};
    // The points at 0, 25, 50, 75 and 100% overhang
    std::vector<OverhangCurveModelPoint> points;
    // The printed speed every 2% overhang, from 0 to 100%
    std::vector<double> line;
    // A later point prints faster than an earlier one
    bool out_of_order{false};
};

// The two overhang speed curves of the edited presets and the footnote that explains their wall speed
struct OverhangCurveModel
{
    enum class Footnote
    {
        None,
        // Auto speed, or a wall speed at 0: the wall speed comes from the maximum flow
        FromFlow,
        // A typed wall speed is above what the maximum flow allows for the overhang bead
        CappedByFlow,
        // No wall speed can be worked out for a kind
        NotSet,
    };

    bool enabled{false};
    bool auto_speed{false};
    double layer_height{0.};
    OverhangCurveKind inner;
    OverhangCurveKind external;
    Footnote footnote{Footnote::None};
};

// The curves from a complete config (print, filament and printer); the high-flow overrides are resolved on a copy as
// the engine resolves them, and the extruder is the perimeter extruder's. A config lacking keys reads their defaults.
OverhangCurveModel overhang_curve_model(const Luminary::DynamicPrintConfig &full_config);
// The curves from the three edited presets
OverhangCurveModel overhang_curve_model(const Luminary::PresetBundle &bundle);

// One point of the dynamic fan curve
struct OverhangFanModelPoint
{
    int overhang_percent{0};
    // The fan percent its field holds; the 0% point carries 0, which stands for the layer's own fan
    int typed{0};
    // The fan percent drawn: a band below `floor_low` prints at it, and the 0% point is drawn there; a value above 0
    // and below `lowest_speed` is drawn at `lowest_speed`
    int printed{0};
    // A point raised to `floor_low` or to `lowest_speed`
    bool floored{false};
};

// The dynamic fan curve of the edited filament preset, with the cooling state that decides its floor
struct OverhangFanModel
{
    enum class Floor
    {
        // Automatic cooling: no request prints below the layer's own fan, which varies with the layer time
        LayerFan,
        // Automatic cooling off, the fan always on: the minimum fan speed
        MinimumFan,
        // Automatic cooling off, the fan not always on: 0
        FanOff,
    };

    bool enabled{false};
    // Manual fan controls set the fan per feature, and no dynamic fan request is emitted
    bool manual_fan{false};
    bool cooling{false};
    bool fan_always_on{false};
    int min_fan_speed{0};
    int max_fan_speed{0};
    Floor floor{Floor::FanOff};
    // The printer fan's lowest running speed on the extruder the filament is installed on: every fan value above 0 and
    // below it prints at it, 0 stays 0; 0 raises nothing
    int lowest_speed{0};
    // The lowest fan the cooling buffer prints in either cooling state: the minimum fan with the fan always on, else 0;
    // raised to `lowest_speed` when above 0
    int floor_low{0};
    // Under automatic cooling the layer's own fan is 0 (always-on off, a slow layer) or within band_low to band_high;
    // the range stands for the fan running, so both are at least `lowest_speed`
    int band_low{0};
    int band_high{0};
    // The points at 0, 25, 50, 75 and 100% overhang
    std::vector<OverhangFanModelPoint> points;
    // The fan percent the engine requests at every whole percent overhang from 0 to 100, raised to `floor_low`, and a
    // value above 0 to `lowest_speed`
    std::vector<int> line;
};

// The fan curve from a filament preset's config: its first value of each key, as the preset is edited one extruder at
// a time. A config lacking keys reads their defaults. `lowest_speed` is the printer fan's lowest running speed, in
// percent, on the extruder the filament is installed on.
OverhangFanModel overhang_fan_model(const Luminary::DynamicPrintConfig &filament_config, int lowest_speed);
// The fan curve of the edited filament preset
OverhangFanModel overhang_fan_model(const Luminary::PresetBundle &bundle, int lowest_speed);
// The edited printer preset's lowest running fan speed for one extruder (0-based, clamped to the printer's extruders);
// 0 when the preset lacks the key
int printer_fan_lowest_speed(const Luminary::PresetBundle &bundle, int extruder);

// Empty while the bands print; otherwise why they do not: the band rows' rule reason under manual fan controls, or the
// toggle off
wxString overhang_fan_curve_off_text(const OverhangFanModel &model);

// The warning under the Dynamic overhang speeds group: one sentence whenever either curve (perimeters, external
// perimeters) has printed speeds that rise as the overhang grows. Empty while dynamic overhang speeds are off or no
// curve is out of order.
wxString overhang_speed_order_warning_text(const OverhangCurveModel &model);
wxString overhang_speed_order_warning_text(const Luminary::DynamicPrintConfig &config);

// The line under the graph naming the wall speeds the curves are relative to, when they are not the typed ones
wxString overhang_curve_footnote_text(const OverhangCurveModel &model);

// The print rows of the Overhang speed group on one surface: the Settings page's (by its page) or the sidebar's (by
// its sidebar page), in the table's order
std::vector<const Luminary::SettingRow *> overhang_speed_group_rows(bool sidebar);

// True for the row a surface places the warning after: the last print row of the Overhang speed group by the
// surface's own order
bool is_last_overhang_speed_row(const Luminary::SettingRow &row, bool sidebar);

// A wrapped text line of the Dynamic overhang speeds group on one surface (the order warning, the graph's footnote):
// its label, built with the surface's page, and the text the label was last given. The weak reference clears when the
// page's windows are destroyed.
class OverhangGroupTextLine
{
public:
    // A warning line is drawn in the warning colour; any other line keeps the surface's label colour
    explicit OverhangGroupTextLine(bool warning) : m_warning(warning) {}

    // A new label: hidden, with no text yet
    void attach(ogStaticText *label);
    ogStaticText *label() const;
    // The text, the warning colour for a warning line (a theme or dark pass resets a label's colour) and the shown
    // state: shown while it has a text and `group_shown`. True when the text or the shown state changed, so the
    // surface lays out again.
    bool update(const wxString &text, bool group_shown);

private:
    bool m_warning;
    wxWeakRef<wxWindow> m_label;
    wxString m_text;
};

} // namespace DSKY
