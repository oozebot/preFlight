///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "OverhangSpeedOrder.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <string>
#include <string_view>

#include <wx/numformatter.h>

#include "Field.hpp"
#include "I18N.hpp"
#include "OptionsGroup.hpp"
#include "ThemePalette.hpp"
#include "format.hpp"
#include "luminary/analysis/extrusion_annotation/ExtrusionProcessor.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/filament_overrides/HighFlowOverrides.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/gcode/emit/OverhangRoles.hpp"
#include "luminary/gcode/emit/SpeedLimits.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"

namespace DSKY
{

using namespace Luminary;

namespace
{

constexpr std::string_view OVERHANG_SPEED_GROUP = "Dynamic overhang speeds";

// Speeds that resolve to the same value never read as rising
constexpr double SPEED_EPSILON = 1e-3;
// A printed wall speed this close to the typed one needs no footnote
constexpr double FOOTNOTE_TOLERANCE = 0.5;
// The drawn line's sampling step, in % overhang
constexpr int LINE_STEP_PERCENT = 2;

// What every point of both curves shares: the perimeter extruder's limits and the overhang piece's bead
struct CurveInputs
{
    float nozzle{0.f};
    float layer_height{0.f};
    double max_volumetric_flow{0.};
    double max_print_speed{0.};
    double piece_mm3_per_mm{0.};
};

wxString typed_band_text(const ConfigOptionFloatOrPercent &band)
{
    return band.percent ? double_to_string(band.value, 2) + "%" : double_to_string(band.value, 2) + " mm/s";
}

// One kind's curve for a wall printed over air on a nominal layer, step for step as GCodeGenerator::_extrude computes
// it: the anchor from the wall's own bead, the band reference from the overhang piece's bead, the volumetric cap on
// the reference, then the curve clamped at the anchor and capped again as the path's final speed is
OverhangCurveKind resolve_curve_kind(const FullPrintConfig &config, bool external, const CurveInputs &in)
{
    OverhangCurveKind kind;
    const ExtrusionRole role = external
                                   ? ExtrusionRole(ExtrusionRole::OverhangPerimeter | ExtrusionRoleModifier::External)
                                   : ExtrusionRole(ExtrusionRole::OverhangPerimeter);
    kind.wall_speed = external ? config.external_perimeter_speed.get_abs_value(config.perimeter_speed.value)
                               : config.perimeter_speed.value;

    OverhangCurveAnchorInput anchor_input;
    anchor_input.max_volumetric_flow = in.max_volumetric_flow;
    anchor_input.max_print_speed = in.max_print_speed;
    anchor_input.wall_mm3_per_mm = overhang_wall_mm3_per_mm(config, external, in.nozzle, in.layer_height, false);
    if (anchor_input.wall_mm3_per_mm <= 0)
    {
        // The configured wall width makes no bead at this layer height: the engine uses the path's own
        DBG_COUNT_LOAD("GUI_OVERHANG_CURVE_WALL_BEAD_FALLBACK");
        anchor_input.wall_mm3_per_mm = in.piece_mm3_per_mm;
    }
    const double anchor = overhang_curve_anchor(config, role, anchor_input);

    const ExtrusionProcessor::OverhangBandReference band_reference = ExtrusionProcessor::overhang_band_reference(
        config, role, in.max_volumetric_flow, in.max_print_speed, in.piece_mm3_per_mm);
    // The path's final cap counts as automatic when its own speed (the flat overhang speed, else the wall's) is 0
    // or a percentage of the automatic speed
    const OverhangRoleSpeed flat_overhang = overhang_role_speed(config, role, band_reference, in.max_volumetric_flow);
    const bool anchor_automatic = flat_overhang.speed == 0 || flat_overhang.percent_of_auto;
    kind.reference = volumetric_speed_cap(band_reference.speed, in.max_volumetric_flow, in.piece_mm3_per_mm,
                                          in.max_print_speed, band_reference.automatic);
    kind.printed_anchor = std::max(0., volumetric_speed_cap(anchor, in.max_volumetric_flow, in.piece_mm3_per_mm,
                                                            in.max_print_speed, anchor_automatic));
    if (anchor <= 0)
        kind.printed_anchor = 0.;

    auto printed = [&](double speed)
    {
        const double capped = volumetric_speed_cap(std::min(speed, anchor), in.max_volumetric_flow, in.piece_mm3_per_mm,
                                                   in.max_print_speed, anchor_automatic);
        return std::min(capped, kind.printed_anchor);
    };

    const std::vector<ExtrusionProcessor::OverhangCurvePoint> points =
        ExtrusionProcessor::overhang_speed_curve(config, external, float(kind.reference), float(anchor));
    // The band options from a quarter to full overhang, as overhang_speed_curve() reads them
    const ConfigOptionFloatOrPercent *bands[4] = {
        external ? &config.external_overhang_speed_3 : &config.overhang_speed_3,
        external ? &config.external_overhang_speed_2 : &config.overhang_speed_2,
        external ? &config.external_overhang_speed_1 : &config.overhang_speed_1,
        external ? &config.external_overhang_speed_0 : &config.overhang_speed_0};
    kind.points.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i)
    {
        OverhangCurveModelPoint point;
        point.overhang_percent = points[i].overhang_percent;
        point.speed = printed(points[i].speed);
        point.dropped = points[i].dropped;
        point.capped = i > 0 && !point.dropped && points[i].speed > anchor + SPEED_EPSILON;
        if (i > 0 && i <= 4)
            point.typed = typed_band_text(*bands[i - 1]);
        kind.points.push_back(point);
    }

