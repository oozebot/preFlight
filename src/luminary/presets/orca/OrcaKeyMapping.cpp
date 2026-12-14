///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "OrcaKeyMapping.hpp"
#include "LocalesUtils.hpp"

#include <algorithm>
#include <cmath>

namespace Luminary
{

// -----------------------------------------------------------------------
// Singleton
// -----------------------------------------------------------------------

OrcaKeyMapper &OrcaKeyMapper::instance()
{
    static OrcaKeyMapper s_instance;
    return s_instance;
}

OrcaKeyMapper::OrcaKeyMapper()
{
    build_printer_mappings();
    build_filament_mappings();
    build_process_mappings();
}

// -----------------------------------------------------------------------
// Public query API
// -----------------------------------------------------------------------

const OrcaKeyEntry *OrcaKeyMapper::find_entry(const std::string &orca_key, Preset::Type preset_type) const
{
    auto it = m_mappings.find(preset_type);
    if (it == m_mappings.end())
        return nullptr;
    for (const auto &e : it->second)
        if (e.orca_key == orca_key)
            return &e;
    return nullptr;
}

std::pair<std::string, std::string> OrcaKeyMapper::map_key_value(const std::string &orca_key,
                                                                 const std::string &orca_value,
                                                                 Preset::Type preset_type) const
{
    const OrcaKeyEntry *entry = find_entry(orca_key, preset_type);
    if (!entry || entry->type == OrcaKeyEntry::MapType::OrcaOnly || entry->type == OrcaKeyEntry::MapType::Ignored)
        return {"", ""};

    const std::string &pf_key = entry->preflight_key.empty() ? entry->orca_key : entry->preflight_key;
    std::string pf_val = entry->transform ? entry->transform(orca_value) : orca_value;
    return {pf_key, pf_val};
}

bool OrcaKeyMapper::is_ignored(const std::string &orca_key, Preset::Type preset_type) const
{
    const OrcaKeyEntry *entry = find_entry(orca_key, preset_type);
    return entry && entry->type == OrcaKeyEntry::MapType::Ignored;
}

bool OrcaKeyMapper::is_orca_only(const std::string &orca_key, Preset::Type preset_type) const
{
    const OrcaKeyEntry *entry = find_entry(orca_key, preset_type);
    return entry && entry->type == OrcaKeyEntry::MapType::OrcaOnly;
}

std::vector<std::string> OrcaKeyMapper::get_orca_only_keys(Preset::Type preset_type) const
{
    std::vector<std::string> result;
    auto it = m_mappings.find(preset_type);
    if (it == m_mappings.end())
        return result;
    for (const auto &e : it->second)
        if (e.type == OrcaKeyEntry::MapType::OrcaOnly)
            result.push_back(e.orca_key);
    return result;
}

// -----------------------------------------------------------------------
// Value transformation functions
// -----------------------------------------------------------------------

std::string OrcaKeyMapper::transform_infill_pattern(const std::string &value)
{
    if (value == "zig-zag")
        return "rectilinear";
    // Orca's name for the monotonic lines fill
    if (value == "monotonicline")
        return "monotoniclines";
    // Orca's name for the stars fill
    if (value == "tri-hexagon")
        return "stars";
    return value; // All other names match
}

std::string OrcaKeyMapper::transform_seam_position(const std::string &value)
{
    if (value == "back")
        return "rear";
    return value; // nearest, aligned, random match
}

std::string OrcaKeyMapper::transform_support_style(const std::string &value)
{
    if (value == "default")
        return "grid";
    return value; // grid, snug, tree, organic match
}

std::string OrcaKeyMapper::transform_brim_type(const std::string &value)
{
    if (value == "auto_brim")
        return "outer_only";
    return value; // no_brim, outer_only, inner_only, outer_and_inner match
}

std::string OrcaKeyMapper::transform_wall_sequence_to_bool(const std::string &value)
{
    // Orca: "inner wall/outer wall" / "outer wall/inner wall" / "inner-outer-inner wall"
    // external_perimeters_first is 1 only for the order that prints the outer wall before the inner ones
    if (value == "outer wall/inner wall")
        return "1";
    return "0";
}

std::string OrcaKeyMapper::transform_print_sequence_to_bool(const std::string &value)
{
    // Orca: "by layer" / "by object"
    // complete_objects = 0/1
    if (value == "by object" || value == "by_object")
        return "1";
    return "0";
}

std::string OrcaKeyMapper::transform_only_one_wall_top(const std::string &value)
{
    // Orca: bool (0/1) -> preFlight: top_one_perimeter_type enum
    // 1 is a single wall on the topmost layer and on every other top surface: "top"; 0 -> "none"
    if (value == "1" || value == "true")
        return "top";
    return "none";
}

std::string OrcaKeyMapper::transform_emit_machine_limits(const std::string &value)
{
    // Orca: bool (0/1) -> preFlight: machine_limits_usage enum
    // 1 -> "emit_to_gcode", 0 -> "time_estimate_only"
    if (value == "1" || value == "true")
        return "emit_to_gcode";
    return "time_estimate_only";
}

std::string OrcaKeyMapper::transform_wall_generator(const std::string &value)
{
    // "arachne" is preFlight's name too and passes through. Orca's fixed-width "classic" generator is Athena.
    if (value == "classic")
        return "athena";
    return value;
}

std::string OrcaKeyMapper::transform_gcode_label_objects(const std::string &value)
{
    // Orca: "1"/"0" or other -> preFlight: "octoprint"/"disabled"
    if (value == "1" || value == "true")
        return "octoprint";
    return "disabled";
}

std::string OrcaKeyMapper::transform_fuzzy_skin(const std::string &value)
{
    // Orca and preFlight share "none", "external", "all" - pass through
    return value;
}

std::string OrcaKeyMapper::transform_ensure_vertical_shell(const std::string &value)
{
    // Orca: "none" / "ensure_critical_only" / "ensure_moderate" / "ensure_all", or 1 / 0 in older bundles, where 1 is
    // ensure_all and 0 ensure_moderate. ensure_all is "enabled" and ensure_moderate "partial"; every other value turns
    // the setting off.
    if (value == "ensure_all" || value == "1" || value == "true")
        return "enabled";
    if (value == "ensure_moderate" || value == "0")
        return "partial";
    return "disabled";
}

std::string OrcaKeyMapper::transform_small_perimeter_threshold(const std::string &value)
{
    // Orca: circle radius in mm -> preFlight: circle diameter in mm
    size_t parsed = 0;
    const double radius = string_to_double_decimal_point(value, &parsed);
    if (parsed == 0)
        return value;
    return float_to_string_decimal_point(radius * 2.);
}

std::string OrcaKeyMapper::transform_min_wall_length(const std::string &value)
{
    // Orca: a multiple of the wall's own width -> preFlight: the same share as a percentage
    size_t parsed = 0;
    const double factor = string_to_double_decimal_point(value, &parsed);
    if (parsed == 0)
        return value;
    return float_to_string_decimal_point(factor * 100.) + "%";
}

namespace
{

// Orca writes the flow ratio as a factor and preFlight as a percentage. The factor is multiplied by 100, rounded to
// three decimals and written without trailing zeros, so 1.1 becomes "110%". A text that is not wholly a finite number
// is handed through unchanged for the loader to judge. The range is not checked here: a loaded profile is held to it.
std::string transform_print_flow_ratio(const std::string &value)
{
    size_t parsed = 0;
    const double factor = string_to_double_decimal_point(value, &parsed);
    // An empty text reads zero characters, so it counts as unread like any other
    if (parsed == 0 || parsed != value.size() || !std::isfinite(factor))
        return value;
    return float_to_string_decimal_point(std::round(factor * 100. * 1000.) / 1000.) + "%";
}

// Orca's idle temperature of 0 means the tool has no idle temperature, which preFlight writes as nil; a 0 in preFlight
// is a real temperature that turns the idle tool's heater off. Each comma-separated element that reads wholly as the
// number 0 becomes "nil", and every other element is handed through unchanged.
std::string transform_idle_temperature(const std::string &value)
{
    std::string out;
    size_t start = 0;
    while (true)
    {
        const size_t comma = value.find(',', start);
        const std::string element = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        size_t parsed = 0;
        const double temperature = string_to_double_decimal_point(element, &parsed);
        out += parsed != 0 && parsed == element.size() && temperature == 0. ? std::string("nil") : element;
        if (comma == std::string::npos)
            break;
        out += ',';
        start = comma + 1;
    }
    return out;
}

// An Orca switch that turns off what the preFlight setting turns on: "1" or "true" is "0", anything else "1"
std::string transform_invert_bool(const std::string &value)
{
    return value == "1" || value == "true" ? "0" : "1";
}

// Orca writes each extruder's type as "Direct Drive" or "Bowden", and preFlight as direct or bowden. The importer joins
// a list's elements with commas before the table sees them. A list with any other element is handed through unchanged
// for the loader to judge: the setting refuses a text that is not its own, and the import then lists the key among the
// keys not imported.
std::string transform_extruder_type(const std::string &value)
{
    std::string out;
    size_t start = 0;
    while (true)
    {
        const size_t comma = value.find(',', start);
        const std::string element = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (element == "Direct Drive")
            out += "direct";
        else if (element == "Bowden")
            out += "bowden";
        else
            return value;
        if (comma == std::string::npos)
            break;
        out += ',';
        start = comma + 1;
    }
    return out;
}

} // namespace

// -----------------------------------------------------------------------
// Helper macros for building mapping tables concisely
// -----------------------------------------------------------------------

#define DIRECT(k) {k, k, OrcaKeyEntry::MapType::Direct, nullptr}
#define RENAMED(ok, pk) {ok, pk, OrcaKeyEntry::MapType::Renamed, nullptr}
#define XFORM(ok, pk, fn) {ok, pk, OrcaKeyEntry::MapType::Transformed, fn}
#define ORCA_ONLY(k) {k, "", OrcaKeyEntry::MapType::OrcaOnly, nullptr}
#define SKIP(k) {k, "", OrcaKeyEntry::MapType::Ignored, nullptr}

// -----------------------------------------------------------------------
// Printer settings mappings
// -----------------------------------------------------------------------

void OrcaKeyMapper::build_printer_mappings()
{
    m_mappings[Preset::TYPE_PRINTER] = {
        // Metadata - skip
        SKIP("name"),
        SKIP("inherits"),
        SKIP("version"),
        SKIP("from"),
        SKIP("is_custom_defined"),
        SKIP("setting_id"),

        // Direct mappings
        DIRECT("printer_technology"),
        DIRECT("printer_model"),
        DIRECT("printer_variant"),
        DIRECT("nozzle_diameter"),
        DIRECT("retract_lift_above"),
        DIRECT("retract_lift_below"),
        DIRECT("retract_before_wipe"),
        DIRECT("wipe"),
        DIRECT("use_firmware_retraction"),
        DIRECT("use_relative_e_distances"),
        DIRECT("machine_max_acceleration_x"),
        DIRECT("machine_max_acceleration_y"),
        DIRECT("machine_max_acceleration_z"),
        DIRECT("machine_max_acceleration_e"),
        DIRECT("machine_max_jerk_x"),
        DIRECT("machine_max_jerk_y"),
        DIRECT("machine_max_jerk_z"),
        DIRECT("machine_max_jerk_e"),
        DIRECT("machine_max_acceleration_extruding"),
        DIRECT("machine_max_acceleration_retracting"),
        DIRECT("machine_max_acceleration_travel"),
        DIRECT("machine_min_extruding_rate"),
        DIRECT("machine_min_travel_rate"),
        DIRECT("machine_max_junction_deviation"),
        DIRECT("silent_mode"),
        DIRECT("thumbnails"),
        DIRECT("thumbnails_format"),
        DIRECT("host_type"),
        DIRECT("extruder_colour"),
        DIRECT("extruder_offset"),
        DIRECT("single_extruder_multi_material"),
        DIRECT("cooling_tube_length"),
        DIRECT("cooling_tube_retraction"),
        DIRECT("parking_pos_retraction"),
        DIRECT("high_current_on_filament_swap"),
        DIRECT("extra_loading_move"),
        DIRECT("bed_custom_model"),
        DIRECT("bed_custom_texture"),
        DIRECT("default_filament_profile"),
        DIRECT("default_print_profile"),
        DIRECT("extruder_clearance_radius"),
        DIRECT("retract_length_toolchange"),
        DIRECT("retract_restart_extra"),
        DIRECT("retract_restart_extra_toolchange"),
        DIRECT("max_layer_height"),
        DIRECT("min_layer_height"),
        DIRECT("printer_notes"),
        DIRECT("printer_settings_id"),
        DIRECT("z_offset"),
        DIRECT("template_custom_gcode"),
        DIRECT("time_cost"),
        // The ramp's slope; whether a lift ramps is z_hop_types, which is not imported
        DIRECT("travel_slope"),

        // Renamed mappings
        RENAMED("printable_height", "max_print_height"),
        RENAMED("machine_start_gcode", "start_gcode"),
        RENAMED("machine_end_gcode", "end_gcode"),
        RENAMED("before_layer_change_gcode", "before_layer_gcode"),
        RENAMED("layer_change_gcode", "layer_gcode"),
        RENAMED("change_filament_gcode", "toolchange_gcode"),
        RENAMED("retraction_length", "retract_length"),
        RENAMED("retraction_speed", "retract_speed"),
        RENAMED("retraction_minimum_travel", "retract_before_travel"),
        RENAMED("z_hop", "retract_lift"),
        RENAMED("wipe_distance", "wipe_length"),
        RENAMED("deretraction_speed", "deretract_speed"),
        RENAMED("machine_max_speed_x", "machine_max_feedrate_x"),
        RENAMED("machine_max_speed_y", "machine_max_feedrate_y"),
        RENAMED("machine_max_speed_z", "machine_max_feedrate_z"),
        RENAMED("machine_max_speed_e", "machine_max_feedrate_e"),
        RENAMED("retract_when_changing_layer", "retract_layer_change"),
        RENAMED("extruder_clearance_height_to_rod", "extruder_clearance_height"),
        RENAMED("machine_pause_gcode", "pause_print_gcode"),
        RENAMED("printing_by_object_gcode", "between_objects_gcode"),

        // Transformed mappings
        XFORM("gcode_flavor", "gcode_flavor", nullptr), // values match for common flavors
        XFORM("printable_area", "bed_shape", nullptr),  // handled specially in importer (JSON array -> CSV)
        XFORM("emit_machine_limits_to_gcode", "machine_limits_usage", transform_emit_machine_limits),
        XFORM("disable_m73", "remaining_times", transform_invert_bool),
        XFORM("extruder_type", "extruder_type", transform_extruder_type),

        // The print host's authorization and certificate check belong to a physical printer, not to a printer profile
        ORCA_ONLY("printhost_authorization_type"),
        ORCA_ONLY("printhost_ssl_ignore_revoke"),

        // Orca-only (no preFlight equivalent)
        ORCA_ONLY("nozzle_type"),
        ORCA_ONLY("nozzle_hrc"),
        ORCA_ONLY("nozzle_volume"),
        ORCA_ONLY("nozzle_height"),
        ORCA_ONLY("auxiliary_fan"),
        ORCA_ONLY("fan_kickstart"),
        ORCA_ONLY("fan_speedup_time"),
        ORCA_ONLY("fan_speedup_overhangs"),
        ORCA_ONLY("support_chamber_temp_control"),
        ORCA_ONLY("support_air_filtration"),
        ORCA_ONLY("support_multi_bed_types"),
        ORCA_ONLY("scan_first_layer"),
        ORCA_ONLY("bed_mesh_min"),
        ORCA_ONLY("bed_mesh_max"),
        ORCA_ONLY("bed_mesh_probe_distance"),
        ORCA_ONLY("adaptive_bed_mesh_margin"),
        ORCA_ONLY("time_lapse_gcode"),
        ORCA_ONLY("head_wrap_detect_zone"),
        ORCA_ONLY("pellet_modded_printer"),
        ORCA_ONLY("z_hop_types"),
        ORCA_ONLY("long_retractions_when_cut"),
        ORCA_ONLY("retraction_distances_when_cut"),
        ORCA_ONLY("resonance_avoidance"),
        ORCA_ONLY("min_resonance_avoidance_speed"),
        ORCA_ONLY("max_resonance_avoidance_speed"),
        ORCA_ONLY("bbl_use_printhost"),
        ORCA_ONLY("best_object_pos"),
        ORCA_ONLY("preferred_orientation"),
        ORCA_ONLY("change_extrusion_role_gcode"),
        ORCA_ONLY("default_bed_type"),
        ORCA_ONLY("enable_filament_ramming"),
        ORCA_ONLY("enable_long_retraction_when_cut"),
        ORCA_ONLY("extruder_clearance_height_to_lid"),
        ORCA_ONLY("machine_load_filament_time"),
        ORCA_ONLY("machine_unload_filament_time"),
        ORCA_ONLY("machine_tool_change_time"),
        ORCA_ONLY("manual_filament_change"),
        ORCA_ONLY("printer_structure"),
        ORCA_ONLY("purge_in_prime_tower"),
        ORCA_ONLY("upward_compatible_machine"),
        ORCA_ONLY("bed_exclude_area"),
        ORCA_ONLY("bed_temperature_formula"),
        ORCA_ONLY("default_nozzle_volume_type"),
        ORCA_ONLY("enable_power_loss_recovery"),
        ORCA_ONLY("extruder_printable_height"),
        ORCA_ONLY("extruder_variant_list"),
        ORCA_ONLY("file_start_gcode"),
        ORCA_ONLY("grab_length"),
        ORCA_ONLY("master_extruder_id"),
        ORCA_ONLY("nozzle_flush_dataset"),
        ORCA_ONLY("physical_extruder_map"),
        ORCA_ONLY("printer_agent"),
        ORCA_ONLY("printer_extruder_id"),
        ORCA_ONLY("printer_extruder_variant"),
        ORCA_ONLY("retract_lift_enforce"),
        ORCA_ONLY("support_object_skip_flush"),
        ORCA_ONLY("wrapping_detection_gcode"),
        ORCA_ONLY("wrapping_detection_layers"),
        ORCA_ONLY("extruder_printable_area"),
        ORCA_ONLY("accel_to_decel_enable"),
        ORCA_ONLY("accel_to_decel_factor"),
    };
}

// -----------------------------------------------------------------------
// Filament settings mappings
// -----------------------------------------------------------------------

void OrcaKeyMapper::build_filament_mappings()
{
    m_mappings[Preset::TYPE_FILAMENT] = {
        // Metadata - skip
        SKIP("name"),
        SKIP("inherits"),
        SKIP("version"),
        SKIP("from"),
        SKIP("is_custom_defined"),
        SKIP("setting_id"),
        SKIP("filament_id"),

        // Direct mappings
        DIRECT("filament_type"),
        DIRECT("filament_cost"),
        DIRECT("filament_density"),
        DIRECT("filament_diameter"),
        DIRECT("filament_max_volumetric_speed"),
        DIRECT("full_fan_speed_layer"),
        DIRECT("filament_wipe"),
        DIRECT("filament_ramming_parameters"),
        DIRECT("filament_loading_speed"),
        DIRECT("filament_loading_speed_start"),
        DIRECT("filament_unloading_speed"),
        DIRECT("filament_unloading_speed_start"),
        DIRECT("filament_cooling_moves"),
        DIRECT("filament_cooling_initial_speed"),
        DIRECT("filament_cooling_final_speed"),
        DIRECT("compatible_printers"),
        DIRECT("compatible_printers_condition"),
        DIRECT("compatible_prints"),
        DIRECT("compatible_prints_condition"),
        XFORM("idle_temperature", "idle_temperature", transform_idle_temperature),
        DIRECT("filament_notes"),
        DIRECT("filament_soluble"),
        DIRECT("filament_minimal_purge_on_wipe_tower"),
        DIRECT("filament_retract_before_wipe"),
        DIRECT("filament_retract_lift_above"),
        DIRECT("filament_retract_lift_below"),
        DIRECT("filament_retract_restart_extra"),
        DIRECT("filament_toolchange_delay"),
        DIRECT("filament_settings_id"),
        DIRECT("filament_multitool_ramming"),
        DIRECT("filament_multitool_ramming_flow"),
        DIRECT("filament_multitool_ramming_volume"),
        DIRECT("filament_vendor"),
        DIRECT("filament_retract_length_toolchange"),
        DIRECT("filament_retract_restart_extra_toolchange"),

        // Renamed mappings
        RENAMED("filament_flow_ratio", "extrusion_multiplier"),
        RENAMED("nozzle_temperature", "temperature"),
        RENAMED("nozzle_temperature_initial_layer", "first_layer_temperature"),
        RENAMED("fan_min_speed", "min_fan_speed"),
        RENAMED("fan_max_speed", "max_fan_speed"),
        RENAMED("fan_cooling_layer_time", "fan_below_layer_time"),
        RENAMED("slow_down_layer_time", "slowdown_below_layer_time"),
        RENAMED("slow_down_min_speed", "min_print_speed"),
        RENAMED("close_fan_the_first_x_layers", "disable_fan_first_layers"),
        RENAMED("overhang_fan_speed", "bridge_fan_speed"),
        RENAMED("filament_start_gcode", "start_filament_gcode"),
        RENAMED("filament_end_gcode", "end_filament_gcode"),
        RENAMED("filament_retraction_length", "filament_retract_length"),
        RENAMED("filament_retraction_speed", "filament_retract_speed"),
        RENAMED("filament_deretraction_speed", "filament_deretract_speed"),
        RENAMED("filament_z_hop", "filament_retract_lift"),
        RENAMED("filament_retract_when_changing_layer", "filament_retract_layer_change"),
        RENAMED("filament_retraction_minimum_travel", "filament_retract_before_travel"),
        RENAMED("filament_wipe_distance", "filament_wipe_length"),
        RENAMED("default_filament_colour", "filament_colour"),
        RENAMED("pressure_advance", "filament_pressure_advance"),
        RENAMED("enable_pressure_advance", "filament_enable_pressure_advance"),
        // Keep the fan at least at its minimum speed, never off
        RENAMED("reduce_fan_stop_start_freq", "fan_always_on"),
        // Shrinkage compensation is handled specially in the importer (value conversion + one-to-many mapping).
        // Orca uses 100% = no shrinkage; preFlight uses 0% = no compensation. Conversion: pf = 100 - orca.
        // filament_shrink (Orca XY) maps to both _x and _y in preFlight.
        ORCA_ONLY("filament_shrink"),

        // Bed temperature keys are handled specially in the importer (lossy mapping).
        // Register them as OrcaOnly here so they go into the "dropped" bucket by default;
        // the importer will pull values directly from the JSON before that happens.
        ORCA_ONLY("cool_plate_temp"),
        ORCA_ONLY("cool_plate_temp_initial_layer"),
        ORCA_ONLY("eng_plate_temp"),
        ORCA_ONLY("eng_plate_temp_initial_layer"),
        ORCA_ONLY("hot_plate_temp"),
        ORCA_ONLY("hot_plate_temp_initial_layer"),
        ORCA_ONLY("textured_plate_temp"),
        ORCA_ONLY("textured_plate_temp_initial_layer"),
        ORCA_ONLY("supertack_plate_temp"),
        ORCA_ONLY("supertack_plate_temp_initial_layer"),
        ORCA_ONLY("textured_cool_plate_temp"),
        ORCA_ONLY("textured_cool_plate_temp_initial_layer"),

        // Orca-only (no preFlight equivalent)
        ORCA_ONLY("adaptive_pressure_advance"),
        ORCA_ONLY("adaptive_pressure_advance_bridges"),
        ORCA_ONLY("adaptive_pressure_advance_model"),
        ORCA_ONLY("adaptive_pressure_advance_overhangs"),
        ORCA_ONLY("temperature_vitrification"),
        ORCA_ONLY("required_nozzle_HRC"),
        ORCA_ONLY("nozzle_temperature_range_low"),
        ORCA_ONLY("nozzle_temperature_range_high"),
        ORCA_ONLY("enable_overhang_bridge_fan"),
        ORCA_ONLY("overhang_fan_threshold"),
        ORCA_ONLY("activate_chamber_temp_control"),
        ORCA_ONLY("activate_air_filtration"),
        ORCA_ONLY("during_print_exhaust_fan_speed"),
        ORCA_ONLY("complete_print_exhaust_fan_speed"),
        ORCA_ONLY("additional_cooling_fan_speed"),
        ORCA_ONLY("filament_is_support"),
        ORCA_ONLY("filament_long_retractions_when_cut"),
        ORCA_ONLY("filament_retract_lift_enforce"),
        ORCA_ONLY("filament_retraction_distances_when_cut"),
        ORCA_ONLY("filament_z_hop_types"),
        ORCA_ONLY("ironing_fan_speed"),
        ORCA_ONLY("slow_down_for_layer_cooling"),
        ORCA_ONLY("support_material_interface_fan_speed"),
        ORCA_ONLY("filament_shrinkage_compensation_z"),
        ORCA_ONLY("pellet_flow_coefficient"),
        DIRECT("dont_slow_down_outer_wall"),
        ORCA_ONLY("internal_bridge_fan_speed"),

        // preFlight has the same setting, but Orca applies it only under a setting or rule that preFlight does not
        // carry, so imported it would make preFlight print what Orca does not.
        // Orca stamps only on its second wipe tower type, with ramming on and a cooling tube length
        ORCA_ONLY("filament_stamping_distance"),
        ORCA_ONLY("filament_stamping_loading_speed"),
        // Orca writes no chamber command for the minimum, and writes the chamber temperature only with chamber control
        // on; preFlight writes a chamber command for each
        ORCA_ONLY("chamber_minimal_temperature"),
        ORCA_ONLY("chamber_temperature"),
    };
}

// -----------------------------------------------------------------------
// Process / print settings mappings
// -----------------------------------------------------------------------

void OrcaKeyMapper::build_process_mappings()
{
    m_mappings[Preset::TYPE_PRINT] = {
        // Metadata - skip
        SKIP("name"),
        SKIP("inherits"),
        SKIP("version"),
        SKIP("from"),
        SKIP("is_custom_defined"),
        SKIP("setting_id"),

        // Direct mappings
        DIRECT("layer_height"),
        XFORM("small_perimeter_threshold", "small_perimeter_diameter", transform_small_perimeter_threshold),
        XFORM("min_length_factor", "min_wall_length", transform_min_wall_length),
        DIRECT("travel_speed"),
        DIRECT("bridge_speed"),
        DIRECT("bridge_acceleration"),
        DIRECT("brim_width"),
        DIRECT("skirt_distance"),
        DIRECT("skirt_height"),
        DIRECT("raft_layers"),
        DIRECT("ironing"),
        DIRECT("ironing_type"),
        DIRECT("ironing_speed"),
        DIRECT("ironing_spacing"),
        DIRECT("fuzzy_skin_thickness"),
        DIRECT("elefant_foot_compensation"),
        DIRECT("gcode_comments"),
        DIRECT("print_settings_id"),
        DIRECT("default_acceleration"),
        DIRECT("infill_anchor"),
        DIRECT("infill_anchor_max"),
        DIRECT("resolution"),
        DIRECT("travel_acceleration"),
        DIRECT("wall_distribution_count"),
        DIRECT("wall_transition_angle"),
        DIRECT("min_skirt_length"),
        DIRECT("interface_shells"),
        DIRECT("raft_contact_distance"),
        DIRECT("raft_expansion"),
        DIRECT("raft_first_layer_density"),
        DIRECT("raft_first_layer_expansion"),
        DIRECT("travel_speed_z"),
        DIRECT("ooze_prevention"),
        DIRECT("standby_temperature_delta"),
        DIRECT("staggered_inner_seams"),
        DIRECT("slice_closing_radius"),
        DIRECT("slicing_mode"),
        DIRECT("brim_ears_max_angle"),
        DIRECT("brim_ears_detection_length"),
        DIRECT("mmu_segmented_region_interlocking_depth"),
        DIRECT("mmu_segmented_region_max_width"),
        DIRECT("interlocking_beam"),
        DIRECT("interlocking_beam_width"),
        DIRECT("interlocking_orientation"),
        DIRECT("interlocking_beam_layer_count"),
        DIRECT("interlocking_depth"),
        DIRECT("interlocking_boundary_avoidance"),
        DIRECT("single_extruder_multi_material_priming"),
        DIRECT("fuzzy_skin_first_layer"),
        // Orca reads these two only for the noise types the import leaves at their default, and so does preFlight
        DIRECT("fuzzy_skin_octaves"),
        DIRECT("fuzzy_skin_persistence"),
        DIRECT("notes"),

        // Renamed mappings
        RENAMED("initial_layer_print_height", "first_layer_height"),
        RENAMED("wall_loops", "perimeters"),
        RENAMED("top_shell_layers", "top_solid_layers"),
        RENAMED("bottom_shell_layers", "bottom_solid_layers"),
        RENAMED("top_shell_thickness", "top_solid_min_thickness"),
        RENAMED("bottom_shell_thickness", "bottom_solid_min_thickness"),
        RENAMED("sparse_infill_density", "fill_density"),
        RENAMED("inner_wall_line_width", "perimeter_extrusion_width"),
        RENAMED("outer_wall_line_width", "external_perimeter_extrusion_width"),
        RENAMED("top_surface_line_width", "top_infill_extrusion_width"),
        RENAMED("sparse_infill_line_width", "infill_extrusion_width"),
        RENAMED("internal_solid_infill_line_width", "solid_infill_extrusion_width"),
        RENAMED("support_line_width", "support_material_extrusion_width"),
        RENAMED("initial_layer_line_width", "first_layer_extrusion_width"),
        RENAMED("inner_wall_speed", "perimeter_speed"),
        RENAMED("outer_wall_speed", "external_perimeter_speed"),
        RENAMED("sparse_infill_speed", "infill_speed"),
        RENAMED("internal_solid_infill_speed", "solid_infill_speed"),
        RENAMED("top_surface_speed", "top_solid_infill_speed"),
        RENAMED("initial_layer_speed", "first_layer_speed"),
        RENAMED("initial_layer_infill_speed", "first_layer_infill_speed"),
        RENAMED("initial_layer_travel_speed", "first_layer_travel_speed"),
        RENAMED("enable_support", "support_material"),
        RENAMED("support_threshold_angle", "support_material_threshold"),
        RENAMED("support_on_build_plate_only", "support_material_buildplate_only"),
        RENAMED("support_base_pattern", "support_material_pattern"),
        RENAMED("support_interface_pattern", "support_material_interface_pattern"),
        RENAMED("support_interface_speed", "support_material_interface_speed"),
        RENAMED("support_base_pattern_spacing", "support_material_spacing"),
        RENAMED("support_interface_loop_pattern", "support_material_interface_contact_loops"),
        RENAMED("support_filament", "support_material_extruder"),
        RENAMED("support_interface_filament", "support_material_interface_extruder"),
        RENAMED("enforce_support_layers", "support_material_enforce_layers"),
        RENAMED("support_angle", "support_material_angle"),
        RENAMED("sparse_infill_filament", "infill_extruder"),
        RENAMED("wipe_tower_filament", "wipe_tower_extruder"),
        RENAMED("minimum_sparse_infill_area", "solid_infill_below_area"),
        RENAMED("reduce_crossing_wall", "avoid_crossing_perimeters"),
        RENAMED("max_travel_detour_distance", "avoid_crossing_perimeters_max_detour"),
        RENAMED("fuzzy_skin_point_distance", "fuzzy_skin_point_dist"),
        // Support Z distances are handled specially in the importer (float mm -> enum conversion).
        ORCA_ONLY("support_top_z_distance"),
        ORCA_ONLY("support_bottom_z_distance"),
        RENAMED("support_interface_top_layers", "support_material_interface_layers"),
        RENAMED("support_interface_bottom_layers", "support_material_bottom_interface_layers"),
        RENAMED("support_object_xy_distance", "support_material_xy_spacing"),
        RENAMED("brim_object_gap", "brim_separation"),
        RENAMED("skirt_loops", "skirts"),
        RENAMED("ironing_flow", "ironing_flowrate"),
        RENAMED("enable_prime_tower", "wipe_tower"),
        RENAMED("prime_tower_width", "wipe_tower_width"),
        RENAMED("prime_tower_brim_width", "wipe_tower_brim_width"),
        // preFlight sets wiping into infill on each object, not in a print profile
        ORCA_ONLY("flush_into_infill"),
        // No preFlight equivalent: flush_into_support (purge into supports) != wipe_into_objects (purge into print)
        ORCA_ONLY("flush_into_support"),
        RENAMED("xy_contour_compensation", "xy_size_compensation"),
        RENAMED("reduce_infill_retraction", "only_retract_when_crossing_perimeters"),
        // preFlight emits no arcs.
        ORCA_ONLY("enable_arc_fitting"),
        RENAMED("spiral_mode", "spiral_vase"),
        RENAMED("enable_overhang_speed", "enable_dynamic_overhang_speeds"),
        RENAMED("bridge_flow", "bridge_flow_ratio"),
        // Thin features are absorbed by the perimeter generator; there is no switch.
        ORCA_ONLY("detect_thin_wall"),
        RENAMED("line_width", "extrusion_width"),
        RENAMED("filename_format", "output_filename_format"),
        RENAMED("support_speed", "support_material_speed"),
        RENAMED("initial_layer_acceleration", "first_layer_acceleration"),
        RENAMED("inner_wall_acceleration", "perimeter_acceleration"),
        RENAMED("outer_wall_acceleration", "external_perimeter_acceleration"),
        RENAMED("sparse_infill_acceleration", "infill_acceleration"),
        RENAMED("internal_solid_infill_acceleration", "solid_infill_acceleration"),
        RENAMED("top_surface_acceleration", "top_solid_infill_acceleration"),
        // Orca overhang: 1/4 = 25% overhang (75% overlap) ... 4/4 = full overhang (0% overlap)
        //    speed_0 = 0% overlap (bridge) ... speed_3 = 75% overlap
        RENAMED("overhang_1_4_speed", "overhang_speed_3"),
        RENAMED("overhang_2_4_speed", "overhang_speed_2"),
        RENAMED("overhang_3_4_speed", "overhang_speed_1"),
        RENAMED("overhang_4_4_speed", "overhang_speed_0"),

        // Organic tree support. Orca's organic supports read the organic keys; the classic tree support's keys have no
        // preFlight setting.
        RENAMED("tree_support_tip_diameter", "support_tree_tip_diameter"),
        RENAMED("tree_support_branch_diameter_angle", "support_tree_branch_diameter_angle"),
        RENAMED("tree_support_angle_slow", "support_tree_angle_slow"),
        RENAMED("tree_support_top_rate", "support_tree_top_rate"),
        RENAMED("tree_support_branch_diameter_organic", "support_tree_branch_diameter"),
        RENAMED("tree_support_branch_distance_organic", "support_tree_branch_distance"),
        RENAMED("tree_support_branch_angle_organic", "support_tree_angle"),
        ORCA_ONLY("tree_support_branch_angle"),
        ORCA_ONLY("tree_support_branch_diameter"),
        ORCA_ONLY("tree_support_branch_distance"),
        ORCA_ONLY("tree_support_wall_count"),

        // Transformed mappings
        XFORM("sparse_infill_pattern", "fill_pattern", transform_infill_pattern),
        XFORM("top_surface_pattern", "top_fill_pattern", transform_infill_pattern),
        XFORM("bottom_surface_pattern", "bottom_fill_pattern", transform_infill_pattern),
        XFORM("seam_position", "seam_position", transform_seam_position),
        XFORM("support_style", "support_material_style", transform_support_style),
        // The support type is read in the importer once the profile has its parent's values: it sets
        // support_material_auto and, with the default style, the style.
        ORCA_ONLY("support_type"),
        XFORM("brim_type", "brim_type", transform_brim_type),
        XFORM("wall_sequence", "external_perimeters_first", transform_wall_sequence_to_bool),
        XFORM("print_sequence", "complete_objects", transform_print_sequence_to_bool),
        XFORM("only_one_wall_top", "top_one_perimeter_type", transform_only_one_wall_top),
        XFORM("wall_generator", "perimeter_generator", transform_wall_generator),
        XFORM("gcode_label_objects", "gcode_label_objects", transform_gcode_label_objects),
        XFORM("fuzzy_skin", "fuzzy_skin", transform_fuzzy_skin),
        XFORM("ensure_vertical_shell_thickness", "ensure_vertical_shell_thickness", transform_ensure_vertical_shell),
        XFORM("print_flow_ratio", "print_flow_ratio", transform_print_flow_ratio),
        // Orca's internal solid infill takes the top surface patterns. Orca turns narrow areas concentric, which
        // preFlight does not do with or without this key.
        XFORM("internal_solid_infill_pattern", "solid_fill_pattern", transform_infill_pattern),

        // Orca keys whose nearest preFlight setting means something else. preFlight has no gap fill speed.
        ORCA_ONLY("gap_infill_speed"),
        // Orca's percent is of the outer wall speed, preFlight's of the perimeter speed
        ORCA_ONLY("small_perimeter_speed"),
        // Orca's speed is for bridges inside the print and its percent is of the bridge speed; preFlight's over bridge
        // speed is for the solid infill above a bridge and its percent is of the solid infill speed
        ORCA_ONLY("internal_bridge_speed"),

        // preFlight has the same setting, but Orca applies it only under a setting or rule that preFlight does not
        // carry, so imported it would make preFlight print what Orca does not.
        // Support ironing makes Orca's top interfaces solid, and its bottom interfaces have a spacing of their own
        ORCA_ONLY("support_interface_spacing"),
        // Orca caps the combined layer height with a key that is not imported
        ORCA_ONLY("infill_combination"),
        // Orca reads these older keys as the outer wall's and the internal solid infill's filament; inner walls and
        // top and bottom surfaces have filaments of their own
        ORCA_ONLY("wall_filament"),
        ORCA_ONLY("solid_infill_filament"),
        // Only Orca's normal supports read it; its organic supports leave out bridges by length
        ORCA_ONLY("bridge_no_support"),
        // Orca's shield can be a single loop or one per object
        ORCA_ONLY("draft_shield"),
        // Orca needs overhang wall detection, which is not imported
        ORCA_ONLY("extra_perimeters_on_overhangs"),
        // Orca reads these for Arachne walls only, and the first layer's bead width from a key of its own
        ORCA_ONLY("min_bead_width"),
        ORCA_ONLY("min_feature_size"),
        ORCA_ONLY("wall_transition_filter_deviation"),
        ORCA_ONLY("wall_transition_length"),
        ORCA_ONLY("fuzzy_skin_mode"),
        // Orca keeps every wall on the first layer when there are no bottom layers
        ORCA_ONLY("only_one_wall_first_layer"),
        // Orca prints the walls first on the first layer whatever this says
        ORCA_ONLY("is_infill_first"),
        // Orca's second wipe tower type reads these, and its first does not
        ORCA_ONLY("wipe_tower_bridging"),
        ORCA_ONLY("wipe_tower_extra_flow"),
        ORCA_ONLY("wipe_tower_extra_spacing"),
        ORCA_ONLY("wipe_tower_cone_angle"),
        // Orca skips sparse layers only without a smooth timelapse and without wrapping detection
        ORCA_ONLY("wipe_tower_no_sparse_layers"),
        // Orca's scarf seam has conditions of its own that preFlight does not test
        ORCA_ONLY("seam_slope_type"),
        ORCA_ONLY("seam_slope_inner_walls"),
        ORCA_ONLY("seam_slope_entire_loop"),
        ORCA_ONLY("seam_slope_min_length"),

        // Orca-only (no preFlight equivalent)
        ORCA_ONLY("timelapse_type"),
        ORCA_ONLY("wall_direction"),
        ORCA_ONLY("precise_outer_wall"),
        ORCA_ONLY("overhang_reverse"),
        ORCA_ONLY("overhang_reverse_threshold"),
        ORCA_ONLY("counterbore_hole_bridging"),
        ORCA_ONLY("slowdown_for_curled_perimeters"),
        ORCA_ONLY("enable_extra_bridge_layer"),
        ORCA_ONLY("thick_internal_bridges"),
        ORCA_ONLY("xy_hole_compensation"),
        ORCA_ONLY("align_infill_direction_to_model"),
        ORCA_ONLY("detect_narrow_internal_solid_infill"),
        ORCA_ONLY("detect_overhang_wall"),
        ORCA_ONLY("default_jerk"),
        ORCA_ONLY("gap_fill_target"),
        ORCA_ONLY("infill_combination_max_layer_height"),
        ORCA_ONLY("infill_jerk"),
        ORCA_ONLY("initial_layer_jerk"),
        ORCA_ONLY("initial_layer_min_bead_width"),
        ORCA_ONLY("inner_wall_jerk"),
        ORCA_ONLY("outer_wall_jerk"),
        ORCA_ONLY("overhang_reverse_internal_only"),
        ORCA_ONLY("role_based_wipe_speed"),
        ORCA_ONLY("seam_gap"),
        ORCA_ONLY("skirt_speed"),
        ORCA_ONLY("slow_down_for_layer_cooling"),
        ORCA_ONLY("small_area_infill_flow_compensation_model"),
        ORCA_ONLY("solid_infill_rotate_template"),
        ORCA_ONLY("support_remove_small_overhang"),
        ORCA_ONLY("top_surface_jerk"),
        ORCA_ONLY("travel_jerk"),
        ORCA_ONLY("wipe_speed"),
        ORCA_ONLY("exclude_object"),
        ORCA_ONLY("dont_filter_internal_bridges"),
    };
}

#undef DIRECT
#undef RENAMED
#undef XFORM
#undef ORCA_ONLY
#undef SKIP

} // namespace Luminary
