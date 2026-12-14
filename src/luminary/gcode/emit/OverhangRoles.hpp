///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <algorithm>

#include "luminary/analysis/extrusion_annotation/ExtrusionProcessor.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/Exception.hpp"
#include "luminary/toolpath/extrusion/ExtrusionRole.hpp"
#include "luminary/toolpath/flow/Flow.hpp"

namespace Luminary
{

// The flat speed of a wall printed over air, and how it was reached.
struct OverhangRoleSpeed
{
    // mm/s; 0 leaves the path to the emitter's auto branch
    double speed{0.};
    // A percentage taken of the automatic speed of the path: the path's speed is automatic, so it is
    // capped by the maximum print speed as an automatic speed is
    bool percent_of_auto{false};
    // A percentage of an automatic wall speed with no volumetric flow to derive that speed from: the
    // speed is 0 and the auto branch decides
    bool no_reference{false};
};

// The flat speed an overhang speed key gives a wall printed over air. `reference` is the path's
// overhang_band_reference(): the wall kind's typed speed, or, when that speed is automatic (auto
// speed on, or the wall's speed 0), the volumetric speed of the path's own bead capped by the maximum
// print speed. `max_volumetric_flow` is the extruder's effective maximum volumetric flow.
// - A key above 0 in mm/s is the speed as typed.
// - A key of 0 or less is the wall's speed: the typed one, or 0 for an automatic one so the auto
//   branch derives it as it does for the wall.
// - A percentage above 0 is of the typed wall speed, or of the automatic speed when the wall's speed
//   is automatic, so 100% equals what a key of 0 gives. With no flow to derive the automatic speed
//   from it is 0.
inline OverhangRoleSpeed overhang_key_speed(const ConfigOptionFloatOrPercent &key,
                                            const ExtrusionProcessor::OverhangBandReference &reference,
                                            double max_volumetric_flow)
{
    OverhangRoleSpeed result;
    if (key.value <= 0)
    {
        result.speed = reference.automatic ? 0. : reference.speed;
        return result;
    }
    if (!key.percent || !reference.automatic)
    {
        result.speed = key.get_abs_value(reference.speed);
        return result;
    }
    // Without a flow overhang_band_reference() leaves the typed wall speed in the reference, which an
    // automatic wall does not print at
    const double speed = max_volumetric_flow > 0 ? key.get_abs_value(reference.speed) : 0.;
    if (speed > 0)
    {
        result.speed = speed;
        result.percent_of_auto = true;
    }
    else
        result.no_reference = true;
    return result;
}

// The speed of a wall printed over air (a bridge-flagged perimeter role): an external role takes the
// overhang external perimeter speed, an inner one the overhang perimeter speed, resolved by
// overhang_key_speed() against the path's band reference.
inline OverhangRoleSpeed overhang_role_speed(const PrintRegionConfig &region, const ExtrusionRole &role,
                                             const ExtrusionProcessor::OverhangBandReference &reference,
                                             double max_volumetric_flow)
{
    const ConfigOptionFloatOrPercent &key = role.is_external() ? region.overhang_external_perimeter_speed
                                                               : region.overhang_perimeter_speed;
    return overhang_key_speed(key, reference, max_volumetric_flow);
}

// The speed of a bridge-flagged role: a wall over air takes overhang_role_speed(), bridge infill the
// bridge speed.
inline OverhangRoleSpeed bridge_flagged_role_speed(const PrintRegionConfig &region, const ExtrusionRole &role,
                                                   const ExtrusionProcessor::OverhangBandReference &reference,
                                                   double max_volumetric_flow)
{
    if (role.is_perimeter())
        return overhang_role_speed(region, role, reference, max_volumetric_flow);
    OverhangRoleSpeed result;
    result.speed = region.bridge_speed.value;
    return result;
}

// The flow a wall of this kind prints with where it is supported: the external perimeter or
// perimeter extrusion width (the general extrusion width when 0, an automatic width when that is 0
// too; the first layer extrusion width on the first layer when set) at the layer height, the way the
// region sizes the wall. Throws Luminary::InvalidArgument when the width and the height make no bead.
inline Flow overhang_wall_flow(const FullPrintConfig &config, bool external, float nozzle_diameter, float layer_height,
                               bool first_layer)
{
    ConfigOptionFloatOrPercent width = (first_layer && config.first_layer_extrusion_width.value > 0)
                                           ? config.first_layer_extrusion_width
                                       : external ? config.external_perimeter_extrusion_width
                                                  : config.perimeter_extrusion_width;
    if (width.value == 0)
        width = config.extrusion_width;
    return Flow::new_from_config_width(external ? frExternalPerimeter : frPerimeter, width, nozzle_diameter,
                                       layer_height, config.extrusion_width_percent_of_nozzle.value);
}

// The cross-section of the bead a wall of this kind prints with where it is supported,
// overhang_wall_flow() as a rounded rectangle. 0 when the width and the height make no bead.
inline double overhang_wall_mm3_per_mm(const FullPrintConfig &config, bool external, float nozzle_diameter,
                                       float layer_height, bool first_layer)
{
    try
    {
        return overhang_wall_flow(config, external, nozzle_diameter, layer_height, first_layer).mm3_per_mm();
    }
    catch (const Luminary::InvalidArgument &)
    {
        return 0.;
    }
}

// The cross-section of the bead an overhang perimeter piece prints with, as the perimeter generator
// sizes it: the inner perimeter flow at the layer height scaled by the bridge flow ratio, or the
// bridge extrusion width's flow scaled the same way when that width is set. Overhang pieces never
// print on the first layer, so its width does not apply. 0 when the width and the height make no bead.
inline double overhang_piece_mm3_per_mm(const FullPrintConfig &config, float nozzle_diameter, float layer_height)
{
    try
    {
        const Flow flow = (config.bridge_extrusion_width.value > 0)
                              ? Flow::new_from_config_width(frPerimeter, config.bridge_extrusion_width, nozzle_diameter,
                                                            layer_height,
                                                            config.extrusion_width_percent_of_nozzle.value)
                              : overhang_wall_flow(config, false, nozzle_diameter, layer_height, false);
        return flow.with_flow_ratio(config.bridge_flow_ratio.value).mm3_per_mm();
    }
    catch (const Luminary::InvalidArgument &)
    {
        return 0.;
    }
}

// What the overhang speed curve of a wall printed over air needs besides the config.
struct OverhangCurveAnchorInput
{
    double precomputed_speed{-1.};  // the speed the caller gave the whole path (a small perimeter), -1 for none
    double max_volumetric_flow{0.}; // the extruder's effective maximum volumetric flow, 0 when unset
    double max_print_speed{0.};     // the extruder's effective maximum print speed
    double wall_mm3_per_mm{0.};     // the wall's own bead, overhang_wall_mm3_per_mm()
    bool first_layer{false};
    bool over_raft{false};
};

// The fully supported end of the overhang speed curve of a wall printed over air (a bridge-flagged
// perimeter role): the speed the same path gets as the wall it belongs to, with the Bridge flag
// cleared. A precomputed speed (a small perimeter) is kept; otherwise the wall's speed, External
// perimeters for an external or serpentine wall and Perimeters for an inner one. Under auto speed
// (for a path without a precomputed speed), or with the speed at 0, it is the maximum volumetric
// flow over the wall's own bead, capped by the maximum print speed. The first layer speed, or on a
// layer over the raft the speed over raft, then applies as a ceiling.
inline double overhang_curve_anchor(const FullPrintConfig &config, const ExtrusionRole &role,
                                    const OverhangCurveAnchorInput &input)
{
    const bool speed_was_default = input.precomputed_speed == -1.;
    double speed = input.precomputed_speed;
    if (speed_was_default)
        speed = role.is_external() ? config.external_perimeter_speed.get_abs_value(config.perimeter_speed.value)
                                   : config.perimeter_speed.value;
    const bool auto_calculated = (config.auto_speed.value && speed_was_default) || speed == 0;
    if (auto_calculated && input.max_volumetric_flow > 0 && input.wall_mm3_per_mm > 0)
        speed = std::min(input.max_volumetric_flow / input.wall_mm3_per_mm, input.max_print_speed);
    if (input.first_layer)
    {
        const double first_layer_speed = config.first_layer_speed.get_abs_value(speed);
        if (first_layer_speed > 0)
            speed = std::min(speed, first_layer_speed);
    }
    else if (input.over_raft)
    {
        const double over_raft_speed = config.first_layer_speed_over_raft.get_abs_value(speed);
        if (over_raft_speed > 0)
            speed = std::min(speed, over_raft_speed);
    }
    return speed;
}

// The acceleration of a wall printed over air. An external role takes the overhang external
// perimeter acceleration, an inner one the overhang perimeter acceleration, when above zero.
// Otherwise the wall's acceleration: the external perimeter acceleration for an external role when
// set, else the perimeter acceleration. Zero means the default acceleration.
inline double overhang_role_acceleration(const PrintObjectConfig &object, const ExtrusionRole &role)
{
    const bool external = role.is_external();
    const double key = external ? object.overhang_external_perimeter_acceleration.value
                                : object.overhang_perimeter_acceleration.value;
    if (key > 0)
        return key;
    if (external && object.external_perimeter_acceleration.value > 0)
        return object.external_perimeter_acceleration.value;
    if (object.perimeter_acceleration.value > 0)
        return object.perimeter_acceleration.value;
    return 0.;
}

// An external wall printed over air that is an overhang perimeter in the G-code: the overhanging
// serpentine is external too but keeps rows of its own, and bridge infill is not a wall.
inline bool is_external_overhang_perimeter(const ExtrusionRole &role)
{
    return extrusion_role_to_gcode_extrusion_role(role) == GCodeExtrusionRole::OverhangPerimeter && role.is_external();
}

// The fan row of an overhang perimeter: the overhang external perimeter row for an external wall, the
// overhang perimeter row for an inner one.
inline const ConfigOptionInts &overhang_perimeter_fan_row(const PrintConfig &config, const ExtrusionRole &role)
{
    return is_external_overhang_perimeter(role) ? config.manual_fan_speed_overhang_external_perimeter
                                                : config.manual_fan_speed_overhang_perimeter;
}

// The fan row auto cooling gives a wall printed over air, or nullptr for any other role. The G-code
// role is tested before the External flag, so the overhanging serpentine keeps the overhang perimeter
// row.
inline const ConfigOptionInts *auto_cooling_overhang_fan_row(const PrintConfig &config, const ExtrusionRole &role)
{
    switch (extrusion_role_to_gcode_extrusion_role(role))
    {
    case GCodeExtrusionRole::OverhangPerimeter:
        return &overhang_perimeter_fan_row(config, role);
    case GCodeExtrusionRole::SerpentineOverhang:
        return &config.manual_fan_speed_overhang_perimeter;
    default:
        return nullptr;
    }
}

} // namespace Luminary