    kind.line.reserve(100 / LINE_STEP_PERCENT + 1);
    for (int percent = 0; percent <= 100; percent += LINE_STEP_PERCENT)
        kind.line.push_back(printed(ExtrusionProcessor::interpolate_overhang_speed(points, float(percent))));

    // A dropped band takes its neighbours' interpolation and never rises on its own
    if (kind.printed_anchor > 0)
    {
        double slowest = std::numeric_limits<double>::max();
        for (const OverhangCurveModelPoint &point : kind.points)
        {
            if (point.dropped)
                continue;
            if (point.speed > slowest + SPEED_EPSILON)
            {
                kind.out_of_order = true;
                break;
            }
            slowest = std::min(slowest, point.speed);
        }
    }
    return kind;
}

OverhangCurveModel::Footnote curve_footnote(const OverhangCurveModel &model)
{
    if (model.inner.printed_anchor <= 0 || model.external.printed_anchor <= 0)
        return OverhangCurveModel::Footnote::NotSet;
    if (model.auto_speed || model.inner.wall_speed <= 0 || model.external.wall_speed <= 0)
        return OverhangCurveModel::Footnote::FromFlow;
    if (std::abs(model.inner.printed_anchor - model.inner.wall_speed) > FOOTNOTE_TOLERANCE ||
        std::abs(model.external.printed_anchor - model.external.wall_speed) > FOOTNOTE_TOLERANCE)
        return OverhangCurveModel::Footnote::CappedByFlow;
    return OverhangCurveModel::Footnote::None;
}

} // namespace

OverhangCurveModel overhang_curve_model(const DynamicPrintConfig &full_config)
{
    try
    {
        // The engine reads the high-flow values on a high-flow extruder; a preset keeps the standard ones
        DynamicPrintConfig resolved = full_config;
        resolve_high_flow_overrides_into(resolved);
        FullPrintConfig config;
        config.apply(resolved, true);

        OverhangCurveModel model;
        model.enabled = config.enable_dynamic_overhang_speeds.value;
        model.auto_speed = config.auto_speed.value;
        model.layer_height = config.layer_height.value;

        // perimeter_extruder is 1-based; 0 (an object's default) is the first extruder
        const int extruder = std::max(0, config.perimeter_extruder.value - 1);
        CurveInputs inputs;
        inputs.nozzle = float(config.nozzle_diameter.get_at(extruder));
        inputs.layer_height = float(model.layer_height);
        inputs.max_volumetric_flow = region_max_volumetric_flow(config, extruder);
        inputs.max_print_speed = effective_max_print_speed(config, extruder);
        inputs.piece_mm3_per_mm = overhang_piece_mm3_per_mm(config, inputs.nozzle, inputs.layer_height);
        if (inputs.piece_mm3_per_mm <= 0)
        {
            // The bridge width or the inner width makes no bead at this layer height: the wall's own bead stands in
            DBG_COUNT_LOAD("GUI_OVERHANG_CURVE_PIECE_BEAD_FALLBACK");
            inputs.piece_mm3_per_mm = overhang_wall_mm3_per_mm(config, false, inputs.nozzle, inputs.layer_height,
                                                               false);
        }

        model.inner = resolve_curve_kind(config, false, inputs);
        model.external = resolve_curve_kind(config, true, inputs);
        model.footnote = curve_footnote(model);
        return model;
    }
    catch (const std::exception &)
    {
        // A config the engine's functions cannot read draws no curve and gives no warning
        DBG_COUNT_LOAD("GUI_OVERHANG_CURVE_MODEL_FAILED");
        return OverhangCurveModel();
    }
}

OverhangCurveModel overhang_curve_model(const PresetBundle &bundle)
{
    try
    {
        return overhang_curve_model(bundle.full_config());
    }
    catch (const std::exception &)
    {
        DBG_COUNT_LOAD("GUI_OVERHANG_CURVE_MODEL_FAILED");
        return OverhangCurveModel();
    }
}

OverhangFanModel overhang_fan_model(const DynamicPrintConfig &filament_config, int lowest_speed)
{
    try
    {
        FullPrintConfig config;
        config.apply(filament_config, true);

        OverhangFanModel model;
        model.lowest_speed = std::clamp(lowest_speed, 0, 100);
        // The cooling buffer writes a fan value above 0 and below the lowest running speed at that speed; 0 stays off
        auto raised = [&model](int speed)
        {
            return speed > 0 && speed < model.lowest_speed ? model.lowest_speed : speed;
        };
        model.enabled = config.enable_dynamic_fan_speeds.get_at(0);
        model.manual_fan = config.enable_manual_fan_speeds.get_at(0);
        model.cooling = config.cooling.get_at(0);
        model.fan_always_on = config.fan_always_on.get_at(0);
        model.min_fan_speed = std::clamp(config.min_fan_speed.get_at(0), 0, 100);
        model.max_fan_speed = std::clamp(config.max_fan_speed.get_at(0), 0, 100);
        if (model.cooling)
            model.floor = OverhangFanModel::Floor::LayerFan;
        else
            model.floor = model.fan_always_on ? OverhangFanModel::Floor::MinimumFan : OverhangFanModel::Floor::FanOff;
        // The cooling buffer's base fan, below which nothing prints under either cooling state
        model.floor_low = raised(model.fan_always_on ? model.min_fan_speed : 0);
        // The range the layer's fan takes when it is not 0; a maximum typed below the minimum leaves one value. The fan
        // running never prints below the lowest running speed, so the range starts there even at an Auto min of 0
        model.band_low = std::max(model.min_fan_speed, model.lowest_speed);
        model.band_high = std::max(model.band_low, raised(std::max(model.min_fan_speed, model.max_fan_speed)));

        // The engine's own points at index 0, the one extruder a filament preset holds
        const auto points = ExtrusionProcessor::overhang_fan_curve(config, 0);
        model.points.reserve(points.size());
        for (size_t i = 0; i < points.size(); ++i)
        {
            OverhangFanModelPoint point;
            point.overhang_percent = points[i].overhang_percent;
            point.typed = points[i].fan_speed;
            point.printed = std::clamp(point.typed, 0, 100);
            if (i == 0)
            {
                // The 0% point is the layer's own fan, drawn at the floor
                point.printed = model.floor_low;
                point.floored = true;
            }
            else if (point.printed < model.floor_low)
            {
                // A band below the floor prints at it
                point.printed = model.floor_low;
                point.floored = true;
            }
            else if (point.printed > 0 && point.printed < model.lowest_speed)
            {
                // A band below the lowest running speed prints at it
                point.printed = model.lowest_speed;
                point.floored = true;
            }
            model.points.push_back(point);
        }

        // The engine's request at each whole percent, raised to the floor and to the lowest running speed as the
        // cooling buffer raises it
        model.line.reserve(101);
        for (int percent = 0; percent <= 100; ++percent)
        {
            const int request = int(std::lround(ExtrusionProcessor::interpolate_overhang_fan(points, float(percent))));
            model.line.push_back(raised(std::clamp(request, model.floor_low, 100)));
        }
        return model;
    }
    catch (const std::exception &)
    {
        // A config the engine's function cannot read draws no curve
        DBG_COUNT_LOAD("GUI_OVERHANG_FAN_MODEL_FAILED");
        return OverhangFanModel();
    }
}

OverhangFanModel overhang_fan_model(const PresetBundle &bundle, int lowest_speed)
{
    return overhang_fan_model(bundle.filaments.get_edited_preset().config, lowest_speed);
}

int printer_fan_lowest_speed(const PresetBundle &bundle, int extruder)
{
    const auto *speeds = bundle.printers.get_edited_preset().config.option<ConfigOptionInts>("fan_lowest_speed");
    if (speeds == nullptr || speeds->values.empty())
        return 0;
    const size_t index = std::min(size_t(std::max(0, extruder)), speeds->values.size() - 1);
    return speeds->values[index];
}

wxString overhang_fan_curve_off_text(const OverhangFanModel &model)
{
    if (model.manual_fan)
    {
        // The band rows' own rule names why they do nothing
        const SettingRow *row = find_setting_row("overhang_fan_speed_0");
        const ToggleRule *rule = row != nullptr && row->toggle_rule != nullptr ? find_toggle_rule(row->toggle_rule)
                                                                               : nullptr;
        if (rule != nullptr && rule->reason != nullptr)
            return _(rule->reason);
        DBG_COUNT_LOAD("GUI_OVERHANG_FAN_RULE_MISSING");
        return _L("Dynamic fan speeds are off");
    }
    if (!model.enabled)
        return _L("Dynamic fan speeds are off");
    return wxString();
}

wxString overhang_speed_order_warning_text(const OverhangCurveModel &model)
{
    if (!model.enabled)
        return wxString();
    // One sentence covers either curve or both
    if (model.inner.out_of_order || model.external.out_of_order)
        return _L("One or more overhang speeds get faster as the overhang grows. Overhangs usually print slower the "
                  "more they overhang.");
    return wxString();
}

wxString overhang_speed_order_warning_text(const DynamicPrintConfig &config)
{
    return overhang_speed_order_warning_text(overhang_curve_model(config));
}

wxString overhang_curve_footnote_text(const OverhangCurveModel &model)
{
    const wxString layer_height = wxNumberFormatter::ToString(model.layer_height, 2, wxNumberFormatter::Style_None);
    const int inner = int(std::lround(model.inner.printed_anchor));
    const int external = int(std::lround(model.external.printed_anchor));
    switch (model.footnote)
    {
    case OverhangCurveModel::Footnote::NotSet:
        return _L("Wall speed is not set.");
    case OverhangCurveModel::Footnote::FromFlow:
        return format_wxstr(_L("Wall speed at %1% mm layers: perimeters %2% mm/s, external %3% mm/s (from the "
                               "filament's maximum flow)."),
                            layer_height, inner, external);
    case OverhangCurveModel::Footnote::CappedByFlow:
        return format_wxstr(_L("Wall speed at %1% mm layers: perimeters %2% mm/s, external %3% mm/s (capped by the "
                               "filament's maximum flow)."),
                            layer_height, inner, external);
    case OverhangCurveModel::Footnote::None:
        break;
    }
    return wxString();
}

std::vector<const SettingRow *> overhang_speed_group_rows(bool sidebar)
{
    std::vector<const SettingRow *> rows;
    for (const SettingRow &row : setting_rows())
    {
        if ((row.presets & SettingPresetPrint) == 0 || row.group == nullptr || row.group != OVERHANG_SPEED_GROUP)
            continue;
        if (sidebar ? (row.sidebar_page == nullptr || row.sidebar_order < 0) : row.page == nullptr)
            continue;
        rows.push_back(&row);
    }
    return rows;
}

bool is_last_overhang_speed_row(const SettingRow &row, bool sidebar)
{
    if (row.group == nullptr || row.group != OVERHANG_SPEED_GROUP)
        return false;
    // The surfaces build a page's rows stably sorted by their order, so the last of the highest order is built last
    const SettingRow *last = nullptr;
    for (const SettingRow *candidate : overhang_speed_group_rows(sidebar))
    {
        const bool same_page = sidebar ? std::string_view(candidate->sidebar_page) ==
                                             std::string_view(row.sidebar_page != nullptr ? row.sidebar_page : "")
                                       : std::string_view(candidate->page) ==
                                             std::string_view(row.page != nullptr ? row.page : "");
        if (!same_page)
            continue;
        const int order = sidebar ? candidate->sidebar_order : candidate->order;
        const int last_order = last == nullptr ? 0 : (sidebar ? last->sidebar_order : last->order);
        if (last == nullptr || order >= last_order)
            last = candidate;
    }
    return last == &row;
}

void OverhangGroupTextLine::attach(ogStaticText *label)
{
    m_label = label;
    m_text.clear();
    if (label == nullptr)
        return;
    if (m_warning)
        label->SetForegroundColour(active_palette().warning);
    label->Hide();
}

ogStaticText *OverhangGroupTextLine::label() const
{
    return static_cast<ogStaticText *>(m_label.get());
}

bool OverhangGroupTextLine::update(const wxString &text, bool group_shown)
{
    ogStaticText *line = label();
    if (line == nullptr)
        return false;
    bool changed = false;
    if (text != m_text)
    {
        m_text = text;
        line->SetText(text);
        changed = true;
    }
    if (m_warning && line->GetForegroundColour() != active_palette().warning)
        line->SetForegroundColour(active_palette().warning);
    // A shown group shows every window in it, an empty line too, so the state is set whatever the text
    const bool show = !m_text.empty() && group_shown;
    if (line->IsShown() != show)
    {
        line->Show(show);
        changed = true;
    }
    return changed;
}

} // namespace DSKY
