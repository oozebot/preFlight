///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationExpr.hpp"
#include "CalibrationFlow.hpp"
#include "CalibrationOutline.hpp"
#include "CalibrationPlate.hpp"
#include "CalibrationReach.hpp"
#include "CalibrationSchedule.hpp"

#include "luminary/config/catalog/MachineLimits.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/gcode/emit/SpeedLimits.hpp"
#include "luminary/gcode/emit/path/Wipe.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/hull/ConvexHull.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#include "luminary/mesh/slicer/TriangleMeshSlicer.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <fast_float.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

// ---- the compiled lists -------------------------------------------------------------------------------------

// What a test may set for its own print, and with which values
const CalibrationPrintKey PRINT_KEYS[] = {
    {"spiral_vase", CalibrationPreset::Print, false, 0., 1., true},
    // Above every speed a test prints, so the cooling slowdown cannot slow a band while the fan keeps the filament's
    // own settings
    {"min_print_speed", CalibrationPreset::Filament, true, 10000., 10000., true},
    // The engine turns it off for a test that sets a retraction by band, which prints its own retraction moves
    {"use_firmware_retraction", CalibrationPreset::Printer, false, 0., 0., false},
    {"max_volumetric_extrusion_rate_slope_positive", CalibrationPreset::Print, false, 0., 0., false},
    {"max_volumetric_extrusion_rate_slope_negative", CalibrationPreset::Print, false, 0., 0., false},
    {"filament_shrinkage_compensation_z", CalibrationPreset::Filament, true, 0., 0., false},
    {"wipe_tower", CalibrationPreset::Print, false, 0., 0., false},
    {"ooze_prevention", CalibrationPreset::Print, false, 0., 0., false},
    {"complete_objects", CalibrationPreset::Print, false, 0., 0., false},
    // 0 means no limit, as a speed test or a flow test sets it; above 0, the range of the Max flow field
    {"filament_max_volumetric_flow", CalibrationPreset::Filament, true, 0., 1000., false},
    {"filament_max_volumetric_flow_high_flow", CalibrationPreset::Filament, true, 0., 1000., false},
    // The engine turns Enable manual fan speeds off for a drawn test, because the parts of one line print as two
    // different roles
    {"enable_manual_fan_speeds", CalibrationPreset::Filament, true, 0., 0., false},
    // The engine turns Staggered inner seams off for every test that prints walls. It is a key of the object's
    // configuration, but the seam placer reads it from the print's own, so it is set for the print.
    {"staggered_inner_seams", CalibrationPreset::Print, false, 0., 0., false},
    // The retraction a test that sets one by band holds, written by the engine alone at the test's tool: a value the
    // firmware gives at the filament's override, a setting's default at the printer's key. Each takes the range its
    // value is held to, both ends included; a lift is the profile's lift with the firmware's added, so it has no upper
    // limit.
    {"filament_retract_length", CalibrationPreset::Filament, true, 0., 15., false},
    {"filament_retract_speed", CalibrationPreset::Filament, true, 1., 200., false},
    {"filament_deretract_speed", CalibrationPreset::Filament, true, 0., 200., false},
    {"filament_retract_restart_extra", CalibrationPreset::Filament, true, 0., 15., false},
    {"filament_retract_lift", CalibrationPreset::Filament, true, 0., std::numeric_limits<double>::infinity(), false},
    {"filament_travel_max_lift", CalibrationPreset::Filament, true, 0., std::numeric_limits<double>::infinity(), false},
    {"retract_length", CalibrationPreset::Printer, true, 0., 15., false},
    {"retract_speed", CalibrationPreset::Printer, true, 1., 200., false},
    {"deretract_speed", CalibrationPreset::Printer, true, 0., 200., false},
    {"retract_restart_extra", CalibrationPreset::Printer, true, 0., 15., false},
};

// One row for every key of the object's and the region's configuration: what a recipe may write on its objects
// or, for a key no recipe may use, the class of reason it is refused
const CalibrationObjectKey OBJECT_KEYS[] = {
    {"brim_separation", CalibrationObjectKeyClass::Allowed, 0.0, 5.0, 1.0, 0.0},
    {"brim_type", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"brim_width", CalibrationObjectKeyClass::Allowed, 0.0, 20.0, 1.0, 0.0},
    {"brim_ears_max_angle", CalibrationObjectKeyClass::Allowed, 0.0, 180.0, 1.0, 0.0},
    {"brim_ears_detection_length", CalibrationObjectKeyClass::Allowed, 0.0, 10.0, 1.0, 0.0},
    {"color_mixing_base_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"color_mixing_base_layers", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"dont_support_bridges", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"elefant_foot_compensation", CalibrationObjectKeyClass::Allowed, 0.0, 2.0, 1.0, 0.0},
    {"extrusion_width_percent_of_nozzle", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"avoid_crossing_perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"avoid_crossing_perimeters_max_detour", CalibrationObjectKeyClass::Allowed, 0.0, 1000.0, 0.0, 1000.0},
    {"only_retract_when_crossing_perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"avoid_crossing_curled_overhangs", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"first_layer_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"resolution", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"gcode_resolution", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"infill_first", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"external_seam_gap_distance", CalibrationObjectKeyClass::Allowed, -2.0, 2.0, -100.0, 100.0},
    {"seam_gap_distance", CalibrationObjectKeyClass::Allowed, -2.0, 2.0, -100.0, 100.0},
    {"auto_speed", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"max_print_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 0.0},
    {"max_volumetric_speed", CalibrationObjectKeyClass::Engine, 0., 0., 1., 0.},
    {"max_volumetric_flow", CalibrationObjectKeyClass::Engine, 0., 0., 1., 0.},
    {"bridge_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"default_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"external_perimeter_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"first_layer_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"first_layer_acceleration_over_raft", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"first_layer_speed_over_raft", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"first_layer_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"first_layer_infill_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"infill_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"overhang_external_perimeter_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"overhang_perimeter_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"perimeter_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"solid_infill_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"top_solid_infill_acceleration", CalibrationObjectKeyClass::Allowed, 100.0, 20000.0, 1.0, 0.0},
    {"interface_shells", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"layer_height", CalibrationObjectKeyClass::Allowed, 0.04, 2.0, 1.0, 0.0},
    {"mmu_segmented_region_max_width", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"mmu_segmented_region_interlocking_depth", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"raft_contact_distance", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"raft_expansion", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"raft_first_layer_density", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"raft_first_layer_expansion", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"raft_layers", CalibrationObjectKeyClass::Engine, 0., 0., 1., 0.},
    // The engine sets Aligned on the objects of every test that prints walls
    {"seam_position", CalibrationObjectKeyClass::Engine, 0., 0., 1., 0.},
    // The seam placer reads it from the print, where the engine sets it, so a value on the objects would do nothing
    {"staggered_inner_seams", CalibrationObjectKeyClass::Engine, 0., 0., 1., 0.},
    {"slice_closing_radius", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"slicing_mode", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"perimeter_generator", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"wall_transition_length", CalibrationObjectKeyClass::Allowed, 0.05, 5.0, 10.0, 500.0},
    {"wall_transition_filter_deviation", CalibrationObjectKeyClass::Allowed, 0.0, 2.0, 0.0, 100.0},
    {"wall_transition_angle", CalibrationObjectKeyClass::Allowed, 1.0, 59.0, 1.0, 0.0},
    {"wall_distribution_count", CalibrationObjectKeyClass::Allowed, 1.0, 20.0, 1.0, 0.0},
    {"min_feature_size", CalibrationObjectKeyClass::Allowed, 0.1, 2.0, 25.0, 100.0},
    {"min_bead_width", CalibrationObjectKeyClass::Allowed, 0.05, 2.0, 10.0, 150.0},
    {"min_wall_length", CalibrationObjectKeyClass::Allowed, 0.0, 10.0, 0.0, 1000.0},
    {"support_material", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"support_material_auto", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_buildplate_only", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_contact_distance", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_contact_distance_custom", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_top_contact_extrusion_width", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_bottom_contact_distance", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_bottom_contact_extrusion_width", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_enforce_layers", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"support_material_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"support_material_extrusion_width", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_extrusion_width", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_contact_loops", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"support_material_interface_layers", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_bottom_interface_layers", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_spacing", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_speed", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_pattern", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_bridge_no_gap", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_interface_pattern", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_closing_radius", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_min_area", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_spacing", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_speed", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_style", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_alerts", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_threshold", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_with_sheath", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_material_xy_spacing", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_angle_slow", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_trunk_consolidation", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_canopy_density", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_max_canopy_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_plant_on_model", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_trunk_diameter", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_trunk_diameter_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_trunk_distance", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_baobab_min_opening", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_angle_slow", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_branch_diameter", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_branch_diameter_angle", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_branch_diameter_double_wall", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_top_rate", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_branch_distance", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_tip_diameter", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"support_tree_min_opening", CalibrationObjectKeyClass::OutsideTheBody, 0., 0., 1., 0.},
    {"xy_size_compensation", CalibrationObjectKeyClass::Allowed, -2.0, 2.0, 1.0, 0.0},
    {"wipe_into_objects", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_beam", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_beam_width", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_orientation", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_beam_layer_count", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_depth", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_boundary_avoidance", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"automatic_infill_combination", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"automatic_infill_combination_max_layer_height", CalibrationObjectKeyClass::Allowed, 0.04, 2.0, 10.0, 100.0},
    {"bridge_angle", CalibrationObjectKeyClass::Allowed, 0.0, 360.0, 1.0, 0.0},
    {"bridge_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"bottom_solid_layers", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"bottom_solid_min_thickness", CalibrationObjectKeyClass::Allowed, 0.0, 10.0, 1.0, 0.0},
    {"bridge_flow_ratio", CalibrationObjectKeyClass::Allowed, 0.1, 2.0, 1.0, 0.0},
    {"bridge_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 0.0},
    {"overhang_external_perimeter_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"overhang_perimeter_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"ensure_vertical_shell_thickness", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"over_bridge_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"top_fill_pattern", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"bottom_fill_pattern", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"external_perimeter_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"external_perimeter_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"enable_dynamic_overhang_speeds", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"overhang_speed_0", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"overhang_speed_1", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"overhang_speed_2", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"overhang_speed_3", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"external_overhang_speed_0", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"external_overhang_speed_1", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"external_overhang_speed_2", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"external_overhang_speed_3", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"external_perimeters_first", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"extra_perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"extra_perimeters_on_overhangs", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"fill_angle", CalibrationObjectKeyClass::Allowed, 0.0, 360.0, 1.0, 0.0},
    {"fill_density", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"fill_pattern", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin_thickness", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"fuzzy_skin_point_dist", CalibrationObjectKeyClass::Allowed, 0.1, 10.0, 1.0, 0.0},
    {"fuzzy_skin_first_layer", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"fuzzy_skin_noise_type", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin_mode", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin_scale", CalibrationObjectKeyClass::Allowed, 0.1, 100.0, 1.0, 0.0},
    {"fuzzy_skin_octaves", CalibrationObjectKeyClass::Allowed, 1.0, 10.0, 1.0, 0.0},
    {"fuzzy_skin_persistence", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"fuzzy_skin_point_placement", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin_painted_perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"fuzzy_skin_on_top", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"fuzzy_skin_visibility_detection", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"perimeter_compression", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"max_perimeter_width", CalibrationObjectKeyClass::Allowed, 100.0, 300.0, 1.0, 0.0},
    {"thin_wall_precision", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"infill_anchor", CalibrationObjectKeyClass::Allowed, 0.0, 1000.0, 0.0, 2000.0},
    {"infill_anchor_max", CalibrationObjectKeyClass::Allowed, 0.0, 1000.0, 0.0, 2000.0},
    {"infill_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"infill_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"infill_every_layers", CalibrationObjectKeyClass::Allowed, 1.0, 10.0, 1.0, 0.0},
    {"infill_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 100.0},
    {"external_perimeter_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 100.0},
    {"perimeter_perimeter_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 80.0},
    {"bridge_infill_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 80.0},
    {"bridge_infill_perimeter_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 100.0},
    {"infill_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 0.0},
    {"interlock_perimeters_enabled", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"interlock_perimeter_count", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlock_regular_perimeters", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlock_solid_layers_top", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlock_solid_layers_bottom", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlock_perimeter_overlap", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"interlocking_perimeter_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"interlock_flow_detection", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"serpentine_enabled", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"serpentine_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"serpentine_overlap", CalibrationObjectKeyClass::Allowed, -1.0, 1.0, -100.0, 100.0},
    {"serpentine_max_bead", CalibrationObjectKeyClass::Allowed, 100.0, 250.0, 1.0, 0.0},
    {"serpentine_relaxed", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"serpentine_spacing", CalibrationObjectKeyClass::Allowed, 0.5, 100.0, 1.0, 0.0},
    {"serpentine_outer_loop", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"serpentine_limit_depth", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"serpentine_depth", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"serpentine_solid_surfaces", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"serpentine_ridges", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"serpentine_aim", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"ironing", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"ironing_type", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"ironing_flowrate", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"ironing_spacing", CalibrationObjectKeyClass::Allowed, 0.05, 2.0, 1.0, 0.0},
    {"ironing_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 0.0},
    {"overhangs", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"perimeter_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"perimeter_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"perimeter_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 0.0},
    {"perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"print_flow_ratio", CalibrationObjectKeyClass::Allowed, 50.0, 150.0, 1.0, 0.0},
    {"small_perimeter_diameter", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"small_perimeter_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"solid_infill_below_area", CalibrationObjectKeyClass::Allowed, 0.0, 10000.0, 1.0, 0.0},
    {"solid_infill_extruder", CalibrationObjectKeyClass::Extruder, 0., 0., 1., 0.},
    {"solid_infill_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"solid_infill_every_layers", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"solid_fill_pattern", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"solid_infill_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"top_infill_extrusion_width", CalibrationObjectKeyClass::Allowed, 0.1, 5.0, 1.0, 0.0},
    {"top_solid_layers", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"top_solid_min_thickness", CalibrationObjectKeyClass::Allowed, 0.0, 10.0, 1.0, 0.0},
    {"top_surface_flow_reduction", CalibrationObjectKeyClass::Allowed, 0.0, 20.0, 1.0, 0.0},
    {"top_surface_visibility_detection", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"merge_top_solid_infills", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"narrow_to_athena", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"narrow_to_athena_threshold", CalibrationObjectKeyClass::Allowed, 1.0, 10.0, 1.0, 0.0},
    {"narrow_to_athena_top_bottom", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"top_solid_infill_speed", CalibrationObjectKeyClass::Allowed, 1.0, 1000.0, 1.0, 100.0},
    {"wipe_into_infill", CalibrationObjectKeyClass::SecondExtruder, 0., 0., 1., 0.},
    {"top_one_perimeter_type", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"only_one_perimeter_first_layer", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"seam_type", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"seam_notch_width", CalibrationObjectKeyClass::Allowed, 0.5, 3.0, 1.0, 0.0},
    {"seam_notch_angle", CalibrationObjectKeyClass::Allowed, 0.0, 90.0, 1.0, 0.0},
    {"scarf_seam_placement", CalibrationObjectKeyClass::Allowed, 0.0, 0.0, 1.0, 0.0},
    {"scarf_seam_only_on_smooth", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"scarf_seam_start_height", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"scarf_seam_entire_loop", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
    {"scarf_seam_length", CalibrationObjectKeyClass::Allowed, 0.0, 100.0, 1.0, 0.0},
    {"scarf_seam_max_segment_length", CalibrationObjectKeyClass::Allowed, 0.15, 10.0, 1.0, 0.0},
    {"scarf_seam_on_inner_perimeters", CalibrationObjectKeyClass::Allowed, 0.0, 1.0, 1.0, 0.0},
};

// ---- the resolver's constants ---------------------------------------------------------------------------------

// The sweep's own flow number lies this far above the fastest band's flow, in percent: that flow is nominal, and a
// wall the generator widens carries more. Safe range 10 to 50.
constexpr double CAL_FLOW_LIMIT_HEADROOM_PERCENT = 20.;
// The bounds of the two flow fields, in mm3/s
constexpr double MAX_FLOW_LOWEST = 0.1;
constexpr double MAX_FLOW_HIGHEST = 1000.;
constexpr double MIN_FLOW_LOWEST = 0.;
constexpr double MIN_FLOW_HIGHEST = 1000.;
// The most values a sweep may have on each axis
constexpr double HEIGHT_VALUES_CAP = 60.;
constexpr double COPY_VALUES_CAP = 25.;
constexpr double CELL_VALUES_CAP = 60.;
// The most triangles a built body may have
constexpr uint64_t STACK_TRIANGLES_CAP = 2000000;
// The most digits of seam paint a built test may carry. The seam code reads a part's paint into an array of 40
// bytes an entry, one for every triangle of the part and one more for every digit but the first of each painted
// triangle, and reserves it whole before it reads: 8,000,000 digits are 320 MB beside the part's own triangles,
// which are 80 MB at STACK_TRIANGLES_CAP. The paint's bits are numbered by an int: 8,000,000 digits are
// 32,000,000 bits, a 67th of what an int numbers.
constexpr uint64_t STACK_PAINT_CAP = 8000000;
// The largest number a band may show where an expression works it out. Written with six decimals it is 1e18
// millionths, which a whole number of 64 bits holds.
constexpr double SHOWN_MOST = 1e12;
// The action whose bands and first layer the extruder's maximum nozzle temperature bounds
constexpr const char *NOZZLE_TEMPERATURE = "nozzle_temperature";
// The ids of the two flow fields a speed sweep generates
constexpr const char *FLOW_LIMIT_ID = "flow_limit";
constexpr const char *FLOW_FLOOR_ID = "flow_floor";
// The id of the Rotation field every test has
constexpr const char *ROTATION_ID = "rotation";
// The filament's flow limit: only a flow test's result goes into it
constexpr const char *FLOW_LIMIT_KEY = "filament_max_volumetric_flow";
// The three values a flow test's range sets in each band, so that no recipe may write them
constexpr const char *FLOW_BAND_KEYS[] = {"layer_height", "external_perimeter_extrusion_width", "perimeter_speed"};
// What the engine writes on a flow test's objects, so that the band's flow is the flow to enter: Flow ratio 100%, the
// outer wall and small perimeters at 100% of Perimeters, and Top surface flow reduction 0%, so that the top layer's
// walls print the band's flow as well
constexpr const char *FLOW_ENGINE_KEYS[] = {"print_flow_ratio", "external_perimeter_speed", "small_perimeter_speed",
                                            "top_surface_flow_reduction"};
// What the engine writes on the objects of one fixed mesh standing on a base, so that the base's layers and no others
// are solid: Bottom solid layers at the base's count of layers, no minimum thickness, and Ensure vertical shell
// thickness, Serpentine and ironing off, since a bottom count above 0 switches each of them on above the base. No recipe
// may write them.
constexpr const char *BASE_ENGINE_KEYS[] = {"bottom_solid_layers", "bottom_solid_min_thickness",
                                            "ensure_vertical_shell_thickness", "serpentine_enabled", "ironing"};
// mm: how far the first layer of a body over a base may reach past the base's last layer, which leaves for the
// rounding of the two cuts only
constexpr double BASE_REACH_MM = 0.01;
// A point closer than this to an outline of the bed is on it, in mm
constexpr double BED_EDGE_TOLERANCE_MM = 1e-6;
// A length within this of a whole millimetre or of another length counts as on it, in mm, so that a sum formed in
// double precision is rounded and compared as its exact value would be
constexpr double LAYOUT_TOLERANCE_MM = 1e-9;
// The action this build sweeps by cell; it sweeps every other action by height
constexpr const char *PRESSURE_ADVANCE = "pressure_advance";
// A swept value counts as a whole number of its command's steps when it is within this many steps of one
constexpr double COMMAND_STEP_TOLERANCE = 1e-6;
// The two patterns a paths body draws
constexpr const char *PA_LINES = "pa_lines";
constexpr const char *PA_PATTERN = "pa_pattern";
// The largest count a field of a pattern may have, so that its cast to int is defined; the generator checks the real
// bounds
constexpr double PATTERN_COUNT_MAX = 1000.;

// The nine speeds the engine computes from the flow limit when they are automatic, each before the speeds that
// are percentages of it
constexpr const char *AUTOMATIC_SPEEDS[] = {
    "perimeter_speed", "external_perimeter_speed", "small_perimeter_speed",
    "infill_speed",    "solid_infill_speed",       "top_solid_infill_speed",
    "bridge_speed",    "support_material_speed",   "support_material_interface_speed"};

// The seven of them whose number Auto speed ignores
bool governed_by_auto_speed(std::string_view key)
{
    return key != "small_perimeter_speed" && key != "bridge_speed";
}

// The wall roles a speed sweep drives: the key the role takes its speed from and the key of its width
struct WallRole
{
    const char *speed_key;
    const char *width_key;
};
constexpr WallRole WALL_ROLES[] = {{"perimeter_speed", "perimeter_extrusion_width"},
                                   {"external_perimeter_speed", "external_perimeter_extrusion_width"}};

// A field a pattern is drawn from
struct PatternField
{
    const char *name; // as the recipe writes it
    bool whole;       // a count
    int least = 0;    // the lowest count the guard lets through; not used when the field is not a count
};
// The fields of each pattern, in the order the guard reads them
constexpr PatternField LINES_FIELDS[] = {{"layers", true, DRAWN_MIN_LAYERS},
                                         {"line_spacing_mm", false},
                                         {"slow_length_mm", false},
                                         {"fast_length_mm", false}};
constexpr PatternField CORNERS_FIELDS[] = {{"layers", true, DRAWN_MIN_LAYERS},
                                           {"walls", true},
                                           {"side_length_mm", false},
                                           {"corner_angle_deg", false},
                                           {"group_gap_mm", false}};

bool pinned_by_drawn_body(std::string_view key)
{
    const std::vector<CalibrationDrawnKey> &keys = calibration_drawn_keys();
    return std::any_of(keys.begin(), keys.end(),
                       [key](const CalibrationDrawnKey &pinned) { return key == pinned.key; });
}

// The token a cause carries for each way the generator can refuse a pattern
const char *refusal_token(DrawnRefusal refusal)
{
    switch (refusal)
    {
    case DrawnRefusal::Bounds:
        return "bounds";
    case DrawnRefusal::Number:
        return "number";
    case DrawnRefusal::Spacing:
        return "spacing";
    case DrawnRefusal::Size:
        return "size";
    case DrawnRefusal::Layout:
        return "layout";
    case DrawnRefusal::None:
        break;
    }
    return "";
}

// ---- reading a configuration ----------------------------------------------------------------------------------

const CalibrationObjectKey *object_row(std::string_view key)
{
    for (const CalibrationObjectKey &row : calibration_object_keys())
        if (key == row.key)
            return &row;
    return nullptr;
}

const CalibrationPrintKey *print_row(std::string_view key)
{
    for (const CalibrationPrintKey &row : calibration_print_keys())
        if (key == row.key)
            return &row;
    return nullptr;
}

std::optional<double> finite_value(double value)
{
    if (!std::isfinite(value))
        return std::nullopt;
    return value;
}

// A key the resolver reads, and goes on without when the presets do not have it. No cause says so, so it is
// counted. The bed, the extruder count and the names an expression reads are read separately, because without them
// the resolver refuses.
const ConfigOption *preset_option(const ConfigBase &config, const std::string &key)
{
    const ConfigOption *option = config.option(key);
    if (option == nullptr)
        DBG_COUNT_LOAD("CAL_PRESET_KEY_MISSING");
    return option;
}

// The same for one type: a key stored with another type returns null and is not counted
template<class Option>
const Option *preset_option_of(const ConfigBase &config, const std::string &key)
{
    const ConfigOption *option = preset_option(config, key);
    return option == nullptr || option->type() != Option::static_type() ? nullptr : static_cast<const Option *>(option);
}

// A key whose value is one number, a count, a percentage, a switch or a choice, read as a number
std::optional<double> scalar(const ConfigBase &config, const std::string &key)
{
    const ConfigOption *option = preset_option(config, key);
    if (option == nullptr || option->is_nil())
        return std::nullopt;
    switch (option->type())
    {
    case coFloat:
    case coPercent:
        return finite_value(option->getFloat());
    case coInt:
    case coEnum:
        return double(option->getInt());
    case coBool:
        return option->getBool() ? 1. : 0.;
    default:
        return std::nullopt;
    }
}

// A key whose value is a list, read at an index as the engine reads it: a short list repeats its first value
std::optional<double> listed(const ConfigBase &config, const std::string &key, size_t index)
{
    const ConfigOption *option = preset_option(config, key);
    if (option == nullptr)
        return std::nullopt;
    if (const auto *numbers = dynamic_cast<const ConfigOptionVector<double> *>(option))
    {
        if (numbers->values.empty() || numbers->is_nil(index))
            return std::nullopt;
        return finite_value(numbers->get_at(index));
    }
    if (const auto *counts = dynamic_cast<const ConfigOptionVector<int> *>(option))
    {
        if (counts->values.empty() || counts->is_nil(index))
            return std::nullopt;
        return double(counts->get_at(index));
    }
    if (const auto *switches = dynamic_cast<const ConfigOptionVector<unsigned char> *>(option))
    {
        if (switches->values.empty() || switches->is_nil(index))
            return std::nullopt;
        return switches->get_at(index) != 0 ? 1. : 0.;
    }
    return std::nullopt;
}

// A speed or a length in absolute terms: a percentage is taken of the key it is a share of, as the engine takes it
std::optional<double> absolute(const ConfigBase &config, const std::string &key, int depth = 0)
{
    const ConfigOption *option = preset_option(config, key);
    if (option == nullptr || depth > 8)
        return std::nullopt;
    if (option->type() != coFloatOrPercent)
        return scalar(config, key);
    const auto *value = static_cast<const ConfigOptionFloatOrPercent *>(option);
    if (!value->percent)
        return finite_value(value->value);
    const ConfigOptionDef *def = print_config_def.get(key);
    if (def == nullptr || def->ratio_over.empty())
        return std::nullopt;
    const std::optional<double> over = absolute(config, def->ratio_over, depth + 1);
    if (!over)
        return std::nullopt;
    return finite_value(value->get_abs_value(*over));
}

// A setting's own bound, which the definition stores in single precision, as the decimal it was written as: seven
// significant digits, all a float carries, so that a bound written 0.1 comes back as 0.1 and not 0.100000001
double definition_bound(float bound)
{
    if (bound >= FLT_MAX)
        return std::numeric_limits<double>::infinity();
    if (bound <= -FLT_MAX)
        return -std::numeric_limits<double>::infinity();
    const double value = double(bound);
    if (value == 0.)
        return 0.;
    const double scale = std::pow(10., 6. - std::floor(std::log10(std::abs(value))));
    return std::round(value * scale) / scale;
}

// The two bounds of a parameter narrowed to those of the setting it is bound to: the setting's own, and its row's of
// the list of object keys where that row is of the class Allowed. An empty key and a key with no definition narrow
// nothing.
void narrow_to_setting(const std::string &key, double &lowest, double &highest)
{
    if (key.empty())
        return;
    if (const ConfigOptionDef *def = print_config_def.get(key))
    {
        lowest = std::max(lowest, definition_bound(def->min));
        highest = std::min(highest, definition_bound(def->max));
    }
    if (const CalibrationObjectKey *row = object_row(key);
        row != nullptr && row->key_class == CalibrationObjectKeyClass::Allowed)
    {
        lowest = std::max(lowest, row->min);
        highest = std::min(highest, row->max);
    }
}

// The option a number makes for a key of this definition; null for a type that takes no number
std::unique_ptr<ConfigOption> number_option(const ConfigOptionDef &def, double value, bool percent)
{
    switch (def.type)
    {
    case coInt:
        return std::make_unique<ConfigOptionInt>(int(std::lround(value)));
    case coFloat:
        return std::make_unique<ConfigOptionFloat>(value);
    case coPercent:
        return std::make_unique<ConfigOptionPercent>(value);
    case coFloatOrPercent:
        return std::make_unique<ConfigOptionFloatOrPercent>(value, percent);
    case coBool:
        return std::make_unique<ConfigOptionBool>(value != 0.);
    default:
        return nullptr;
    }
}

bool takes_number(ConfigOptionType type)
{
    return type == coInt || type == coFloat || type == coPercent || type == coFloatOrPercent;
}

// The text of a swept value, by a display format of a point, one digit and f, in the C locale
std::optional<int> format_decimals(const std::string &format)
{
    if (format.size() != 3 || format[0] != '.' || format[1] < '0' || format[1] > '6' || format[2] != 'f')
        return std::nullopt;
    return format[1] - '0';
}

// Formed from whole numbers, which no locale writes otherwise; a half rounds away from zero. A swept value is
// within its key's bounds, and a number an expression works out is at most SHOWN_MOST, so the scaled value fits a
// whole number of 64 bits.
std::string shown_value(double value, int decimals)
{
    long long scale = 1;
    for (int i = 0; i < decimals; ++i)
        scale *= 10;
    const long long scaled = std::llround(std::abs(value) * double(scale));
    std::string shown = std::to_string(scaled / scale);
    if (decimals > 0)
    {
        const std::string fraction = std::to_string(scaled % scale);
        shown += "." + std::string(size_t(decimals) - fraction.size(), '0') + fraction;
    }
    // A value that rounds to zero is shown with no sign
    if (value < 0. && scaled != 0)
        shown.insert(0, 1, '-');
    return shown;
}

std::string entry_of(const char *list, size_t index)
{
    return std::string(list) + "[" + std::to_string(index) + "]";
}

// ---- the bed ----------------------------------------------------------------------------------------------------

// Rounds to the nearest whole number, a half up at either sign; std::round would send -22.5 to -23
double to_nearest(double x)
{
    return std::floor(x + 0.5 + LAYOUT_TOLERANCE_MM);
}

// Rounds down to a whole number
double rounded_down(double x)
{
    return std::floor(x + LAYOUT_TOLERANCE_MM);
}

// The signed distance of p from the line through a and b, positive on its left
double side_of(const Vec2d &a, const Vec2d &b, const Vec2d &p)
{
    const Vec2d along = b - a;
    const double length = along.norm();
    if (length == 0.)
        return (p - a).norm();
    return (along.x() * (p.y() - a.y()) - along.y() * (p.x() - a.x())) / length;
}

double distance_to_segment(const Vec2d &a, const Vec2d &b, const Vec2d &p)
{
    const Vec2d along = b - a;
    const double squared = along.squaredNorm();
    const double t = squared == 0. ? 0. : std::clamp((p - a).dot(along) / squared, 0., 1.);
    return (a + t * along - p).norm();
}

// Inside the outline, or on it
bool inside_outline(const std::vector<Vec2d> &outline, const Vec2d &p)
{
    bool inside = false;
    for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++)
    {
        const Vec2d &a = outline[i];
        const Vec2d &b = outline[j];
        if (distance_to_segment(a, b, p) <= BED_EDGE_TOLERANCE_MM)
            return true;
        if ((a.y() > p.y()) != (b.y() > p.y()) && p.x() < (b.x() - a.x()) * (p.y() - a.y()) / (b.y() - a.y()) + a.x())
            inside = !inside;
    }
    return inside;
}

// Two segments that cross at a point inside both; segments that only touch do not cross
bool segments_cross(const Vec2d &a, const Vec2d &b, const Vec2d &c, const Vec2d &d)
{
    const auto apart = [](double s, double t)
    {
        return (s > BED_EDGE_TOLERANCE_MM && t < -BED_EDGE_TOLERANCE_MM) ||
               (s < -BED_EDGE_TOLERANCE_MM && t > BED_EDGE_TOLERANCE_MM);
    };
    return apart(side_of(c, d, a), side_of(c, d, b)) && apart(side_of(a, b, c), side_of(a, b, d));
}

// True when the rectangle lies inside the bed's outline, a round bed or a bed with a notch included
bool rectangle_on_bed(const std::vector<Vec2d> &outline, const Vec2d &lowest, const Vec2d &highest)
{
    if (outline.size() < 3)
        return false;
    const Vec2d corners[4] = {lowest, Vec2d(highest.x(), lowest.y()), highest, Vec2d(lowest.x(), highest.y())};
    for (const Vec2d &corner : corners)
        if (!inside_outline(outline, corner))
            return false;
    if (!inside_outline(outline, 0.5 * (lowest + highest)))
        return false;
    for (const Vec2d &vertex : outline)
        if (vertex.x() > lowest.x() + BED_EDGE_TOLERANCE_MM && vertex.x() < highest.x() - BED_EDGE_TOLERANCE_MM &&
            vertex.y() > lowest.y() + BED_EDGE_TOLERANCE_MM && vertex.y() < highest.y() - BED_EDGE_TOLERANCE_MM)
            return false;
    for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++)
        for (size_t k = 0; k < 4; ++k)
            if (segments_cross(outline[j], outline[i], corners[k], corners[(k + 1) % 4]))
                return false;
    return true;
}

// A wall speed swept by height, as a setting or as the wall speed state: of the recipe alone
bool speed_sweep_of(const CalibrationSweepSpec &sweep)
{
    if (sweep.axis != CalibrationAxis::Height)
        return false;
    if (sweep.vary.kind == CalibrationVaryKind::Setting)
        return sweep.vary.name == "perimeter_speed" || sweep.vary.name == "external_perimeter_speed";
    return sweep.vary.kind == CalibrationVaryKind::State && sweep.vary.name == "wall_speed";
}

// The command table's first row of the action, on whatever flavour, or null
const CalibrationCommandRow *first_command_row(std::string_view action)
{
    for (const CalibrationCommandRow &row : calibration_command_rows())
        if (action == row.action)
            return &row;
    return nullptr;
}

// True for an action whose entry in the list of actions is coded, so that a file may sweep it
bool action_coded(std::string_view action)
{
    for (const CalibrationActionDef &entry : calibration_actions())
        if (action == entry.name)
            return entry.coded;
    return false;
}

// True for an axis this build sweeps the action on: the pressure advance by cell and by height, every other action by
// height
bool action_axis_built(std::string_view action, CalibrationAxis axis)
{
    if (action == PRESSURE_ADVANCE)
        return axis == CalibrationAxis::Cell || axis == CalibrationAxis::Height;
    return axis == CalibrationAxis::Height;
}

// The pressure advance swept by height, of the recipe alone
bool pressure_advance_by_height(const CalibrationSweepSpec &sweep)
{
    return sweep.axis == CalibrationAxis::Height && sweep.vary.kind == CalibrationVaryKind::Action &&
           sweep.vary.name == PRESSURE_ADVANCE;
}

// A RepRapFirmware machine limit field read as the time estimate reads it: up to a semicolon, and only where it starts
// with its own command word. A field that still has its setting's default text is not set. Each letter's number is
// returned in its own place; a letter the field has no number for is not there.
struct LimitField
{
    std::optional<double> x, y, p, e, f, t;
};

LimitField limit_field(const ConfigBase &presets, const char *key, std::string_view command)
{
    LimitField field;
    const auto *option = presets.option<ConfigOptionString>(key);
    if (option == nullptr)
        return field;
    const ConfigOptionDef *def = print_config_def.get(key);
    const ConfigOptionString *own_default = def != nullptr ? def->get_default_value<ConfigOptionString>() : nullptr;
    if (own_default != nullptr && option->value == own_default->value)
        return field;
    std::string_view text(option->value);
    text = text.substr(0, text.find(';'));
    std::vector<std::string_view> words;
    for (size_t at = 0; at < text.size();)
    {
        at = text.find_first_not_of(" \t", at);
        if (at == std::string_view::npos)
            break;
        const size_t end = std::min(text.size(), text.find_first_of(" \t", at));
        words.push_back(text.substr(at, end - at));
        at = end;
    }
    const auto upper = [](char c)
    {
        return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
    };
    if (words.empty() || words.front().size() != command.size() ||
        !std::equal(command.begin(), command.end(), words.front().begin(),
                    [&upper](char a, char b) { return upper(a) == upper(b); }))
        return field;
    for (size_t i = 1; i < words.size(); ++i)
    {
        const std::string_view word = words[i];
        if (word.size() < 2)
            continue;
        double value = 0.;
        const char *end = word.data() + word.size();
        const auto read = fast_float::from_chars(word.data() + 1, end, value);
        if (read.ec != std::errc() || read.ptr != end || !std::isfinite(value))
            continue;
        switch (upper(word.front()))
        {
        case 'X':
            field.x = value;
            break;
        case 'Y':
            field.y = value;
            break;
        case 'P':
            field.p = value;
            break;
        case 'E':
            field.e = value;
            break;
        case 'F':
            field.f = value;
            break;
        case 'T':
            field.t = value;
            break;
        default:
            break;
        }
    }
    return field;
}

// The key of the setting where the printer's print acceleration limit is entered on its firmware's Machine limits page:
// Maximum acceleration when extruding on Marlin, Max acceleration on Klipper, M204 (Accel) on RepRapFirmware and
// oozeBot Rapid. Empty where the firmware has no Machine limits, where How to apply limits is Ignore, and where the
// presets lack either setting.
std::string acceleration_limit_field(const ConfigBase &presets)
{
    const std::optional<double> flavor_read = scalar(presets, "gcode_flavor");
    const std::optional<double> usage_read = scalar(presets, "machine_limits_usage");
    if (!flavor_read || !usage_read)
        return {};
    const GCodeFlavor flavor = GCodeFlavor(int(*flavor_read));
    if (!machine_limits_in_use(flavor, MachineLimitsUsage(int(*usage_read))))
        return {};
    switch (machine_limits_family(flavor))
    {
    case MachineLimitsFamily::Marlin:
        return "machine_max_acceleration_extruding";
    case MachineLimitsFamily::Klipper:
        return "machine_klipper_max_accel";
    case MachineLimitsFamily::RepRapFirmware:
        return "machine_rrf_m204";
    case MachineLimitsFamily::None:
        break;
    }
    return {};
}

// mm/s: a band is above a speed where its value is above the speed by more than this
constexpr double CAL_BAND_ABOVE_SPEED_MM_S = 1e-6;

// The words of the [CALACCEL] line's from=
const char *acceleration_from_word(CalibrationAccelerationFrom from)
{
    switch (from)
    {
    case CalibrationAccelerationFrom::none:
        return "none";
    case CalibrationAccelerationFrom::recipe:
        return "recipe";
    case CalibrationAccelerationFrom::profile:
        return "profile";
    case CalibrationAccelerationFrom::limit:
        return "limit";
    case CalibrationAccelerationFrom::assumed:
        return "assumed";
    }
    return "none";
}

// ---- the retraction a test holds, and the outline its seam spots lie on ---------------------------------------------

// A band's value counts as moved by its rounding where it moved by more than this, so the float noise of a sum of the
// start and its steps does not count
constexpr double STATE_VALUE_MOVED = 1e-9;
// Two numbers of a held value differ where they differ by more than this
constexpr double HELD_VALUE_DIFFERS = 1e-9;
// mm/s²: RepRapFirmware's own acceleration of the extruder, where M201 (Max accel) gives it no E
constexpr double RRF_DEFAULT_E_ACCELERATION = 500.;
// The wipe's own shares of the travel speed and of the retraction speed, so the warning reads the wipe as it prints
constexpr double WIPE_TRAVEL_SHARE = GCode::Wipe::TRAVEL_SHARE;
constexpr double WIPE_RETRACTION_SHARE = GCode::Wipe::RETRACTION_SHARE;
// mm: a seam spot this near a point of its loop is on that point, and a point this near the one before it repeats it
constexpr double SPOT_ON_POINT_MM = 1e-4;
// degrees: a straight stretch of an outline goes on across a point where the outline has turned by no more than this
// from the stretch's first direction. Safe range 0.1 to 5.
constexpr double STRETCH_TURN_DEG = 1.;

// The words of a [CALRETRACT] line's from=
const char *retraction_source_word(CalibrationRetractionSource source)
{
    switch (source)
    {
    case CalibrationRetractionSource::Firmware:
        return "firmware";
    case CalibrationRetractionSource::Filament:
        return "filament";
    case CalibrationRetractionSource::Printer:
        return "printer";
    case CalibrationRetractionSource::Default:
        return "default";
    }
    return "printer";
}

// The words of a [CALRETRACT] line's why=
const char *firmware_miss_word(CalibrationFirmwareMiss miss)
{
    switch (miss)
    {
    case CalibrationFirmwareMiss::None:
        return "none";
    case CalibrationFirmwareMiss::NotAsked:
        return "firmware_retraction_off";
    case CalibrationFirmwareMiss::NoField:
        return "no_field";
    case CalibrationFirmwareMiss::LimitsIgnored:
        return "limits_ignored";
    case CalibrationFirmwareMiss::FieldEmpty:
        return "field_empty";
    case CalibrationFirmwareMiss::NotTheCommand:
        return "not_m207";
    case CalibrationFirmwareMiss::OtherTool:
        return "other_tool";
    case CalibrationFirmwareMiss::WordUnread:
        return "word_unread";
    case CalibrationFirmwareMiss::LetterMissing:
        return "letter_missing";
    case CalibrationFirmwareMiss::LetterDefault:
        return "letter_default";
    case CalibrationFirmwareMiss::OutOfRange:
        return "out_of_range";
    }
    return "none";
}

// A per-extruder setting's own default, as its definition has it
double setting_default(const std::string &key)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    const auto *numbers = def != nullptr ? def->get_default_value<ConfigOptionFloats>() : nullptr;
    return numbers != nullptr && !numbers->values.empty() ? numbers->values.front() : 0.;
}

// The first of the firmware's retraction commands that a G-code text has as a word, a line's comment left out, in
// upper case; none where it has none
std::optional<std::string> firmware_retraction_word(std::string_view text)
{
    static const std::string_view words[] = {"M207", "M208", "M209", "G10", "G11"};
    const auto upper = [](char c)
    {
        return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
    };
    for (size_t start = 0; start < text.size();)
    {
        const size_t end = std::min(text.size(), text.find('\n', start));
        std::string_view line = text.substr(start, end - start);
        line = line.substr(0, line.find(';'));
        for (size_t at = 0; at < line.size();)
        {
            at = line.find_first_not_of(" \t\r", at);
            if (at == std::string_view::npos)
                break;
            const size_t stop = std::min(line.size(), line.find_first_of(" \t\r", at));
            const std::string_view word = line.substr(at, stop - at);
            for (const std::string_view command : words)
                if (word.size() == command.size() && std::equal(command.begin(), command.end(), word.begin(),
                                                                [&upper](char a, char b) { return a == upper(b); }))
                    return std::string(command);
            at = stop;
        }
        start = end + 1;
    }
    return std::nullopt;
}

// The distance from p to the nearest point of a closed ring
double distance_to_ring(const std::vector<Vec2d> &ring, const Vec2d &p)
{
    double nearest = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < ring.size(); ++i)
        nearest = std::min(nearest, distance_to_segment(ring[i], ring[(i + 1) % ring.size()], p));
    return nearest;
}

// The shorter of the two straight stretches of a closed ring that leave its point nearest p: each runs along the ring
// from that point, one way round and the other, until the ring turns by more than STRETCH_TURN_DEG from the stretch's
// first direction. A length is measured with X and Y each times its scale.
double shorter_stretch(const std::vector<Vec2d> &ring, const Vec2d &p, const Vec2d &scale)
{
    std::vector<Vec2d> points;
    for (const Vec2d &point : ring)
        if (points.empty() || (point - points.back()).norm() > SPOT_ON_POINT_MM)
            points.push_back(point);
    while (points.size() > 1 && (points.front() - points.back()).norm() <= SPOT_ON_POINT_MM)
        points.pop_back();
    if (points.size() < 2)
        return 0.;
    // The ring's point nearest p, put on the ring where it is none of its points
    size_t edge = 0;
    double along = 0.;
    double nearest = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < points.size(); ++i)
    {
        const Vec2d &a = points[i];
        const Vec2d step = points[(i + 1) % points.size()] - a;
        const double squared = step.squaredNorm();
        const double t = squared == 0. ? 0. : std::clamp((p - a).dot(step) / squared, 0., 1.);
        const double distance = (a + t * step - p).norm();
        if (distance < nearest)
        {
            nearest = distance;
            edge = i;
            along = t;
        }
    }
    const size_t next = (edge + 1) % points.size();
    const Vec2d on = points[edge] + along * (points[next] - points[edge]);
    size_t start = edge;
    if ((on - points[next]).norm() <= SPOT_ON_POINT_MM)
        start = next;
    else if ((on - points[edge]).norm() > SPOT_ON_POINT_MM)
    {
        points.insert(points.begin() + std::ptrdiff_t(edge + 1), on);
        start = edge + 1;
    }
    const size_t count = points.size();
    const double straight = std::cos(STRETCH_TURN_DEG * PI / 180.);
    const auto stretch = [&](size_t turn)
    {
        const Vec2d first = (points[(start + turn) % count] - points[start]).normalized();
        double length = 0.;
        for (size_t at = start, k = 0; k < count; ++k)
        {
            const size_t to = (at + turn) % count;
            const Vec2d piece = points[to] - points[at];
            if (piece.normalized().dot(first) < straight)
                break;
            length += piece.cwiseProduct(scale).norm();
            at = to;
        }
        return length;
    };
    // One way round is a step of 1, the other a step of count - 1
    return std::min(stretch(1), stretch(count - 1));
}

// ---- the resolver -----------------------------------------------------------------------------------------------

class Resolver
{
public:
    // file is the recipe of the test's file where recipe is a copy made from it for the printer's firmware, and null
    // where recipe is the file's own recipe
    Resolver(const CalibrationRecipe &recipe, const CalibrationCommitted &committed, const DynamicPrintConfig &presets,
             const CalibrationRecipe *file)
        : m_recipe(recipe)
        , m_file(file != nullptr ? *file : recipe)
        , m_committed(committed)
        , m_presets(presets)
        , m_sweep(recipe.sweep)
    {
        m_lookup = [this](std::string_view name, int index)
        {
            return this->lookup(name, index);
        };
    }

    CalibrationResolveResult run()
    {
        CalibrationResolved &resolved = m_result.resolved;
        resolved.extruder = m_committed.extruder;
        resolved.sweep = sweep_kind();
        resolved.flow_test = m_sweep.vary.kind == CalibrationVaryKind::Flow;
        resolved.swept = resolved.flow_test ? std::string("flow") : m_sweep.vary.name;
        // Of the recipe alone, written before anything is tested
        resolved.speed_sweep = is_speed_sweep();

        if (!ids_known())
            return stop();
        if (const std::optional<std::string> field = lacking_field())
        {
            not_in_this_build(*field);
            return stop();
        }
        if (const std::optional<std::string> field = refused_by_reader())
        {
            resolver_guard(*field);
            return stop();
        }
        if (!spots_on_loops())
            return stop();
        // The print's keys are read from the recipe and the committed extruder alone, so a test stopped for its swept
        // key or for its extruder still lists them
        print_overrides();
        // A flow test's bead is tested before the parameters, since the file's fields start at flow_base
        if (!swept_key_carried() || !extruder_present() || !flow_heights_held())
            return stop();
        command_row();
        if (!parameters() || !count() || !base() || !swept_values() || !action_args() || !recipe_overrides())
            return stop();
        flavour_has_command();
        bands_below_maximum();
        bands_above_printer_limit();
        resolved.layer_height = scalar(m_objects, "layer_height").value_or(0.);
        resolved.first_layer_height = absolute(m_presets, "first_layer_height").value_or(0.);
        if (!drawn())
            return stop();
        copies_from_second_layer();

        resolved.bands = std::move(m_bands);
        resolved.action_args = std::move(m_action_args);
        resolved.base = m_base;
        resolved.bands_from_second_layer = m_bands_from_second_layer;
        resolved.band_layers = m_band_layers;
        resolved.band_height = double(m_band_layers) * printed_layer_height();
        resolved.marks = m_marks;
        // A test with ridges whose file marks its body as leaning: the check after slicing leaves out the place its
        // leaning faces pass
        resolved.body_leans = !resolved.marks.empty() && m_recipe.body.leans;
        // A flow test's ranges take in each band's ridge, so a ridge prints its band's flow
        resolved.marks_at_band_value = resolved.flow_test;
        held_retraction();
        // A drawn body is its pattern's box; a fixed mesh is its mesh's box with a raised number on top; a column is
        // the box of its corners until a sized one is resized; a stack is as wide and as deep as its mesh's box, joined
        // with its base mesh's box where it stands on one
        if (m_drawn_size)
            resolved.body_size = *m_drawn_size;
        else if (const CalibrationMesh *fixed = fixed_mesh())
        {
            const Vec3d box = fixed->highest - fixed->lowest;
            resolved.body_size = Vec3d(box.x(), box.y(), *m_body_height + raised_height(resolved.layer_height));
        }
        else if (m_recipe.body.kind == CalibrationBodyKind::Tower &&
                 m_recipe.body.shape == CalibrationTowerShape::Column)
        {
            const Vec2d box = body_box();
            resolved.body_size = Vec3d(box.x(), box.y(), *m_body_height);
        }
        else
        {
            const CalibrationMesh *stacked = stacked_mesh();
            const CalibrationMesh *base_mesh = m_recipe.body.base.empty() ? nullptr : m_recipe.mesh(m_recipe.body.base);
            Vec3d footprint = stacked != nullptr ? Vec3d(stacked->highest - stacked->lowest) : m_recipe.body.size_mm;
            if (stacked != nullptr && base_mesh != nullptr)
                footprint = stacked->highest.cwiseMax(base_mesh->highest) - stacked->lowest.cwiseMin(base_mesh->lowest);
            resolved.body_size = Vec3d(footprint.x(), footprint.y(), *m_body_height);
        }
        const Vec2d file_box(resolved.body_size.x(), resolved.body_size.y());
        engine_overrides();
        resolved.overrides = std::move(m_overrides);
        flows();
        // The Rotation field's entry, the last of the parameters in force, as the window lists it last
        resolved.params.push_back({ROTATION_ID, resolved.rotation, "", "", m_typed_rotation.has_value()});
        drawn_speeds();
        ridges();
        walls_acceleration();
        size_wanted();
        fit();
        flow_maximum();
        flow_lines();
        seam_spots(file_box);
        return std::move(m_result);
    }

private:
    // ---- the kind of test

    CalibrationSweep sweep_kind() const
    {
        if (m_sweep.axis == CalibrationAxis::Cell)
            return CalibrationSweep::Cells;
        if (m_sweep.vary.kind == CalibrationVaryKind::Flow)
            return CalibrationSweep::FlowByHeight;
        if (m_sweep.vary.kind == CalibrationVaryKind::Action)
            return CalibrationSweep::Action;
        if (m_sweep.vary.kind == CalibrationVaryKind::State)
            return CalibrationSweep::State;
        return m_sweep.axis == CalibrationAxis::Copy ? CalibrationSweep::SettingByCopy
                                                     : CalibrationSweep::SettingByHeight;
    }

    // A wall speed swept by height, as a setting or as the wall speed state
    bool is_speed_sweep() const { return speed_sweep_of(m_sweep); }

    // The table's row of the state the test sets by band; null for any other sweep and for a state with no row
    const CalibrationStateRow *state_row() const
    {
        if (m_sweep.vary.kind != CalibrationVaryKind::State)
            return nullptr;
        for (const CalibrationStateRow &row : calibration_states())
            if (m_sweep.vary.name == row.name)
                return &row;
        return nullptr;
    }

    // A test that sets a retraction by band: every state the table has is a part of a retraction
    bool sets_retraction() const { return state_row() != nullptr; }

    // A sweep by height with ridges: each band is a whole number of the profile's own layers from the top of the first
    // layer, and its ridge is its first layer
    bool laid_on_layers() const { return m_recipe.marks && m_sweep.axis == CalibrationAxis::Height; }

    bool speed_test() const { return m_result.resolved.speed_sweep; }

    // A key the engine writes on a flow test's objects, which therefore counts as the recipe's
    bool engine_sets(std::string_view key) const
    {
        return m_result.resolved.flow_test && std::any_of(std::begin(FLOW_ENGINE_KEYS), std::end(FLOW_ENGINE_KEYS),
                                                          [key](const char *written) { return key == written; });
    }

    // ---- the ids of the committed values

    // Edited entries whose id is not one of the test's add one cause per id, in the order of each id's first entry,
    // and a variant that is not one of the recipe's adds one more after them. Whether the test has an id depends only
    // on the recipe and the committed values, so this is checked before anything else. An entry that is not edited is
    // not read. An id is the test's where the file's recipe has it. An edited value of a parameter the file has and the
    // recipe in force does not read is passed over: it is not resolved and stays among the committed values, for the
    // firmware or the build that reads it. Each such id is counted once.
    bool ids_known()
    {
        std::vector<std::string> unknown_ids;
        std::vector<std::string> passed_over;
        for (const CalibrationParamValue &param : m_committed.params)
        {
            if (!param.edited || calibration_has_parameter(m_recipe, param.id) ||
                std::find(unknown_ids.begin(), unknown_ids.end(), param.id) != unknown_ids.end() ||
                std::find(passed_over.begin(), passed_over.end(), param.id) != passed_over.end())
                continue;
            if (calibration_has_parameter(m_file, param.id))
            {
                passed_over.push_back(param.id);
                DBG_COUNT_LOAD("CAL_COMMITTED_NOT_IN_FORCE");
                continue;
            }
            unknown_ids.push_back(param.id);
            cause(CalibrationCode::unknown_parameter, {"param", calibration_token(param.id)});
        }
        const std::string &variant = m_committed.variant;
        if (!variant.empty() && std::none_of(m_recipe.variants.begin(), m_recipe.variants.end(),
                                             [&](const CalibrationVariant &entry) { return entry.id == variant; }))
            cause(CalibrationCode::unknown_parameter, {"variant", calibration_token(variant)});
        return m_result.causes.empty();
    }

    // ---- what this build lacks

    // The first field of the recipe that uses a mechanism this build does not have, in the order of their list
    std::optional<std::string> lacking_field() const
    {
        const CalibrationRecipe &recipe = m_recipe;
        const CalibrationBody &body = recipe.body;
        // A flow test's bands are laid on layers by height with ridges, with no base, which a flow has no row to hold
        // to. Each band's range sets its layer height, outer wall width and wall speed, and the engine writes the four
        // keys that make the band's flow the flow to enter, so no recipe may write any of the seven.
        if (m_result.resolved.flow_test)
        {
            if (m_sweep.axis != CalibrationAxis::Height)
                return std::string("sweeps[0].vary.flow");
            if (!recipe.marks)
                return std::string("marks");
            if (m_sweep.base)
                return std::string("sweeps[0].base");
            for (const char *key : FLOW_BAND_KEYS)
                if (recipe_names(key))
                    return "overrides." + std::string(key);
            for (const char *key : FLOW_ENGINE_KEYS)
                if (recipe_names(key))
                    return "overrides." + std::string(key);
        }
        // An action on the list whose entry is not coded, or that is swept on an axis other than the one this build
        // sweeps it on
        if (m_sweep.vary.kind == CalibrationVaryKind::Action && calibration_action_listed(m_sweep.vary.name) &&
            (!action_coded(m_sweep.vary.name) || !action_axis_built(m_sweep.vary.name, m_sweep.axis)))
            return std::string("sweeps[0].vary.action");
        // A ridge is the first layer of its band, so a sweep by height with ridges lays its bands on the profile's own
        // layers from the top of the first layer, which prints with the profile's own settings, and is read by
        // counting the ridges. The pressure advance is written before the first layer change line, so its first layer
        // prints at the engine's value and its bands begin on the second layer: it takes the same fields with ridges or
        // without, since only ridges lay bands on the layers. A stack of one mesh is built where its bands are laid on
        // the layers, one copy of the mesh for each band, but not under a pressure advance with no ridges and not for a
        // flow test.
        if (laid_on_layers() || pressure_advance_by_height(m_sweep))
        {
            if (m_sweep.base)
                return std::string("sweeps[0].base");
            if (m_sweep.first_layer)
                return std::string("sweeps[0].first_layer");
            if (!body.per_band.empty() && (!laid_on_layers() || m_result.resolved.flow_test))
                return std::string("body.per_band");
            if (recipe.labels)
                return std::string("labels");
            // A skip is the height of a base mesh, which the base's own row below holds to the bodies it is built under
            if (m_sweep.skip_mm > 0. && body.base.empty())
                return std::string("sweeps[0].skip_mm");
            if (recipe_names("layer_height"))
                return std::string("overrides.layer_height");
            if (recipe.read.kind != CalibrationReadKind::Band || !recipe.marks)
                return std::string("read.kind");
        }
        // A test read by count is read by its ridges
        if (recipe.read.kind == CalibrationReadKind::Band && !recipe.marks)
            return std::string("read.kind");
        // A ridge marks the start of a band, and only a sweep by height has bands. It is built on a tower, a box or a
        // column, on one fixed mesh or on a stack of one mesh, and the engine alone sets Enable dynamic overhang speeds
        // beside it.
        const bool stack = body.kind == CalibrationBodyKind::Model && !body.per_band.empty();
        if (recipe.marks)
        {
            if (m_sweep.axis != CalibrationAxis::Height ||
                (body.kind != CalibrationBodyKind::Tower && !one_fixed_mesh() && !stack))
                return std::string("marks");
            if (recipe_names("enable_dynamic_overhang_speeds"))
                return std::string("overrides.enable_dynamic_overhang_speeds");
        }
        // A band's height apart from band_mm is a number of layers, which only ridges lay
        if (m_sweep.band_height && !laid_on_layers())
            return std::string("sweeps[0].band_height");
        // A nozzle temperature sweep's value under the bands is its first layer's, never a base of its own
        if (nozzle_temperature_sweep() && m_sweep.base)
            return std::string("sweeps[0].base");
        // One fixed mesh is built as copies, each with its own value of a setting, or with ridges, stretched in Z to
        // the height its bands need. With no ridges nothing says how its height and its bands meet. Copies are built
        // only of one fixed mesh.
        const bool fixed = one_fixed_mesh();
        const bool copy = m_sweep.axis == CalibrationAxis::Copy;
        if (fixed && !copy && !recipe.marks)
            return std::string("body.object");
        if (copy && (m_sweep.vary.kind != CalibrationVaryKind::Setting || !fixed))
            return std::string("sweeps[0].axis");
        // Nothing stands outside the copies, and a copy without its own number cannot be told from its neighbour once
        // either is moved
        if (copy && m_sweep.base)
            return std::string("sweeps[0].base");
        if (copy && !recipe.labels)
            return std::string("labels");
        if (copy && recipe.labels->every > 1)
            return std::string("labels.every");
        // Drawn numbers are built only on a paths body, raised numbers only on the top face of one fixed mesh, and a
        // number on the bottom face only on one fixed mesh: on a stack, every band's number above the first would be
        // cut into the joint between two bands, inside the body
        const bool drawn_on_paths = recipe.labels && recipe.labels->mode == CalibrationLabelMode::Drawn &&
                                    body.kind == CalibrationBodyKind::Paths;
        const bool raised_on_top = recipe.labels && recipe.labels->mode == CalibrationLabelMode::Raise && fixed &&
                                   recipe.labels->anchor && recipe.labels->anchor->face == CalibrationFace::PlusZ;
        if (recipe.labels && recipe.labels->mode != CalibrationLabelMode::Engrave && !drawn_on_paths && !raised_on_top)
            return std::string("labels.mode");
        if (recipe.labels && recipe.labels->anchor && recipe.labels->anchor->face == CalibrationFace::MinusZ && !fixed)
            return std::string("labels.mode");
        // Variants are built where the printer's Extruder type chooses among them
        if (!recipe.variants.empty() && !calibration_variants_by_extruder_type(recipe))
            return std::string("variants");
        // A state is set by band where the table has a row of it
        if (m_sweep.vary.kind == CalibrationVaryKind::State && state_row() == nullptr)
            return std::string("sweeps[0].vary.state");
        // Numbers with no anchor are engraved on a box's front face, and a column may have a corner there
        if (body.kind == CalibrationBodyKind::Tower && body.shape == CalibrationTowerShape::Column && recipe.labels)
            return std::string("labels");
        // The size is one scale of one body: a tower or one fixed mesh swept by height, on no base. Numbers on a resized
        // body are not built.
        if (recipe.sized &&
            (m_sweep.axis != CalibrationAxis::Height || (body.kind != CalibrationBodyKind::Tower && !fixed) ||
             recipe.labels || !body.base.empty()))
            return std::string("sized");
        for (const CalibrationPrintOverrideSpec &entry : recipe.print_overrides)
            if (entry.key == "spiral_vase" && entry.value != 0.)
                return std::string("print_overrides.spiral_vase");
        for (size_t i = 0; i < recipe.params.size(); ++i)
            if (recipe.params[i].type == CalibrationParamType::Choice)
                return entry_of("params", i) + ".type";
        if (m_sweep.vary.kind == CalibrationVaryKind::ByFlavor)
            return std::string("sweeps[0].vary.by_flavor");
        if (!recipe.hold_actions.empty())
            return std::string("hold_actions");
        if (!recipe.requirements.empty())
            return std::string("requires");
        // A number repeated up one mesh at a pitch
        if (recipe.labels && recipe.labels->anchor && recipe.labels->anchor->pitch_mm)
            return std::string("labels.anchor.pitch_mm");
        // A number repeated up one mesh can only come from an anchor's pitch, which the row above already refuses
        if (body.kind == CalibrationBodyKind::Chips)
            return std::string("body.kind");
        // A base mesh is built under a stack for an action swept with a first layer, and under one fixed mesh with
        // ridges for a state swept by height
        const bool stack_on_base = m_sweep.vary.kind == CalibrationVaryKind::Action && m_sweep.first_layer;
        const bool state_on_base = fixed && laid_on_layers() && m_sweep.vary.kind == CalibrationVaryKind::State;
        if (!body.base.empty() && !stack_on_base && !state_on_base)
            return std::string("body.base");
        if (const std::optional<std::string> field = bottom_named_on_base())
            return field;
        // Only a flow test finds the filament's flow limit
        if (!m_result.resolved.flow_test && !recipe.read.belongs_in.empty() &&
            recipe.read.belongs_in.front() == FLOW_LIMIT_KEY)
            return std::string("read.belongs_in");
        // The last row of the list: any body that is not a tower, a stack, one fixed mesh or a paths body, which
        // includes a model body that names no mesh
        if (body.kind != CalibrationBodyKind::Tower && !stack && !fixed && body.kind != CalibrationBodyKind::Paths)
            return std::string("body.kind");
        return std::nullopt;
    }

    // The first field with a value the reader would refuse. No recipe the reader returns has one, and a recipe made
    // another way that has one builds nothing either.
    std::optional<std::string> refused_by_reader() const
    {
        const CalibrationRecipe &recipe = m_recipe;
        if (!m_sweep.values)
            return std::string("sweeps[0].values");
        if (!m_sweep.display)
            return std::string("sweeps[0].display");
        if (!format_decimals(m_sweep.display->format))
            return std::string("sweeps[0].display.format");
        for (const CalibrationPrintOverrideSpec &entry : recipe.print_overrides)
        {
            const CalibrationPrintKey *row = print_row(entry.key);
            // Written so that a value that is not a number fails it too
            if (row == nullptr || !row->recipe_may_write || !(entry.value >= row->min && entry.value <= row->max))
                return "print_overrides." + entry.key;
        }
        // A stack, a base or a fixed mesh whose mesh is not in the recipe, and a number anchored on any object but the
        // body's own mesh: the stacked one, or else the fixed one
        if (!recipe.body.per_band.empty() && recipe.mesh(recipe.body.per_band) == nullptr)
            return std::string("body.per_band");
        if (!recipe.body.base.empty() && recipe.mesh(recipe.body.base) == nullptr)
            return std::string("body.base");
        if (one_fixed_mesh() && recipe.mesh(recipe.body.object) == nullptr)
            return std::string("body.object");
        // A model body is one fixed mesh or a stack, never both
        if (!recipe.body.object.empty() && !recipe.body.per_band.empty())
            return std::string("body.object");
        const std::string own = !recipe.body.per_band.empty() ? recipe.body.per_band
                                : one_fixed_mesh()            ? recipe.body.object
                                                              : std::string();
        if (recipe.labels && recipe.labels->anchor && (own.empty() || recipe.labels->anchor->object != own))
            return std::string("labels.anchor.object");
        if (m_sweep.vary.kind == CalibrationVaryKind::Setting && !swept_row())
            return std::string("sweeps[0].vary.setting");
        // A body with a seam line, from its spot or from its file's paint, may not sweep a key that moves its wall off
        // the line
        if ((!recipe.body.seams.empty() || paints_seam()) && m_sweep.vary.kind == CalibrationVaryKind::Setting &&
            calibration_moves_wall_off_seam_line(m_sweep.vary.name))
            return std::string("sweeps[0].vary.setting");
        if (m_sweep.vary.kind == CalibrationVaryKind::Action && !calibration_action_listed(m_sweep.vary.name))
            return std::string("sweeps[0].vary.action");
        if (m_sweep.vary.kind == CalibrationVaryKind::Action && !args_of_row())
            return std::string("sweeps[0].vary.args");
        // The first layer's value on anything but an action swept by height, beside a base, or under bands a skip lifts
        // with no base mesh under the stack
        if (m_sweep.first_layer &&
            (m_sweep.vary.kind != CalibrationVaryKind::Action || m_sweep.axis != CalibrationAxis::Height ||
             m_sweep.base || (m_sweep.skip_mm > 0. && recipe.body.base.empty())))
            return std::string("sweeps[0].first_layer");
        // Only a paths body may be swept by cell, and a paths body must be
        const bool paths = recipe.body.kind == CalibrationBodyKind::Paths;
        if (paths != (m_sweep.axis == CalibrationAxis::Cell))
            return std::string("sweeps[0].axis");
        // A sweep by cell has no base: every path above the first layer belongs to a cell
        if (m_sweep.axis == CalibrationAxis::Cell && m_sweep.base)
            return std::string("sweeps[0].base");
        if (paths)
            if (const std::optional<std::string> field = refused_drawn_field())
                return field;
        // An override the list refuses; on a paths body, a key the engine sets itself; beside a seam line, from a spot or
        // from the file's paint, a key that moves the wall off the line
        const bool seam_line = !recipe.body.seams.empty() || paints_seam();
        for (const CalibrationOverride &entry : recipe.overrides)
            if (!override_takes(entry) || (paths && pinned_by_drawn_body(entry.key)) ||
                (seam_line && calibration_moves_wall_off_seam_line(entry.key)))
                return "overrides." + entry.key;
        return std::nullopt;
    }

    // The first field of a paths body that cannot be passed to the generator: a pattern it does not draw; a field on
    // the pattern's list that is missing, an expression or not a finite number, or a count that is not a whole number
    // from the field's least count to PATTERN_COUNT_MAX; a labels.every below 1; numbers that are not drawn. A field
    // that is not on the list is not read.
    std::optional<std::string> refused_drawn_field() const
    {
        const CalibrationRecipe &recipe = m_recipe;
        const bool lines = recipe.body.pattern == PA_LINES;
        if (!lines && recipe.body.pattern != PA_PATTERN)
            return std::string("body.pattern");
        const std::span<const PatternField> fields = lines ? std::span<const PatternField>(LINES_FIELDS)
                                                           : std::span<const PatternField>(CORNERS_FIELDS);
        for (const PatternField &field : fields)
        {
            const auto found = recipe.body.pattern_fields.find(field.name);
            const bool readable = found != recipe.body.pattern_fields.end() && !found->second.is_expression() &&
                                  std::isfinite(found->second.literal);
            const double value = readable ? found->second.literal : 0.;
            if (!readable || (field.whole && (!(value >= double(field.least) && value <= PATTERN_COUNT_MAX) ||
                                              value != std::floor(value))))
                return "body." + std::string(field.name);
        }
        if (recipe.labels && recipe.labels->every < 1)
            return std::string("labels.every");
        // lacking_field has already refused raised numbers, so the only mode refused here is Engrave: a paths body
        // needs Drawn
        if (recipe.labels && recipe.labels->mode != CalibrationLabelMode::Drawn)
            return std::string("labels.mode");
        return std::nullopt;
    }

    // The swept key's row, when the list allows the key and the key takes a number
    const CalibrationObjectKey *swept_row() const
    {
        const CalibrationObjectKey *row = object_row(m_sweep.vary.name);
        const ConfigOptionDef *def = print_config_def.get(m_sweep.vary.name);
        if (row == nullptr || row->key_class != CalibrationObjectKeyClass::Allowed || def == nullptr ||
            !takes_number(def->type))
            return nullptr;
        return row;
    }

    // True when the recipe has exactly the arguments of the action's first row in the command table: one entry for
    // each, by its name, and every name an entry reads is the swept value or a parameter of the recipe
    bool args_of_row() const
    {
        const CalibrationCommandRow *row = first_command_row(m_sweep.vary.name);
        const std::vector<CalibrationArg> &args = m_sweep.vary.args;
        if (row == nullptr || args.size() != row->args.size())
            return false;
        for (const CalibrationCommandArg &wanted : row->args)
            if (recipe_arg(wanted.name) == nullptr)
                return false;
        for (const CalibrationArg &arg : args)
            if (!arg.ref.empty() && arg.ref != "value" &&
                std::none_of(m_recipe.params.begin(), m_recipe.params.end(),
                             [&arg](const CalibrationParam &param) { return param.id == arg.ref; }))
                return false;
        return true;
    }

    // The recipe's argument of that name, or null
    const CalibrationArg *recipe_arg(std::string_view name) const
    {
        for (const CalibrationArg &arg : m_sweep.vary.args)
            if (arg.name == name)
                return &arg;
        return nullptr;
    }

    bool nozzle_temperature_sweep() const
    {
        return m_sweep.vary.kind == CalibrationVaryKind::Action && m_sweep.vary.name == NOZZLE_TEMPERATURE;
    }

    // The stacked body's mesh, or null for a body that stacks none
    const CalibrationMesh *stacked_mesh() const
    {
        return m_recipe.body.per_band.empty() ? nullptr : m_recipe.mesh(m_recipe.body.per_band);
    }

    // A model body of one fixed mesh: it names an object and stacks nothing, on a base or on none
    bool one_fixed_mesh() const
    {
        const CalibrationBody &body = m_recipe.body;
        return body.kind == CalibrationBodyKind::Model && !body.object.empty() && body.per_band.empty();
    }

    // One fixed mesh standing on a base mesh
    bool fixed_on_base() const { return one_fixed_mesh() && !m_recipe.body.base.empty(); }

    // The base under one fixed mesh, or null for any other body
    const CalibrationMesh *base_under_fixed() const
    {
        return fixed_on_base() ? m_recipe.mesh(m_recipe.body.base) : nullptr;
    }

    // The key of BASE_ENGINE_KEYS a recipe names on one fixed mesh laid on layers over a base, counted; none where it
    // names none. The engine writes all five there: a recipe's own count could leave the base hollow under the pillars,
    // and a minimum thickness, Ensure vertical shell thickness, Serpentine or ironing could print more than walls above
    // the base.
    std::optional<std::string> bottom_named_on_base() const
    {
        if (!fixed_on_base() || !laid_on_layers())
            return std::nullopt;
        for (const char *key : BASE_ENGINE_KEYS)
            if (recipe_names(key))
            {
                DBG_COUNT_LOAD("CAL_BASE_HOLLOW");
                return "overrides." + std::string(key);
            }
        return std::nullopt;
    }

    // The fixed mesh, or null for any other body
    const CalibrationMesh *fixed_mesh() const
    {
        return one_fixed_mesh() ? m_recipe.mesh(m_recipe.body.object) : nullptr;
    }

    // How far a raised number stands above the top face: its depth in whole layers of the objects, at least one, or
    // the depth as written when the layer height is not above 0. Any other number adds no height.
    double raised_height(double layer) const
    {
        if (!m_recipe.labels || m_recipe.labels->mode != CalibrationLabelMode::Raise)
            return 0.;
        const double depth = m_recipe.labels->depth_mm;
        if (!(layer > 0.))
            return depth;
        return std::max(1., to_nearest(depth / layer)) * layer;
    }

    // True when the list allows the override's key and the key's type accepts the kind of value the entry has
    static bool override_takes(const CalibrationOverride &entry)
    {
        const CalibrationObjectKey *row = object_row(entry.key);
        const ConfigOptionDef *def = print_config_def.get(entry.key);
        if (row == nullptr || row->key_class != CalibrationObjectKeyClass::Allowed || def == nullptr)
            return false;
        switch (entry.kind)
        {
        case CalibrationOverrideKind::Switch:
            return def->type == coBool;
        case CalibrationOverrideKind::Number:
        case CalibrationOverrideKind::Expression:
            return takes_number(def->type);
        case CalibrationOverrideKind::Percent:
            return def->type == coPercent || def->type == coFloatOrPercent;
        case CalibrationOverrideKind::Choice:
            return def->type == coEnum;
        }
        return false;
    }

    bool not_in_this_build(const std::string &field)
    {
        DBG_COUNT_LOAD("CAL_NOT_IN_THIS_BUILD");
        cause(CalibrationCode::not_in_this_build, {field});
        return false;
    }

    // A recipe made past the reader may contain what the reader refuses. It builds nothing and gets the same cause as
    // a mechanism this build lacks, with a counter of its own, because the cause says which field it is and not that
    // the reader let it through.
    bool resolver_guard(const std::string &field)
    {
        DBG_COUNT_LOAD("CAL_RESOLVER_GUARD");
        cause(CalibrationCode::not_in_this_build, {field});
        return false;
    }

    // ---- the printer and the axis

    bool swept_key_carried()
    {
        if (m_sweep.vary.kind != CalibrationVaryKind::Setting)
            return true;
        // A setting cannot be swept by cell, because the cells are paths of one object
        if (m_sweep.axis != CalibrationAxis::Cell)
        {
            const OverrideScope scope = m_sweep.axis == CalibrationAxis::Height ? OverrideScope::LayerRange
                                                                                : OverrideScope::Object;
            if (overridable_at(scope, m_sweep.vary.name))
                return true;
        }
        DBG_COUNT_LOAD("CAL_KEY_NOT_SWEEPABLE");
        cause(CalibrationCode::key_not_sweepable, {m_sweep.vary.name, calibration_axis_token(m_sweep.axis)});
        return false;
    }

    // Each copy prints its first layer with the profile's own value and its value from the second layer up, on a
    // height range of its object. A key that no height range can carry stays on the object, so each copy prints its
    // value on the first layer too, and the resolve is counted.
    void copies_from_second_layer()
    {
        if (m_result.resolved.sweep != CalibrationSweep::SettingByCopy)
            return;
        if (overridable_at(OverrideScope::LayerRange, m_sweep.vary.name))
        {
            m_bands_from_second_layer = true;
            return;
        }
        DBG_COUNT_LOAD("CAL_COPY_VALUE_ON_FIRST_LAYER");
    }

    size_t extruder_count() const
    {
        const auto *nozzles = dynamic_cast<const ConfigOptionVector<double> *>(m_presets.option("nozzle_diameter"));
        return nozzles == nullptr ? 0 : nozzles->values.size();
    }

    bool extruder_present()
    {
        const size_t extruders = extruder_count();
        if (m_committed.extruder >= 0 && size_t(m_committed.extruder) < extruders)
            return true;
        cause(CalibrationCode::extruder_not_present, {calibration_number_token(double(m_committed.extruder) + 1.),
                                                      calibration_number_token(double(extruders))});
        return false;
    }

    size_t tool() const { return size_t(m_committed.extruder); }

    // ---- a flow test's bead

    // The nozzle and the two layer height limits at the test's tool, from which every bead of a flow test follows
    struct FlowNozzle
    {
        double nozzle = 0.;
        double lowest = 0.;  // Min layer height
        double highest = 0.; // Max layer height, 0 for no limit
    };

    FlowNozzle flow_nozzle() const
    {
        return {listed(m_presets, "nozzle_diameter", tool()).value_or(0.),
                listed(m_presets, "min_layer_height", tool()).value_or(0.),
                listed(m_presets, "max_layer_height", tool()).value_or(0.)};
    }

    std::optional<CalibrationFlowBounds> flow_bounds() const
    {
        const FlowNozzle at = flow_nozzle();
        return calibration_flow_bounds(at.nozzle, at.lowest, at.highest);
    }

    // A flow test's Min layer height above 0.75 of the nozzle is refused with the setting, its value and that bound,
    // before any band is made. Where the nozzle gives no bead for any other reason, band 1 has none.
    bool flow_heights_held()
    {
        if (!m_result.resolved.flow_test)
            return true;
        const FlowNozzle at = flow_nozzle();
        if (std::isfinite(at.nozzle) && at.nozzle > 0. &&
            calibration_flow_min_height_above_nozzle(at.nozzle, at.lowest))
        {
            DBG_COUNT_LOAD("CAL_FLOW_MIN_HEIGHT_ABOVE_NOZZLE");
            // The bound as the rule compares it: rounded down to a hundredth
            const double top = std::floor(CAL_FLOW_TALLEST_NOZZLES * at.nozzle / CAL_FLOW_HEIGHT_GRID_MM + 1e-9) /
                               std::round(1. / CAL_FLOW_HEIGHT_GRID_MM);
            return out_of_bounds("setting", "min_layer_height", at.lowest, "max", top);
        }
        if (!flow_bounds())
            return no_bead(0);
        return true;
    }

    // A band of a flow test that has no bead is refused at that band
    bool no_bead(size_t band)
    {
        DBG_COUNT_LOAD("CAL_FLOW_NO_BEAD");
        return cause(CalibrationCode::result_not_finite,
                     {"sweeps[0].values.start", calibration_number_token(double(band) + 1.)});
    }

    // ---- the command of an action sweep

    // The command table's row of the swept action on the printer's flavour, the argument whose bounds the bands must
    // be within, and on a nozzle temperature sweep the extruder's maximum. When the flavour has no row, the action's
    // first row sets the bounds.
    void command_row()
    {
        if (m_sweep.vary.kind != CalibrationVaryKind::Action)
            return;
        const ConfigOption *flavour = preset_option(m_presets, "gcode_flavor");
        if (flavour != nullptr && flavour->type() == coEnum)
        {
            m_flavour = flavour->serialize();
            m_row = calibration_command_row(m_sweep.vary.name, GCodeFlavor(flavour->getInt()));
        }
        const CalibrationCommandRow *bounds = m_row != nullptr ? m_row : first_command_row(m_sweep.vary.name);
        if (bounds != nullptr && !bounds->args.empty())
        {
            // The argument the recipe sets to the swept value, or else the row's first
            m_swept_arg = &bounds->args.front();
            for (const CalibrationCommandArg &arg : bounds->args)
                if (const CalibrationArg *given = recipe_arg(arg.name); given != nullptr && given->ref == "value")
                {
                    m_swept_arg = &arg;
                    break;
                }
        }
        if (nozzle_temperature_sweep())
            m_maximum = listed(m_presets, "nozzle_temperature_max", tool()).value_or(0.);
    }

    // Checks a value of the swept argument. It must be within the command's bounds; it is then rounded when the
    // command expects a whole number, and otherwise it must be a whole number of steps of the command's last decimal
    // and is set to exactly that. A maximum above 0 and below the command's own upper bound replaces that bound, and
    // a value above it is counted.
    bool command_value(double &value, const char *kind, const std::string &name, double maximum)
    {
        double lowest = -std::numeric_limits<double>::infinity();
        double highest = std::numeric_limits<double>::infinity();
        if (m_swept_arg != nullptr)
        {
            lowest = m_swept_arg->min;
            highest = m_swept_arg->max;
        }
        const bool by_maximum = maximum > 0. && maximum < highest;
        if (by_maximum)
            highest = maximum;
        if (by_maximum && !(value < lowest) && value > highest)
            DBG_COUNT_LOAD("CAL_VALUE_ABOVE_MAX_TEMPERATURE");
        if (!held_to(kind, name, value, lowest, highest))
            return false;
        if (m_swept_arg != nullptr && m_swept_arg->whole)
            value = std::round(value);
        else if (m_swept_arg != nullptr)
        {
            // The power of ten is built by repeated multiplication, and the value is set to nearest / power, which is
            // the double the command's written decimals read back as
            double power = 1.;
            for (int i = 0; i < m_swept_arg->decimals; ++i)
                power *= 10.;
            const double scaled = value * power;
            const double nearest = std::round(scaled);
            if (!(std::abs(scaled - nearest) <= COMMAND_STEP_TOLERANCE))
                return out_of_bounds(kind, name, value, "step", 1. / power);
            value = nearest / power;
        }
        return true;
    }

    // One entry per argument of the printer's row, in the row's order, from the recipe's argument of the same name:
    // the swept value, or a constant that must be within the argument's bounds and is then rounded when the command
    // expects a whole number. A parameter is refused under its own field, and a number under its field in the recipe.
    bool action_args()
    {
        if (m_row == nullptr)
            return true;
        std::vector<CalibrationActionArg> args;
        for (const CalibrationCommandArg &wanted : m_row->args)
        {
            const CalibrationArg *given = recipe_arg(wanted.name);
            // Every row of an action has the same arguments as its first row, which the recipe has already been checked
            // against, so this is a guard
            if (given == nullptr)
                return resolver_guard("sweeps[0].vary.args");
            CalibrationActionArg arg;
            arg.name = wanted.name;
            arg.swept = given->ref == "value";
            if (!arg.swept)
            {
                const std::optional<double> constant = given->ref.empty() ? finite_value(given->number)
                                                                          : lookup(given->ref, -1);
                if (!constant)
                    return cause(CalibrationCode::result_not_finite, {"sweeps[0].vary.args." + given->name});
                double value = *constant;
                const std::string name = given->ref.empty() ? "sweeps[0].vary.args." + given->name : given->ref;
                if (!held_to("param", name, value, wanted.min, wanted.max))
                    return false;
                if (wanted.whole)
                    value = std::round(value);
                arg.value = value;
            }
            args.push_back(std::move(arg));
        }
        m_action_args = std::move(args);
        return true;
    }

    // A printer whose flavour has no command for the action: built and refused
    void flavour_has_command()
    {
        if (m_sweep.vary.kind != CalibrationVaryKind::Action || m_row != nullptr)
            return;
        DBG_COUNT_LOAD("CAL_ACTION_UNAVAILABLE");
        cause(CalibrationCode::flavor_not_supported, {calibration_token(m_flavour)});
    }

    // The first band above the extruder's maximum nozzle temperature where that is above 0: built and refused. The
    // maximum is the configuration's at the tool, never a parameter of the recipe.
    void bands_below_maximum()
    {
        if (!(m_maximum > 0.))
            return;
        for (size_t k = 0; k < m_bands.size(); ++k)
            if (m_bands[k].value > m_maximum)
            {
                DBG_COUNT_LOAD("CAL_VALUE_ABOVE_MAX_TEMPERATURE");
                const std::pair<std::string, std::string> tokens = calibration_compared_tokens(m_bands[k].value,
                                                                                               m_maximum);
                cause(CalibrationCode::value_above_max_nozzle_temperature,
                      {calibration_number_token(double(k) + 1.), tokens.first, tokens.second});
                return;
            }
    }

    // Counts the bands above the printer's own value of the swept command's limit, where the printer's row names a
    // limit and the profile has a value for it. The [CALLIMIT] line is written even where no band is above the value.
    // Nothing is refused and nothing is written to the printer from it: on most profiles the value is a shipped
    // default, and a firmware may take a band above it. A band is compared at the command's decimals, as its step is
    // checked, so a band that the sum of its steps puts a hair past the value is not above it.
    void bands_above_printer_limit()
    {
        if (m_row == nullptr || m_row->limit == nullptr || *m_row->limit == '\0' || m_swept_arg == nullptr)
            return;
        const CalibrationLimit limit = calibration_limit(m_presets, m_row->limit);
        if (limit.key.empty())
            return;
        double power = 1.;
        if (!m_swept_arg->whole)
            for (int i = 0; i < m_swept_arg->decimals; ++i)
                power *= 10.;
        size_t above = 0;
        for (const CalibrationBand &band : m_bands)
            if ((band.value - limit.value) * power > COMMAND_STEP_TOLERANCE)
            {
                DBG_COUNT_LOAD("CAL_BAND_ABOVE_PRINTER_LIMIT");
                ++above;
            }
        dbg_log(DBG_PERIMETERS, 0., "CALLIMIT", "action=%s key=%s value=%s bands_above=%zu", m_sweep.vary.name.c_str(),
                limit.key.c_str(), calibration_number_token(limit.value).c_str(), above);
    }

    // ---- what the test sets for its print

    void print_overrides()
    {
        std::vector<CalibrationPrintOverride> &out = m_result.resolved.print_overrides;
        const auto write = [&](const std::string &key, double value)
        {
            const CalibrationPrintKey *row = print_row(key);
            out.push_back({key, row != nullptr && row->at_tool ? m_committed.extruder : -1, value});
        };
        bool names_spiral_vase = false;
        for (const CalibrationPrintOverrideSpec &entry : m_recipe.print_overrides)
        {
            write(entry.key, entry.value);
            names_spiral_vase = names_spiral_vase || entry.key == "spiral_vase";
        }
        if (!names_spiral_vase)
            write("spiral_vase", 0.);
        write("wipe_tower", 0.);
        write("ooze_prevention", 0.);
        write("complete_objects", 0.);
        const bool drawn_body = m_recipe.body.kind == CalibrationBodyKind::Paths;
        // Staggered inner seams is off for every test that prints walls: it moves a seam, and beside Seam type Regular,
        // which the engine sets on the objects, it would also stagger the first inner wall where a profile has it on
        if (!drawn_body)
            write("staggered_inner_seams", 0.);
        if (m_sweep.axis == CalibrationAxis::Height)
            write("filament_shrinkage_compensation_z", 0.);
        // The pressure equalizer is off for a speed sweep and a flow test, and for a drawn body, where it would turn the
        // jump between a line's slow and fast parts into a ramp. It is off where the test sweeps the pressure advance,
        // because it smooths the very changes of flow that test reads, and where the recipe is sized, because it starts
        // a wall on a ramp of feed rates and the size is worked out for one.
        const bool sweeps_pressure_advance = m_sweep.vary.kind == CalibrationVaryKind::Action &&
                                             m_sweep.vary.name == PRESSURE_ADVANCE;
        const bool flow_test = m_result.resolved.flow_test;
        if (m_result.resolved.speed_sweep || flow_test || drawn_body || sweeps_pressure_advance || m_recipe.sized)
        {
            write("max_volumetric_extrusion_rate_slope_positive", 0.);
            write("max_volumetric_extrusion_rate_slope_negative", 0.);
        }
        // A fan speed by role would write a fan command between the parts of a drawn line
        if (drawn_body)
            write("enable_manual_fan_speeds", 0.);
        // A retraction set by band is preFlight's own moves: the firmware's retraction has one length and one speed
        if (sets_retraction())
            write("use_firmware_retraction", 0.);
        // A speed test's print has no flow limit, and neither has a flow test's, whose result is that limit
        if (speed_test() || flow_test)
        {
            write("filament_max_volumetric_flow", 0.);
            write("filament_max_volumetric_flow_high_flow", 0.);
        }
    }

    // ---- the parameters

    const CalibrationParamValue *typed(std::string_view id) const
    {
        for (const CalibrationParamValue &param : m_committed.params)
            if (param.edited && param.id == id)
                return &param;
        return nullptr;
    }

    // When the resolver stops, the parameters it had already put in force are kept, and every other committed value
    // is added
    void keep_committed()
    {
        std::vector<CalibrationParamValue> &params = m_result.resolved.params;
        for (const CalibrationParamValue &param : m_committed.params)
        {
            if (!param.edited || !calibration_has_parameter(m_recipe, param.id))
                continue;
            const bool held = std::any_of(params.begin(), params.end(),
                                          [&](const CalibrationParamValue &kept) { return kept.id == param.id; });
            if (!held)
                params.push_back(param);
        }
    }

    // Nothing is built: no band, the four flow numbers 0, and the parameters with what was committed
    CalibrationResolveResult stop()
    {
        keep_committed();
        return std::move(m_result);
    }

    // A parameter's value, or the reason it has none; the value is pushed in force when it has one
    bool parameters()
    {
        std::vector<CalibrationParamValue> &params = m_result.resolved.params;
        const CalibrationVariant *variant = variant_in_force();
        for (size_t i = 0; i < m_recipe.params.size(); ++i)
        {
            const CalibrationParam &param = m_recipe.params[i];
            const std::string path = entry_of("params", i);
            const CalibrationParamValue *edited = typed(param.id);
            double value = 0.;
            if (edited != nullptr)
            {
                // A percent typed in a field that shows no unit is hundredths, and goes on as the number it is
                const std::optional<double> percent = !edited->text.empty() && calibration_param_takes_percent(param)
                                                          ? calibration_parse_percent(edited->text)
                                                          : std::nullopt;
                if (percent)
                    value = *percent;
                else if (!edited->text.empty() || !std::isfinite(edited->value))
                {
                    params.push_back(*edited);
                    return cause(CalibrationCode::value_not_a_number, {param.id});
                }
                else
                    value = edited->value;
            }
            else
            {
                // The variant in force sets the defaults it names; every other default is the recipe's
                std::optional<double> fallback;
                if (variant != nullptr)
                    for (const auto &[id, set] : variant->set)
                        if (id == param.id)
                            fallback = finite_value(set);
                if (!fallback && param.default_value)
                    fallback = number(*param.default_value);
                if (!fallback)
                {
                    params.push_back({param.id, 0., "", "", false});
                    return cause(CalibrationCode::result_not_finite, {path + ".default"});
                }
                value = *fallback;
            }

            // The narrowest of the recipe's bounds, the bound setting's own and the list's
            double lowest = -std::numeric_limits<double>::infinity();
            double highest = std::numeric_limits<double>::infinity();
            const std::optional<double> recipe_min = param.min ? number(*param.min) : std::nullopt;
            const std::optional<double> recipe_max = param.max ? number(*param.max) : std::nullopt;
            if ((param.min && !recipe_min) || (param.max && !recipe_max))
            {
                params.push_back({param.id, value, "", "", edited != nullptr});
                return cause(CalibrationCode::result_not_finite, {path + (param.min && !recipe_min ? ".min" : ".max")});
            }
            if (recipe_min)
                lowest = *recipe_min;
            if (recipe_max)
                highest = *recipe_max;
            narrow_to_setting(param.bind, lowest, highest);
            // A boolean is 0 or 1
            if (param.type == CalibrationParamType::Boolean)
            {
                lowest = std::max(lowest, 0.);
                highest = std::min(highest, 1.);
            }
            if (!held_to("param", param.id, value, lowest, highest))
            {
                params.push_back({param.id, value, "", "", edited != nullptr});
                return false;
            }

            // An integer and a boolean are tested, then rounded, a half away from zero
            if (param.type == CalibrationParamType::Integer || param.type == CalibrationParamType::Boolean)
                value = std::round(value);
            m_values.emplace_back(param.id, value);
            params.push_back({param.id, value, "", "", edited != nullptr});
        }

        if (m_result.resolved.speed_sweep &&
            (!flow_field(FLOW_LIMIT_ID, MAX_FLOW_LOWEST, MAX_FLOW_HIGHEST, m_typed_flow_limit) ||
             !flow_field(FLOW_FLOOR_ID, MIN_FLOW_LOWEST, MIN_FLOW_HIGHEST, m_typed_flow_floor)))
            return false;
        // The Rotation field of every test, read as a flow field is; its entry goes after the flow fields' in run()
        if (!flow_field(ROTATION_ID, CAL_ROTATION_LOWEST_DEG, CAL_ROTATION_HIGHEST_DEG, m_typed_rotation))
            return false;
        m_result.resolved.rotation = m_typed_rotation.value_or(0.);
        return true;
    }

    // A flow field's typed value, within the field's own bounds
    bool flow_field(const char *id, double lowest, double highest, std::optional<double> &kept)
    {
        const CalibrationParamValue *edited = typed(id);
        if (edited == nullptr)
            return true;
        if (!edited->text.empty() || !std::isfinite(edited->value))
        {
            m_result.resolved.params.push_back(*edited);
            return cause(CalibrationCode::value_not_a_number, {id});
        }
        if (!held_to("param", id, edited->value, lowest, highest))
        {
            m_result.resolved.params.push_back(*edited);
            return false;
        }
        kept = edited->value;
        return true;
    }

    // ---- names and numbers

    // A parameter wins over a setting of the same name, and a parameter that has no value yet returns none. value has a
    // value only while the number shown of one band is worked out.
    std::optional<double> lookup(std::string_view name, int index) const
    {
        for (const CalibrationParam &param : m_recipe.params)
            if (param.id == name)
            {
                if (index != -1)
                    return std::nullopt;
                for (const auto &[id, value] : m_values)
                    if (id == name)
                        return value;
                return std::nullopt;
            }
        if (name == "tool")
            return index == -1 ? std::optional<double>(double(m_committed.extruder)) : std::nullopt;
        if (name == "body_height")
            return index == -1 ? m_body_height : std::nullopt;
        if (name == "value")
            return index == -1 ? m_band_value : std::nullopt;
        // The flow the smallest bead prints at the base speed at the test's tool; none where the nozzle gives no bead
        if (name == "flow_base")
        {
            const std::optional<CalibrationFlowBounds> bounds = index == -1 ? flow_bounds() : std::nullopt;
            if (!bounds)
                return std::nullopt;
            return bounds->base_speed * calibration_flow_area(bounds->smallest_width, bounds->smallest_height);
        }

        // A setting whose value is a number, or a list of numbers read at an index
        const std::string key(name);
        const ConfigOption *option = m_presets.option(key);
        if (option == nullptr)
            return std::nullopt;
        const ConfigOptionType type = option->type();
        if (index == -1)
            return type == coFloat || type == coInt || type == coPercent ? scalar(m_presets, key) : std::nullopt;
        if (type == coFloats || type == coInts || type == coPercents)
            return listed(m_presets, key, size_t(index));
        return std::nullopt;
    }

    // The layer height the slicer prints the profile's Layer height at: a third, a sixth, a seventh or a ninth of a
    // millimeter where the profile has one rounded
    double printed_layer_height() const { return exact_layer_height(scalar(m_presets, "layer_height").value_or(0.)); }

    // The variant whose defaults are in force: the committed one, else the one the printer's Extruder type at the test's
    // tool names, where the Extruder type chooses the recipe's variant. Presets without the key read as Direct drive.
    // None for any other recipe.
    const CalibrationVariant *variant_in_force() const
    {
        if (!calibration_variants_by_extruder_type(m_recipe))
            return nullptr;
        std::string id = m_committed.variant;
        if (id.empty())
        {
            id = "direct";
            if (const ConfigOption *types = preset_option(m_presets, "extruder_type"))
            {
                // One value for each extruder, by name; a short list repeats its first value, as the engine reads a
                // value by extruder
                std::vector<std::string> values;
                std::istringstream in(types->serialize());
                for (std::string value; std::getline(in, value, ',');)
                    values.push_back(value);
                const std::string at_tool = values.empty()           ? std::string()
                                            : tool() < values.size() ? values[tool()]
                                                                     : values.front();
                // The value a list of numbers carries for Bowden is its place in the setting's list
                if (at_tool == "bowden" || at_tool == std::to_string(int(ExtruderType::Bowden)))
                    id = "bowden";
            }
        }
        for (const CalibrationVariant &variant : m_recipe.variants)
            if (variant.id == id)
                return &variant;
        return nullptr;
    }

    std::optional<double> number(const CalibrationNumber &value) const
    {
        if (!value.is_expression())
            return finite_value(value.literal);
        if (value.expr == nullptr)
            return std::nullopt;
        return evaluate_calibration_expr(*value.expr, m_lookup);
    }

    // ---- the sweep

    const char *axis() const { return calibration_axis_token(m_sweep.axis); }

    double values_cap() const
    {
        switch (m_sweep.axis)
        {
        case CalibrationAxis::Copy:
            return COPY_VALUES_CAP;
        case CalibrationAxis::Cell:
            return CELL_VALUES_CAP;
        case CalibrationAxis::Height:
            break;
        }
        return HEIGHT_VALUES_CAP;
    }

    // The count is tested before any value is made, so a count of a thousand million costs nothing
    bool count()
    {
        const CalibrationValues &written = *m_sweep.values;
        double counted = double(written.list.size());
        if (!written.is_list)
        {
            const std::optional<double> value = number(written.count);
            if (!value)
                return cause(CalibrationCode::result_not_finite, {"sweeps[0].values.count"});
            counted = *value;
        }
        if (counted < 1.)
            return out_of_bounds("count", axis(), counted, "min", 1.);
        const double cap = values_cap();
        if (counted > cap)
        {
            const std::pair<std::string, std::string> tokens = calibration_compared_tokens(counted, cap);
            std::vector<std::string> args{axis(), tokens.first, tokens.second};
            const std::vector<std::string> trailing = trailing_args();
            args.insert(args.end(), trailing.begin(), trailing.end());
            return cause(CalibrationCode::too_many_values, std::move(args));
        }
        // A count is tested, then rounded
        m_count = size_t(std::round(counted));
        if (!triangles_held())
            return false;
        if (!paint_held())
            return false;
        // A fixed mesh is as tall as its box; a stack is its bands above the skip
        if (const CalibrationMesh *fixed = fixed_mesh())
            m_body_height = fixed->highest.z() - fixed->lowest.z();
        else
            m_body_height = m_sweep.skip_mm + double(m_count) * m_sweep.band_mm;
        // A flow test's bands take their layer heights from their flows, so they are laid once their beads are known
        if (laid_on_layers() && !m_result.resolved.flow_test)
            return layers_of_bands();
        return true;
    }

    // The height one band is to have, from the sweep's band_height, or its band_mm where the recipe has no band_height,
    // tested against its range; none where it is not within it
    std::optional<double> band_height() const
    {
        const std::optional<double> height = m_sweep.band_height ? number(*m_sweep.band_height)
                                                                 : finite_value(m_sweep.band_mm);
        if (!height || !(*height >= CAL_BAND_MM_LEAST && *height <= CAL_BAND_MM_MOST))
            return std::nullopt;
        return height;
    }

    // A sweep by height with ridges lays each band on a whole number of the layers the slicer prints, from the top of
    // the object's first layer, which is outside the bands: the number calibration_band_layers gives for the sweep's
    // band_height, or for its band_mm where the recipe has no band_height. The height is tested against its range
    // before anything is worked out from it. The object is the first layer and the bands tall. One fixed mesh over a
    // base stands on the base's layers instead, the first layer among them, and the base is held under it.
    bool layers_of_bands()
    {
        const std::optional<double> height = band_height();
        if (!height)
            return cause(CalibrationCode::result_not_finite, {"sweeps[0].band_height"});
        // Nothing for a layer height that is not above 0, or for more layers than a band may have
        const double layer_height = scalar(m_presets, "layer_height").value_or(0.);
        const std::optional<int> band_layers = calibration_band_layers(*height, layer_height, m_recipe.marks);
        if (!band_layers)
            return cause(CalibrationCode::result_not_finite, {"sweeps[0].band_height"});
        const double first_layer_height = absolute(m_presets, "first_layer_height").value_or(0.);
        size_t under = 1;
        if (fixed_on_base())
        {
            const std::optional<size_t> laid = base_layers(first_layer_height, layer_height);
            if (!laid)
                return base_refused(CalibrationCode::result_not_finite, {"sweeps[0].skip_mm"});
            under = *laid;
        }
        m_tops = calibration_layer_tops(first_layer_height, layer_height, under + m_count * size_t(*band_layers));
        // A layer height that is not above 0 lays no layer, which calibration_band_layers has already refused
        if (m_tops.empty())
            return cause(CalibrationCode::result_not_finite, {"sweeps[0].band_height"});
        m_band_layers = *band_layers;
        m_body_height = m_tops.back();
        m_bands_from_second_layer = true;
        if (!fixed_on_base())
            return true;
        m_base_layers = under;
        return base_under_body() && lay_base();
    }

    // The layers of the base under one fixed mesh: the first layer, and the whole number of layers closest to what is
    // left of the skip above it, a half going up, both heights as the slicer takes them. The base is never thinner than
    // the first layer. None where the count is not a number or is above what Bottom solid layers may hold, since the
    // engine writes the count there.
    std::optional<size_t> base_layers(double first_layer_height, double layer_height) const
    {
        const double h = exact_layer_height(layer_height);
        const double first = exact_layer_height(first_layer_height > 0. ? first_layer_height : layer_height);
        if (!(h > 0.) || !(first > 0.))
            return std::nullopt;
        const double above = std::floor((m_sweep.skip_mm - first) / h + 0.5 + 1e-6);
        if (!std::isfinite(above))
            return std::nullopt;
        const double layers = 1. + std::max(0., above);
        const CalibrationObjectKey *row = object_row("bottom_solid_layers");
        const double most = std::min(double(CAL_BAND_LAYERS_MOST), row != nullptr ? row->max : 0.);
        if (!(layers <= most))
            return std::nullopt;
        return size_t(layers);
    }

    // A base the test cannot stand on, counted
    bool base_refused(const char *code, std::vector<std::string> args)
    {
        DBG_COUNT_LOAD("CAL_BASE_REFUSED");
        return cause(code, std::move(args));
    }

    // The base reaches under the body where the two layers that meet do: the body's first layer above the base, cut
    // at its middle, lies within BASE_REACH_MM of the base's last layer, cut at its middle. Each mesh is cut where the
    // builder lays that height, the base laid from the bed to its top and the fixed mesh stretched from there to the
    // body's top; both take the same move in X and Y, so the two cuts are compared in the file's own X and Y. A body
    // whose first layer would print past the base is recipe_malformed, since the base is a mesh of the file.
    bool base_under_body()
    {
        const CalibrationMesh *base_mesh = base_under_fixed();
        const CalibrationMesh *fixed = fixed_mesh();
        const size_t under = m_base_layers;
        // refused_by_reader has held both meshes to the recipe, and the tops hold the base's layers and the bands'
        if (base_mesh == nullptr || fixed == nullptr || under < 1 || m_tops.size() <= under)
            return base_refused(CalibrationCode::recipe_malformed, {"structure", "body.base"});
        const double base_top = m_tops[under - 1];
        const double body_top = m_tops.back();
        const double base_height = base_mesh->highest.z() - base_mesh->lowest.z();
        const double fixed_height = fixed->highest.z() - fixed->lowest.z();
        if (!(base_top > 0.) || !(body_top > base_top) || !(base_height > 0.) || !(fixed_height > 0.))
            return base_refused(CalibrationCode::recipe_malformed, {"structure", "body.base"});
        const double last_base_middle = 0.5 * ((under >= 2 ? m_tops[under - 2] : 0.) + base_top);
        const double first_body_middle = 0.5 * (base_top + m_tops[under]);
        const float base_z = float(base_mesh->lowest.z() + last_base_middle / base_top * base_height);
        const float body_z = float(fixed->lowest.z() +
                                   (first_body_middle - base_top) / (body_top - base_top) * fixed_height);
        // The Regular mode with no closing radius and no simplification, so every point of each cut is kept
        const MeshSlicingParamsEx params;
        const std::vector<ExPolygons> base_cut = slice_mesh_ex(base_mesh->mesh, {base_z}, params);
        const std::vector<ExPolygons> body_cut = slice_mesh_ex(fixed->mesh, {body_z}, params);
        if (base_cut.size() != 1 || body_cut.size() != 1)
            return base_refused(CalibrationCode::recipe_malformed, {"structure", "body.base"});
        const ExPolygons past = diff_ex(body_cut.front(), offset_ex(base_cut.front(), scaled<float>(BASE_REACH_MM)));
        if (!past.empty())
            return base_refused(CalibrationCode::recipe_malformed, {"structure", "body.base"});
        return true;
    }

    // Writes the [CALBASE] line of a base laid under one fixed mesh: its layers, its top, the skip the recipe asked
    // for, and the base mesh's box in X and Y; and counts it, once a resolve
    bool lay_base()
    {
        const CalibrationMesh *base_mesh = base_under_fixed();
        const Vec3d box = base_mesh != nullptr ? Vec3d(base_mesh->highest - base_mesh->lowest) : Vec3d::Zero();
        DBG_COUNT_LOAD("CAL_BASE_LAID");
        dbg_log(DBG_PERIMETERS, 0., "CALBASE", "layers=%zu top=%s asked=%s box=%s;%s", m_base_layers,
                calibration_number_token(m_tops[m_base_layers - 1]).c_str(),
                calibration_number_token(m_sweep.skip_mm).c_str(), calibration_number_token(box.x()).c_str(),
                calibration_number_token(box.y()).c_str());
        return true;
    }

    // The built body's triangles, counted from the recipe's meshes before any is built: the stacked mesh's once per
    // band, a base's once, and a fixed mesh's once per copy, since each copy is an object of its own, or once where it
    // is a tower of one object
    bool triangles_held()
    {
        const CalibrationBody &body = m_recipe.body;
        const auto triangles_of = [this](const std::string &name) -> uint64_t
        {
            const CalibrationMesh *mesh = name.empty() ? nullptr : m_recipe.mesh(name);
            return mesh == nullptr ? 0 : uint64_t(mesh->mesh.indices.size());
        };
        const uint64_t objects = m_sweep.axis == CalibrationAxis::Copy ? uint64_t(m_count) : 1;
        const uint64_t triangles = triangles_of(body.per_band) * uint64_t(m_count) + triangles_of(body.base) +
                                   triangles_of(body.object) * objects;
        if (triangles <= STACK_TRIANGLES_CAP)
            return true;
        DBG_COUNT_LOAD("CAL_TOO_MANY_TRIANGLES");
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(double(triangles),
                                                                                       double(STACK_TRIANGLES_CAP));
        return cause(CalibrationCode::too_many_values, {"triangle", tokens.first, tokens.second});
    }

    // The digits of seam paint the built test carries, counted from the recipe's meshes before any is built: the
    // stacked mesh's once per band, a base's once, and a fixed mesh's once per object. A test above the cap is refused
    // with the digits and the cap, then the sweep's axis, the test's count of bands or of objects and the most of them
    // this file's paint allows: the cap less the base's digits, over the digits of one band or of one object.
    bool paint_held()
    {
        const CalibrationBody &body = m_recipe.body;
        const auto digits_of = [this](const std::string &name) -> uint64_t
        {
            const CalibrationMesh *mesh = name.empty() ? nullptr : m_recipe.mesh(name);
            uint64_t digits = 0;
            if (mesh != nullptr)
                for (const CalibrationPaintedTriangle &painted : mesh->seam_paint)
                    digits += uint64_t(painted.paint.size());
            return digits;
        };
        const bool by_copy = m_sweep.axis == CalibrationAxis::Copy;
        const uint64_t objects = by_copy ? uint64_t(m_count) : 1;
        const uint64_t band = digits_of(body.per_band);
        const uint64_t base = digits_of(body.base);
        const uint64_t fixed = digits_of(body.object);
        const uint64_t digits = band * uint64_t(m_count) + base + fixed * objects;
        if (digits <= STACK_PAINT_CAP)
            return true;
        DBG_COUNT_LOAD("CAL_TOO_MUCH_PAINT");
        // Only the count multiplies paint: a stack's bands, or the objects of a fixed mesh swept by copy
        const uint64_t each = by_copy ? fixed : band;
        const uint64_t most = each > 0 && base < STACK_PAINT_CAP ? (STACK_PAINT_CAP - base) / each : 0;
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(double(digits),
                                                                                       double(STACK_PAINT_CAP));
        return cause(CalibrationCode::too_many_values,
                     {"paint", tokens.first, tokens.second, axis(), std::to_string(m_count), std::to_string(most)});
    }

    // True where a mesh the body is built from carries the file's seam paint: its fixed mesh, its stacked band or its
    // base
    bool paints_seam() const
    {
        const CalibrationBody &body = m_recipe.body;
        for (const std::string *name : {&body.object, &body.per_band, &body.base})
            if (const CalibrationMesh *mesh = name->empty() ? nullptr : m_recipe.mesh(*name);
                mesh != nullptr && !mesh->seam_paint.empty())
                return true;
        return false;
    }

    // A value of the swept key must be within its row's bounds, and is rounded when the key is a count. An action's
    // band must be within its command's bounds instead, and bands_below_maximum checks the extruder's maximum on the
    // bands later; a state's is rounded first, then held to its row's bounds (state_value).
    bool swept_value(double &value, const char *kind, const std::string &name)
    {
        if (m_sweep.vary.kind == CalibrationVaryKind::Action)
            return command_value(value, kind, name, 0.);
        if (const CalibrationStateRow *state = state_row())
            return state_value(value, *state, name);
        const CalibrationObjectKey *row = swept_row();
        if (!held_to(kind, name, value, row->min, row->max))
            return false;
        const ConfigOptionDef *def = print_config_def.get(m_sweep.vary.name);
        if (def->type == coInt)
            value = std::round(value);
        return true;
    }

    // A state's band is rounded half up to the state's decimals as soon as it is worked out, so that the value held to
    // the bounds is the one shown and printed; outside them it is state_out_of_bounds with the band, the value, the
    // side and the bound
    bool state_value(double &value, const CalibrationStateRow &state, const std::string &name)
    {
        const double scale = std::pow(10., double(state.decimals));
        const double rounded = std::floor(value * scale + 0.5) / scale;
        if (std::abs(rounded - value) > STATE_VALUE_MOVED)
            DBG_COUNT_LOAD("CAL_STATE_VALUE_ROUNDED");
        value = rounded;
        if (value >= state.min && value <= state.max)
            return true;
        DBG_COUNT_LOAD("CAL_STATE_OUT_OF_BOUNDS");
        // A value that is not a number passes neither bound and is refused at the lower one
        const bool under = !(value >= state.min);
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(value,
                                                                                       under ? state.min : state.max);
        return cause(CalibrationCode::state_out_of_bounds, {name, tokens.first, under ? "min" : "max", tokens.second});
    }

    // On an action sweep the object's first layer takes the value under the bands; on a nozzle temperature sweep the
    // extruder's maximum, where it is above 0, is that value's upper bound
    bool base()
    {
        const bool first_layer = m_sweep.vary.kind == CalibrationVaryKind::Action && m_sweep.first_layer.has_value();
        const std::optional<CalibrationNumber> &given = first_layer ? m_sweep.first_layer : m_sweep.base;
        if (!given)
            return true;
        const std::optional<double> written = number(*given);
        const char *field = first_layer ? "sweeps[0].first_layer" : "sweeps[0].base";
        if (!written)
            return cause(CalibrationCode::result_not_finite, {field});
        double value = *written;
        const bool action = m_sweep.vary.kind == CalibrationVaryKind::Action;
        if (!(action ? command_value(value, "base", axis(), m_maximum) : swept_value(value, "base", axis())))
            return false;
        m_base = value;
        m_bands_from_second_layer = first_layer;
        return true;
    }

    const char *value_kind() const
    {
        switch (m_sweep.axis)
        {
        case CalibrationAxis::Copy:
            return "copy";
        case CalibrationAxis::Cell:
            return "cell";
        case CalibrationAxis::Height:
            break;
        }
        return "band";
    }

    // Returns what a cause about a swept value, the count or the base carries after its numbers. On a sweep by cell,
    // which has no base, that is the name of what the sweep varies and then the body's pattern; on the pressure advance
    // by height it is the name of what the sweep varies; on any other sweep it is nothing.
    std::vector<std::string> trailing_args() const
    {
        if (m_sweep.axis == CalibrationAxis::Cell)
            return {m_sweep.vary.name, m_recipe.body.pattern};
        // The pressure advance by height carries what it varies, so that its sentences can say so
        if (pressure_advance_by_height(m_sweep))
            return {m_sweep.vary.name};
        return {};
    }

    // A setting's values made from a start and whole steps carry the rounding of their sums, so a value meant to be the
    // setting's bound can land a hair past it and be refused, or a hair inside it. Each value within CAL_SNAP_TO_BOUND of
    // a bound of the setting's row is put on that bound, and each one moved is counted. A list is written value by value
    // and an action is bounded by its command, so neither is moved.
    void snap_to_setting_bounds(std::vector<double> &swept) const
    {
        if (m_sweep.vary.kind != CalibrationVaryKind::Setting)
            return;
        const CalibrationObjectKey *row = swept_row();
        // The reader refuses a setting sweep with no row, so none is expected here
        if (row == nullptr)
        {
            DBG_COUNT_LOAD("CAL_RESOLVER_GUARD");
            return;
        }
        for (double &value : swept)
        {
            const double snapped = calibration_snapped_to_bounds(value, row->min, row->max);
            if (snapped == value)
                continue;
            DBG_COUNT_LOAD("CAL_VALUE_SNAPPED_TO_BOUND");
            value = snapped;
        }
    }

    bool swept_values()
    {
        const CalibrationValues &written = *m_sweep.values;
        std::vector<double> swept(m_count);
        if (written.is_list)
        {
            for (size_t k = 0; k < m_count; ++k)
            {
                const std::optional<double> value = number(written.list[k]);
                if (!value)
                    return cause(CalibrationCode::result_not_finite, {entry_of("sweeps[0].values.list", k)});
                swept[k] = *value;
            }
        }
        else
        {
            const std::optional<double> start = number(written.start);
            if (!start)
                return cause(CalibrationCode::result_not_finite, {"sweeps[0].values.start"});
            const std::optional<double> step = number(written.step);
            if (!step)
                return cause(CalibrationCode::result_not_finite, {"sweeps[0].values.step"});
            for (size_t k = 0; k < m_count; ++k)
            {
                swept[k] = *start + double(k) * *step;
                if (!std::isfinite(swept[k]))
                    return cause(CalibrationCode::result_not_finite, {"sweeps[0].values.step"});
            }
            snap_to_setting_bounds(swept);
        }

        // One cause for a sweep: the first value outside. A flow has no setting's row: its bounds are the flows the
        // walls' speeds allow, and each band's bead and layers are worked out with them.
        if (m_result.resolved.flow_test)
        {
            if (!flow_beads(swept))
                return false;
        }
        else
            for (size_t k = 0; k < m_count; ++k)
                if (!swept_value(swept[k], value_kind(), calibration_number_token(double(k) + 1.)))
                    return false;

        // The number each band shows: its value, or where the sweep has an expression for it, that expression of its
        // value. A result that is not finite, or too large to write, refuses the test.
        std::vector<double> shown = swept;
        if (m_sweep.display->expr)
            for (size_t k = 0; k < m_count; ++k)
            {
                m_band_value = swept[k];
                const std::optional<double> result = number(*m_sweep.display->expr);
                m_band_value.reset();
                if (!result || std::abs(*result) > SHOWN_MOST)
                    return cause(CalibrationCode::result_not_finite, {"sweeps[0].display.expr"});
                shown[k] = *result;
            }

        const int decimals = *format_decimals(m_sweep.display->format);
        // A cell has no height: both its bounds are 0. A copy's value belongs to its object and not to a height, so its
        // bounds take in every height.
        const bool cell = m_sweep.axis == CalibrationAxis::Cell;
        const bool copy = m_sweep.axis == CalibrationAxis::Copy;
        m_bands.reserve(m_count);
        for (size_t k = 0; k < m_count; ++k)
        {
            CalibrationBand band;
            band.lower_mm = m_sweep.skip_mm + double(k) * m_sweep.band_mm;
            band.upper_mm = k + 1 == m_count ? std::numeric_limits<double>::infinity()
                                             : m_sweep.skip_mm + double(k + 1) * m_sweep.band_mm;
            if (cell)
            {
                band.lower_mm = 0.;
                band.upper_mm = 0.;
            }
            else if (copy)
            {
                band.lower_mm = 0.;
                band.upper_mm = std::numeric_limits<double>::infinity();
            }
            else if (!m_tops.empty())
            {
                // Band k runs from the top of the layer under its first to the top of its last, the first layer's top
                // first
                band.lower_mm = m_tops[band_start(k)];
                band.upper_mm = k + 1 == m_count ? std::numeric_limits<double>::infinity() : m_tops[band_start(k + 1)];
            }
            band.value = swept[k];
            band.shown = shown_value(shown[k], decimals);
            band.layers = m_band_layers;
            if (!m_flow_beads.empty())
            {
                band.width = m_flow_beads[k].width;
                band.layer_height = m_flow_beads[k].height;
                band.speed = m_flow_beads[k].speed;
                band.layers = int(m_flow_starts[k + 1] - m_flow_starts[k]);
            }
            m_bands.push_back(std::move(band));
        }
        // Each band's ridge is on its first layers, the ridge's own number of them. The rule gives every band of a test
        // with ridges at least CAL_BAND_VALUE_LAYERS_LEAST more, so the band's value always has layers above its ridge.
        if (m_recipe.marks && !m_tops.empty())
        {
            const size_t ridge = size_t(CAL_RIDGE.layers);
            for (size_t k = 0; k < m_count; ++k)
                m_marks.push_back({m_tops[band_start(k)], m_tops[band_start(k) + ridge]});
        }
        return true;
    }

    // Where band k's first layer is among m_tops: after the base's layers or the first layer, and k bands of the one
    // count, or on a flow test after the layers of the bands below
    size_t band_start(size_t k) const
    {
        const size_t under = m_base_layers > 0 ? m_base_layers - 1 : 0;
        return m_flow_starts.empty() ? under + k * size_t(m_band_layers) : m_flow_starts[k];
    }

    // A flow test's bands: each flow held between the flows the walls' speed bounds give, the smallest bead at the
    // lowest wall speed and the largest at the highest; then each band's bead, and its own whole number of layers at
    // the bead's height, laid one band on the other from the top of the first layer
    bool flow_beads(const std::vector<double> &flows)
    {
        const FlowNozzle at = flow_nozzle();
        const std::optional<CalibrationFlowBounds> bounds = flow_bounds();
        // flow_heights_held has refused a nozzle with no bead, and the speed row is on the compiled list
        if (!bounds)
            return no_bead(0);
        const CalibrationObjectKey *row = object_row("perimeter_speed");
        if (row == nullptr)
            return resolver_guard("sweeps[0].vary.flow");
        const double least = calibration_flow_area(bounds->smallest_width, bounds->smallest_height) * row->min;
        const double most = calibration_flow_area(bounds->largest_width, bounds->largest_height) * row->max;
        for (size_t k = 0; k < flows.size(); ++k)
        {
            if (!(flows[k] >= least))
                return flow_out_of_bounds(k, flows[k], "min", least);
            if (!(flows[k] <= most))
                return flow_out_of_bounds(k, flows[k], "max", most);
        }

        std::vector<std::pair<double, int>> heights_and_counts;
        const std::optional<double> height = band_height();
        for (size_t k = 0; k < flows.size(); ++k)
        {
            const std::optional<CalibrationFlowBead> bead = calibration_flow_bead(flows[k], at.nozzle, at.lowest,
                                                                                  at.highest);
            if (!bead)
                return no_bead(k);
            const std::optional<int> layers = height ? calibration_band_layers(*height, bead->height, m_recipe.marks)
                                                     : std::nullopt;
            if (!layers)
                return flow_layers_refused();
            m_flow_beads.push_back(*bead);
            heights_and_counts.emplace_back(bead->height, *layers);
        }
        // The first layer prints at First layer height, or at Layer height where that is 0, as the slicer reads it
        const double first = absolute(m_presets, "first_layer_height").value_or(0.);
        m_tops = calibration_layer_tops(first > 0. ? first : scalar(m_presets, "layer_height").value_or(0.),
                                        heights_and_counts);
        if (m_tops.empty())
            return flow_layers_refused();
        m_flow_starts.assign(1, 0);
        for (const std::pair<double, int> &band : heights_and_counts)
            m_flow_starts.push_back(m_flow_starts.back() + size_t(band.second));
        m_body_height = m_tops.back();
        m_bands_from_second_layer = true;
        // The two layer height limits leave the bead's height no room, so the width grows alone
        if (bounds->smallest_height == bounds->largest_height && bounds->smallest_width < bounds->largest_width)
            DBG_COUNT_LOAD("CAL_FLOW_HEIGHT_HELD");
        return true;
    }

    // A flow test's band whose flow is outside its bounds, with the bound as a flow
    bool flow_out_of_bounds(size_t band, double flow, const char *side, double bound)
    {
        DBG_COUNT_LOAD("CAL_FLOW_BAND_OUT_OF_BOUNDS");
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(flow, bound);
        return cause(CalibrationCode::value_out_of_bounds,
                     {"band", calibration_number_token(double(band) + 1.), tokens.first, side, tokens.second, "flow"});
    }

    // A flow test whose Band height, or one band's count of layers at its bead's height, cannot be laid
    bool flow_layers_refused()
    {
        DBG_COUNT_LOAD("CAL_FLOW_BAND_LAYERS_REFUSED");
        return cause(CalibrationCode::result_not_finite, {"sweeps[0].band_height"});
    }

    // ---- what the test sets on its objects

    // The configuration the test's objects print with: the presets with every entry laid over them
    void lay(const std::string &key, std::unique_ptr<ConfigOption> option)
    {
        m_overrides.push_back({key, option->serialize()});
        m_objects.set_key_value(key, option.release());
    }

    bool recipe_names(std::string_view key) const
    {
        for (const CalibrationOverride &entry : m_recipe.overrides)
            if (entry.key == key)
                return true;
        return false;
    }

    // The recipe's entries in the order written; an expression is tested against its key's bounds, then rounded
    // where the key is a count
    bool recipe_overrides()
    {
        m_objects = m_presets;
        for (const CalibrationOverride &entry : m_recipe.overrides)
        {
            const ConfigOptionDef &def = *print_config_def.get(entry.key);
            std::unique_ptr<ConfigOption> option;
            switch (entry.kind)
            {
            case CalibrationOverrideKind::Switch:
                option = std::make_unique<ConfigOptionBool>(entry.on);
                break;
            case CalibrationOverrideKind::Number:
                option = number_option(def, entry.number, false);
                break;
            case CalibrationOverrideKind::Percent:
                option = number_option(def, entry.number, true);
                break;
            case CalibrationOverrideKind::Choice:
                option.reset(def.create_default_option());
                if (option != nullptr && !option->deserialize(entry.choice))
                    option.reset();
                break;
            case CalibrationOverrideKind::Expression:
            {
                const std::optional<double> written = number(entry.expr);
                if (!written)
                    return cause(CalibrationCode::result_not_finite, {"overrides." + entry.key});
                double value = *written;
                const CalibrationObjectKey &row = *object_row(entry.key);
                if (!held_to("override", entry.key, value, row.min, row.max))
                    return false;
                if (def.type == coInt)
                    value = std::round(value);
                option = number_option(def, value, false);
                break;
            }
            }
            // A choice that is not one of the setting's names, which only a recipe made past the reader can contain
            if (option == nullptr)
                return resolver_guard("overrides." + entry.key);
            lay(entry.key, std::move(option));
        }
        return true;
    }

    // The engine's keys after the recipe's entries, each written once
    void engine_overrides()
    {
        const auto write = [this](const char *key, double value)
        {
            lay(key, number_option(*print_config_def.get(key), value, false));
        };
        write("raft_layers", 0.);
        for (const char *key : {"support_material", "support_material_enforce_layers", "interlock_perimeters_enabled"})
            if (!recipe_names(key))
                write(key, 0.);
        // A base's layers are the object's solid bottom, counted in layers from the bed, so the first layer above the
        // base is past the count and is no bottom. With a bottom count above 0, Ensure vertical shell thickness can lay
        // a ring of solid infill on each ridge's layer, which reaches past the layers under it (at the usual widths once
        // the outer wall is about 0.7 mm), so it is off. Serpentine takes a bottom count above 0 as its switch and would
        // fill every layer above the base, and ironing would iron the pillars' top layer, so both are off too.
        // lacking_field has refused a recipe that names any of the five.
        if (m_base_layers > 0)
        {
            write("bottom_solid_layers", double(m_base_layers));
            write("bottom_solid_min_thickness", 0.);
            // A choice takes no number, so it is written as its setting's own option
            lay("ensure_vertical_shell_thickness", std::make_unique<ConfigOptionEnum<EnsureVerticalShellThickness>>(
                                                       EnsureVerticalShellThickness::Disabled));
            write("serpentine_enabled", 0.);
            write("ironing", 0.);
        }
        const bool flow_test = m_result.resolved.flow_test;
        if (m_result.resolved.speed_sweep || flow_test)
        {
            write("max_volumetric_flow", 0.);
            if (!recipe_names("auto_speed"))
                write("auto_speed", 0.);
        }
        // A band's flow is the flow to enter only where Flow ratio is 100% and the outer wall and small perimeters
        // print at the band's speed, 100% of Perimeters. The top layer belongs to the last band and its walls are seen
        // from above, so Top surface flow reduction is 0% as well, or they would print short of the band's flow.
        if (flow_test)
        {
            write("print_flow_ratio", 100.);
            for (const char *key : {"external_perimeter_speed", "small_perimeter_speed"})
                lay(key, number_option(*print_config_def.get(key), 100., true));
            if (scalar(m_objects, "top_surface_flow_reduction").value_or(0.) != 0.)
                DBG_COUNT_LOAD("CAL_TOP_FLOW_REDUCTION_OFF");
            lay("top_surface_flow_reduction",
                number_option(*print_config_def.get("top_surface_flow_reduction"), 0., true));
        }
        if (speed_test() || flow_test)
            automatic_speeds();
        if (speed_test())
            ridge_speed();
        // The keys set on a drawn body's objects, in the order of calibration_drawn_keys()
        if (m_recipe.body.kind == CalibrationBodyKind::Paths)
        {
            // The box prints nothing of its own. Single perimeter on top surfaces set to All top surfaces lays one wall
            // on every layer even with no perimeters, so it is disabled as well.
            write("perimeters", 0.);
            if (scalar(m_objects, "top_one_perimeter_type").value_or(0.) != 0.)
                DBG_COUNT_LOAD("CAL_TOP_ONE_PERIMETER_OFF");
            lay("top_one_perimeter_type",
                std::make_unique<ConfigOptionEnum<TopOnePerimeterType>>(TopOnePerimeterType::None));
            write("top_solid_layers", 0.);
            write("bottom_solid_layers", 0.);
            // Above 0, so that every layer has a fill region and the print uses an extruder; the pattern replaces
            // the fill
            write("fill_density", 20.);
            // Ironing is made after the pattern is installed
            write("ironing", 0.);
            // An automatic speed would replace the wall speeds the recipe sets
            if (recipe_names("perimeter_speed") || recipe_names("external_perimeter_speed"))
                write("auto_speed", 0.);
            // A travel inside the box retracts like any other travel and goes in a straight line
            write("only_retract_when_crossing_perimeters", 0.);
            write("avoid_crossing_perimeters", 0.);
            // Both wall roles use the outer wall's acceleration, so that every part of a line prints at the same
            // acceleration. Where the outer wall's is 0, the engine already uses the inner wall's for it.
            if (const double outer = scalar(m_objects, "external_perimeter_acceleration").value_or(0.); outer > 0.)
                write("perimeter_acceleration", outer);
            // Serpentine lays fill of its own
            write("serpentine_enabled", 0.);
        }
        // Where the objects have no Default acceleration the generator writes no print acceleration at all, so the
        // walls' accelerations the recipe sets would reach no printer. The engine sets Default to the outer wall's, or
        // to the inner wall's where the recipe sets that one alone.
        const bool outer = recipe_names("external_perimeter_acceleration");
        if ((outer || recipe_names("perimeter_acceleration")) &&
            !(scalar(m_objects, "default_acceleration").value_or(0.) > 0.))
        {
            write("default_acceleration",
                  scalar(m_objects, outer ? "external_perimeter_acceleration" : "perimeter_acceleration").value_or(0.));
            DBG_COUNT_LOAD("CAL_DEFAULT_ACCELERATION_SET");
        }
        // A ridge reaches past the layer below, so a dynamic overhang speed would slow its wall and the layer above it
        if (!m_marks.empty())
        {
            write("enable_dynamic_overhang_speeds", 0.);
            // A body that is not a box has its ridges as a part of their own. Slice resolution would simplify the
            // body's outline and the ridges' apart from each other, so that on a curve the two would no longer be
            // mark_out apart.
            if (!box_tower() && !recipe_names("resolution"))
                write("resolution", 0.);
        }
        // Every test that prints walls has a plain seam, where the recipe does not ask for another: Seam type Regular
        // cuts no notch into the outer wall and trims nothing inside it, and Scarf joint placement Nowhere slopes no
        // seam. Seam position is Aligned on every such test and no recipe may change it, but a vase has no seam, so a
        // test that prints one gets none. Fuzzy skin is None where the recipe does not set it, since a fuzzy wall hides
        // what the user reads on the walls. A choice takes no number, so each is written as its setting's own option.
        if (m_recipe.body.kind != CalibrationBodyKind::Paths)
        {
            if (!recipe_names("seam_type"))
                lay("seam_type", std::make_unique<ConfigOptionEnum<SeamNotchType>>(sntRegular));
            if (!recipe_names("scarf_seam_placement"))
                lay("scarf_seam_placement",
                    std::make_unique<ConfigOptionEnum<ScarfSeamPlacement>>(ScarfSeamPlacement::nowhere));
            if (!prints_vase())
                lay("seam_position", std::make_unique<ConfigOptionEnum<SeamPosition>>(spAligned));
            if (!recipe_names("fuzzy_skin"))
            {
                if (scalar(m_objects, "fuzzy_skin").value_or(0.) != 0.)
                    DBG_COUNT_LOAD("CAL_FUZZY_SKIN_OFF");
                lay("fuzzy_skin", std::make_unique<ConfigOptionEnum<FuzzySkinType>>(FuzzySkinType::None));
            }
            // A wall is seamed on the painted line only near the body's surface. XY Size Compensation moves every wall
            // off it and Slice resolution moves a curved one, so both are 0 on a body with a seam line, from its spot
            // or from its file's paint. A box's walls are straight, and a body with ridges that is not a box already
            // has Slice resolution at 0.
            if (!m_recipe.body.seams.empty() || paints_seam())
            {
                write("xy_size_compensation", 0.);
                if (!box_tower() && m_marks.empty())
                    write("resolution", 0.);
            }
        }
    }

    // True where the recipe turns spiral vase on for its print
    bool prints_vase() const
    {
        return std::any_of(m_recipe.print_overrides.begin(), m_recipe.print_overrides.end(),
                           [](const CalibrationPrintOverrideSpec &entry)
                           { return entry.key == "spiral_vase" && entry.value != 0.; });
    }

    // A filament key at the test's tool as the engine takes it on a high-flow nozzle: the high-flow value where that
    // is above 0
    std::optional<double> filament_at_tool(const char *key, const char *high_flow_key) const
    {
        const std::optional<double> standard = listed(m_presets, key, tool());
        if (listed(m_presets, "nozzle_high_flow", tool()).value_or(0.) != 0.)
            if (const std::optional<double> high_flow = listed(m_presets, high_flow_key, tool());
                high_flow && *high_flow > 0.)
                return high_flow;
        return standard;
    }

    // The ceiling of every automatic speed: the filament's maximum where that is above 0, else the objects'
    double maximum_print_speed() const
    {
        const double filament =
            filament_at_tool("filament_max_print_speed", "filament_max_print_speed_high_flow").value_or(0.);
        if (filament > 0.)
            return filament;
        return scalar(m_objects, "max_print_speed").value_or(0.);
    }

    // On a speed test no speed is left automatic: the print has no flow limit to compute one from
    void automatic_speeds()
    {
        // The slowest band's speed: a flow test's band is a flow, printed at its bead's speed
        const auto speed_of = [this](const CalibrationBand &band)
        {
            return m_result.resolved.flow_test ? band.speed : band.value;
        };
        double speed = speed_of(m_result.resolved.bands.front());
        for (const CalibrationBand &band : m_result.resolved.bands)
            speed = std::min(speed, speed_of(band));
        // A maximum below 1 mm/s is not a real speed and is ignored
        const double maximum = maximum_print_speed();
        if (maximum >= 1.)
            speed = std::min(speed, maximum);

        // The switch as the presets have it, before the test's own false
        const bool auto_speed = scalar(m_presets, "auto_speed").value_or(0.) != 0.;
        const std::string &swept = m_sweep.vary.name;
        if (m_base)
            m_objects.set_key_value(swept, number_option(*print_config_def.get(swept), *m_base, false).release());

        for (const char *key : AUTOMATIC_SPEEDS)
        {
            const bool recipe_sets = recipe_names(key) || engine_sets(key) || (m_base && swept == key);
            const bool dormant = auto_speed && governed_by_auto_speed(key) && !recipe_sets;
            const std::optional<double> in_force = absolute(m_objects, key);
            if (!dormant && !(in_force && *in_force == 0.))
                continue;
            DBG_COUNT_LOAD("CAL_AUTO_SPEED_PINNED");
            lay(key, number_option(*print_config_def.get(key), speed, false));
            m_pinned_speeds.emplace_back(key);
        }
    }

    // The flow limit the profile's own prints have at the test's tool, as the presets set it: the filament's, held to
    // the print profile's cap where that is lower, over the objects' Flow ratio. A speed test's print and objects have
    // none, so it is read from the presets. 0 is no limit.
    double profile_flow_limit() const
    {
        const double filament =
            filament_at_tool("filament_max_volumetric_flow", "filament_max_volumetric_flow_high_flow").value_or(0.);
        const double cap = scalar(m_presets, "max_volumetric_flow").value_or(0.);
        const double limit = cap > 0. ? (filament > 0. ? std::min(filament, cap) : cap) : filament;
        return limit / flow_ratio_factor(scalar(m_objects, "print_flow_ratio").value_or(100.));
    }

    // A speed test with ridges: a ridge's layers are in no band's range, so they print with the objects' own value of
    // the swept speed, as the profile would print it. The test's print has no flow limit, so where the profile's own
    // limit holds that speed lower, the engine lays the swept speed at the highest whole mm/s at which every wall that
    // follows it stays within that limit, never under 1. A speed the engine pinned because the profile leaves it
    // automatic stays at the slowest band. Writes the [CALRIDGE] line.
    void ridge_speed()
    {
        if (!m_recipe.marks || m_sweep.vary.kind != CalibrationVaryKind::Setting)
            return;
        const std::string &swept = m_sweep.vary.name;
        const double own = absolute(m_objects, swept).value_or(0.);
        const double limit = profile_flow_limit();
        const auto line = [&](double profile, double laid, const char *why)
        {
            dbg_log(DBG_PERIMETERS, 0., "CALRIDGE", "setting=%s profile=%s limit=%s laid=%s why=%s", swept.c_str(),
                    calibration_number_token(profile).c_str(), calibration_number_token(limit).c_str(),
                    calibration_number_token(laid).c_str(), why);
        };
        if (std::find(m_pinned_speeds.begin(), m_pinned_speeds.end(), swept) != m_pinned_speeds.end())
            return line(absolute(m_presets, swept).value_or(0.), own, "automatic");
        // The fastest speed of the swept setting at which each wall that follows it is within the limit
        double highest = std::numeric_limits<double>::infinity();
        if (limit > 0.)
        {
            const float nozzle = float(listed(m_presets, "nozzle_diameter", tool()).value_or(0.));
            const float h = float(printed_layer_height());
            for (const WallRole &role : WALL_ROLES)
            {
                const std::optional<std::vector<double>> shares = follows_sweep(role.speed_key);
                const std::optional<ConfigOptionFloatOrPercent> width = width_of(role.width_key);
                if (!shares || !width)
                    continue;
                const std::optional<Bead> wall = line_bead(*width, nozzle, h);
                if (!wall)
                    continue;
                double share = 1.;
                for (const double percent : *shares)
                    share *= percent / 100.;
                if (share > 0.)
                    highest = std::min(highest, limit / (share * wall->area));
            }
        }
        // The highest whole mm/s; the 1e-9 keeps a quotient that doubles put a hair under a whole number at that number
        const double laid = std::isfinite(highest) ? std::max(1., std::floor(highest + 1e-9)) : own;
        if (!(laid < own))
            return line(own, own, "profile");
        lay(swept, number_option(*print_config_def.get(swept), laid, false));
        DBG_COUNT_LOAD("CAL_RIDGE_SPEED_HELD");
        line(own, laid, "flow");
    }

    // ---- the flows of a speed sweep

    // The shares of the swept key's speed a role's speed key takes, from the role up; none when it does not follow
    std::optional<std::vector<double>> follows_sweep(const std::string &speed_key) const
    {
        std::vector<double> shares;
        std::string at = speed_key;
        for (int depth = 0; depth < 8; ++depth)
        {
            if (at == m_sweep.vary.name)
                return shares;
            const auto *option = preset_option_of<ConfigOptionFloatOrPercent>(m_objects, at);
            const ConfigOptionDef *def = print_config_def.get(at);
            if (option == nullptr || !option->percent || def == nullptr || def->ratio_over.empty())
                return std::nullopt;
            shares.push_back(option->value);
            at = def->ratio_over;
        }
        return std::nullopt;
    }

    struct Bead
    {
        double spacing = 0.; // mm between the centres of two beads side by side
        double area = 0.;    // mm2, the cross-section
        double width = 0.;   // mm, the width the bead was formed from
    };

    // A wall bead as the engine forms it, in single precision: a rectangle with semicircular ends, its width 1.125
    // nozzles where the configured width is 0. None where the width is too small for the height, which the engine
    // refuses to slice.
    static std::optional<Bead> bead(const ConfigOptionFloatOrPercent &width, float nozzle, float height,
                                    bool percent_of_nozzle)
    {
        if (!(height > 0.f))
            return std::nullopt;
        const float w = !width.percent && width.value == 0.
                            ? 1.125f * nozzle
                            : float(width.get_abs_value(width.percent && percent_of_nozzle ? nozzle : height));
        const float spacing = w - height * float(1. - 0.25 * PI);
        const float area = float(height * (w - height * (1. - 0.25 * PI)));
        if (!(spacing > 0.f) || !(area > 0.f))
            return std::nullopt;
        return Bead{double(spacing), double(area), double(w)};
    }

    bool percent_of_nozzle() const { return scalar(m_objects, "extrusion_width_percent_of_nozzle").value_or(0.) != 0.; }

    // A wall or a skirt line the numbers need. One with no cross-section is left out of them and counted: the engine
    // refuses such a profile with its own sentence only when the test slices.
    std::optional<Bead> line_bead(const ConfigOptionFloatOrPercent &width, float nozzle, float height) const
    {
        const std::optional<Bead> formed = bead(width, nozzle, height, percent_of_nozzle());
        if (!formed)
            DBG_COUNT_LOAD("CAL_FLOW_NOT_FORMED");
        return formed;
    }

    // The width the objects set for a role, or their default width when the role's is 0
    std::optional<ConfigOptionFloatOrPercent> width_of(const char *key) const
    {
        const auto *width = preset_option_of<ConfigOptionFloatOrPercent>(m_objects, key);
        if (width == nullptr)
            return std::nullopt;
        if (width->value != 0.)
            return *width;
        const auto *fallback = preset_option_of<ConfigOptionFloatOrPercent>(m_objects, "extrusion_width");
        if (fallback == nullptr)
            return std::nullopt;
        return *fallback;
    }

    void flows()
    {
        CalibrationResolved &resolved = m_result.resolved;
        // A flow test's flows are its bands' values; it has no Max flow or Min flow field, and its print no limit
        if (resolved.flow_test && !resolved.bands.empty())
        {
            const auto [slowest, fastest] = std::minmax_element(resolved.bands.begin(), resolved.bands.end(),
                                                                [](const CalibrationBand &a, const CalibrationBand &b)
                                                                { return a.value < b.value; });
            resolved.fastest_flow = fastest->value;
            resolved.slowest_flow = slowest->value;
            return;
        }
        if (!resolved.speed_sweep)
            return;

        // The fastest and the slowest flow over the wall roles the sweep drives, the base counted as a band
        std::vector<double> speeds;
        for (const CalibrationBand &band : resolved.bands)
            speeds.push_back(band.value);
        if (resolved.base)
            speeds.push_back(*resolved.base);
        const float nozzle = float(listed(m_presets, "nozzle_diameter", tool()).value_or(0.));
        // The objects' Flow ratio multiplies every bead's volume, as it multiplies E in the engine
        const double factor = flow_ratio_factor(scalar(m_objects, "print_flow_ratio").value_or(100.));
        double fastest = 0.;
        double slowest = std::numeric_limits<double>::infinity();
        for (const WallRole &role : WALL_ROLES)
        {
            const std::optional<std::vector<double>> shares = follows_sweep(role.speed_key);
            const std::optional<ConfigOptionFloatOrPercent> width = width_of(role.width_key);
            if (!shares || !width)
                continue;
            const std::optional<Bead> wall = line_bead(*width, nozzle, float(resolved.layer_height));
            if (!wall)
                continue;
            for (double speed : speeds)
            {
                // A percentage of a percentage is taken from the swept key down, as the engine takes it
                for (auto share = shares->rbegin(); share != shares->rend(); ++share)
                    speed = speed * *share / 100.;
                fastest = std::max(fastest, speed * wall->area * factor);
                slowest = std::min(slowest, speed * wall->area * factor);
            }
        }
        if (!std::isfinite(slowest))
            slowest = 0.;
        resolved.fastest_flow = fastest;
        resolved.slowest_flow = slowest;

        // Max flow starts at the filament's limit, kept within the field's bounds; when the filament sets none, it
        // starts at the sweep's own number. Min flow starts at 0, which means no minimum.
        const double filament =
            filament_at_tool("filament_max_volumetric_flow", "filament_max_volumetric_flow_high_flow").value_or(0.);
        resolved.filament_flow_unset = !(filament > 0.);
        const double own = std::clamp(std::ceil(fastest * (1. + CAL_FLOW_LIMIT_HEADROOM_PERCENT / 100.) -
                                                CAL_FLOW_TOLERANCE_MM3_S),
                                      MAX_FLOW_LOWEST, MAX_FLOW_HIGHEST);
        const double from_presets = resolved.filament_flow_unset
                                        ? own
                                        : std::clamp(filament, MAX_FLOW_LOWEST, MAX_FLOW_HIGHEST);
        resolved.flow_limit = m_typed_flow_limit.value_or(from_presets);
        resolved.flow_floor = m_typed_flow_floor.value_or(0.);
        resolved.params.push_back({FLOW_LIMIT_ID, resolved.flow_limit, "", "", m_typed_flow_limit.has_value()});
        resolved.params.push_back({FLOW_FLOOR_ID, resolved.flow_floor, "", "", m_typed_flow_floor.has_value()});
    }

    // ---- a drawn body

    // An extrusion width of the objects as the engine reads it, in double: 0 means 1.125 times the nozzle diameter,
    // and a percentage is of the nozzle when the objects set Percentages relative to nozzle size, otherwise of the
    // layer height
    double drawn_width(const char *key, double nozzle, double height) const
    {
        const std::optional<ConfigOptionFloatOrPercent> width = width_of(key);
        if (!width)
            return 0.;
        if (!width->percent && width->value == 0.)
            return 1.125 * nozzle;
        return width->get_abs_value(width->percent && percent_of_nozzle() ? nozzle : height);
    }

    // A field of the pattern as the recipe writes it, which the guard has already checked is a finite number
    double pattern_field(const char *name) const
    {
        const auto found = m_recipe.body.pattern_fields.find(name);
        return found == m_recipe.body.pattern_fields.end() ? 0. : found->second.literal;
    }

    // The pattern of a paths body, made from the cells and the objects' configuration with the recipe's entries
    // applied on top. If the generator refuses it, the resolve stops with the refusal's token; if the generator draws
    // it, the pattern sets the body's size. No other body has a pattern.
    bool drawn()
    {
        if (m_recipe.body.kind != CalibrationBodyKind::Paths)
            return true;
        CalibrationResolved &resolved = m_result.resolved;
        const bool lines = m_recipe.body.pattern == PA_LINES;
        DrawnInput input;
        input.kind = lines ? DrawnPatternKind::Lines : DrawnPatternKind::Corners;
        input.count = int(m_count);
        if (m_recipe.labels)
        {
            // Number every cell whose index, counted from 0, is a multiple of labels.every, and leave the text of the
            // others empty
            const size_t every = size_t(m_recipe.labels->every);
            input.numbers.reserve(m_bands.size());
            for (size_t k = 0; k < m_bands.size(); ++k)
                input.numbers.push_back(k % every == 0 ? m_bands[k].shown : std::string());
            input.digit_height = m_recipe.labels->height_mm;
        }
        input.nozzle = listed(m_presets, "nozzle_diameter", tool()).value_or(0.);
        // The heights the slicer prints: a height within 0.0005 mm of a third, a sixth, a seventh or a ninth of a
        // millimetre is that fraction, and a pattern drawn at the height as typed would not be installed on its layers
        input.first_layer_height = exact_layer_height(resolved.first_layer_height);
        input.layer_height = exact_layer_height(resolved.layer_height);
        if (input.first_layer_height != resolved.first_layer_height || input.layer_height != resolved.layer_height)
            DBG_COUNT_LOAD("CAL_DRAWN_HEIGHT_EXACT");
        input.layers = int(pattern_field("layers"));
        if (lines)
        {
            // A line keeps one width on every layer, so the three widths the lines print with must be one width: the
            // first layer's at its own height, and both walls' at the layer height
            const double first = drawn_width("first_layer_extrusion_width", input.nozzle, input.first_layer_height);
            const double inner = drawn_width("perimeter_extrusion_width", input.nozzle, input.layer_height);
            const double outer = drawn_width("external_perimeter_extrusion_width", input.nozzle, input.layer_height);
            if (inner != first || outer != first)
            {
                DBG_COUNT_LOAD("CAL_PATTERN_NOT_DRAWABLE");
                return cause(CalibrationCode::pattern_not_drawable, {"width"});
            }
            input.width = first;
            input.line_spacing = pattern_field("line_spacing_mm");
            input.slow_length = pattern_field("slow_length_mm");
            input.fast_length = pattern_field("fast_length_mm");
        }
        else
        {
            input.width = drawn_width("external_perimeter_extrusion_width", input.nozzle, input.layer_height);
            input.first_layer_width = drawn_width("first_layer_extrusion_width", input.nozzle,
                                                  input.first_layer_height);
            input.walls = int(pattern_field("walls"));
            input.side_length = pattern_field("side_length_mm");
            input.corner_angle = pattern_field("corner_angle_deg");
            input.group_gap = pattern_field("group_gap_mm");
        }

        const DrawnPattern pattern = drawn_pattern(input);
        if (pattern.refused != DrawnRefusal::None)
        {
            DBG_COUNT_LOAD("CAL_PATTERN_NOT_DRAWABLE");
            return cause(CalibrationCode::pattern_not_drawable, {refusal_token(pattern.refused)});
        }
        double height = 0.;
        for (const double layer : pattern.heights)
            height += layer;
        m_drawn_size = Vec3d(pattern.highest.x - pattern.lowest.x, pattern.highest.y - pattern.lowest.y, height);
        resolved.drawn = std::move(input);
        return true;
    }

    // The flow limit as the engine works it out at the test's tool: the objects' maximum caps the filament's, on a high
    // flow nozzle the high flow one, and is used on its own when the filament sets none. It is divided by the objects'
    // Flow ratio, so a limit of 0 stays no limit.
    double flow_limit() const
    {
        const double filament =
            filament_at_tool("filament_max_volumetric_flow", "filament_max_volumetric_flow_high_flow").value_or(0.);
        const double objects = scalar(m_objects, "max_volumetric_flow").value_or(0.);
        return (objects > 0. ? (filament > 0. ? std::min(filament, objects) : objects) : filament) /
               flow_ratio_factor(scalar(m_objects, "print_flow_ratio").value_or(100.));
    }

    // ---- a sized tower: its ridges, its walls' acceleration and speed, and the size its walls need

    // A tower, a box or a column, or one fixed mesh swept by height works out its own size where its recipe says so
    bool sized_tower() const
    {
        return m_recipe.sized && m_sweep.axis == CalibrationAxis::Height &&
               (m_recipe.body.kind == CalibrationBodyKind::Tower || one_fixed_mesh());
    }

    // The box tower, whose size keeps lines of its own
    bool box_tower() const
    {
        return m_recipe.body.kind == CalibrationBodyKind::Tower && m_recipe.body.shape == CalibrationTowerShape::Box;
    }

    // How far a ridge stands out past the body: the ridge's share of the width the engine prints the outer wall with on
    // a layer above the first, or of 1.125 nozzles where that width forms no bead
    void ridges()
    {
        CalibrationResolved &resolved = m_result.resolved;
        if (resolved.marks.empty())
            return;
        const float nozzle = float(listed(m_presets, "nozzle_diameter", tool()).value_or(0.));
        double width = 1.125 * double(nozzle);
        // A flow test's ridge stands out by its share of the smallest bead, so that it rests on every band's wall
        if (resolved.flow_test)
        {
            if (const std::optional<CalibrationFlowBounds> bounds = flow_bounds())
                width = bounds->smallest_width;
        }
        else if (const std::optional<ConfigOptionFloatOrPercent> outer = width_of("external_perimeter_extrusion_width"))
            if (const std::optional<Bead> wall = line_bead(*outer, nozzle, float(printed_layer_height())))
                width = wall->width;
        resolved.mark_out = CAL_RIDGE.out_of_wall * width;
    }

    // The acceleration the printer runs the walls at, where the recipe sets the walls' acceleration: the recipe's value,
    // the outer wall's or else the inner wall's, lowered to the limit of the printer's own firmware where that is lower
    void walls_acceleration()
    {
        const bool outer = recipe_names("external_perimeter_acceleration");
        if (!outer && !recipe_names("perimeter_acceleration"))
            return;
        const double asked =
            scalar(m_objects, outer ? "external_perimeter_acceleration" : "perimeter_acceleration").value_or(0.);
        if (!(asked > 0.))
            return;
        CalibrationResolved &resolved = m_result.resolved;
        resolved.wall_acceleration = asked;
        resolved.wall_acceleration_asked = asked;
        const CalibrationMachineLimits limits = calibration_machine_limits(m_presets, CalibrationAxes::XY);
        if (limits.acceleration > 0. && limits.acceleration < asked)
        {
            resolved.wall_acceleration = limits.acceleration;
            resolved.wall_acceleration_limit = limits.acceleration_key;
            DBG_COUNT_LOAD("CAL_WALL_ACCELERATION_LIMITED");
        }
    }

    // The acceleration a sized test is sized with, where it comes from, the key of the limit that holds it, and the
    // field where the printer's limit is entered. Where the file sets the walls' acceleration: that, as
    // walls_acceleration leaves it, which is the limit's where the limit lowers it. Otherwise, where the objects have a
    // Default acceleration above 0, the lower of the outer wall's (the first above 0 of External perimeters, Perimeters
    // and Default) and the inner wall's (the first above 0 of Perimeters and Default), which is the limit's where the
    // printer's limit is at or under it. With no Default acceleration the generator writes no print acceleration and
    // the firmware runs the walls at its own limit, so the limit's; and where the printer gives no limit either,
    // CAL_ASSUMED_ACCELERATION. wall_acceleration is left as the file has it.
    void sized_acceleration()
    {
        CalibrationResolved &resolved = m_result.resolved;
        resolved.acceleration_limit_field = acceleration_limit_field(m_presets);
        if (resolved.wall_acceleration > 0.)
        {
            resolved.sizing_acceleration = resolved.wall_acceleration;
            resolved.acceleration_limit = resolved.wall_acceleration_limit;
            resolved.acceleration_from = resolved.wall_acceleration_limit.empty() ? CalibrationAccelerationFrom::recipe
                                                                                  : CalibrationAccelerationFrom::limit;
            return;
        }
        const auto first_above_zero = [this](std::initializer_list<const char *> keys)
        {
            for (const char *key : keys)
                if (const double value = scalar(m_objects, key).value_or(0.); value > 0.)
                    return value;
            return 0.;
        };
        double profile = 0.;
        if (scalar(m_objects, "default_acceleration").value_or(0.) > 0.)
            profile = std::min(first_above_zero({"external_perimeter_acceleration", "perimeter_acceleration",
                                                 "default_acceleration"}),
                               first_above_zero({"perimeter_acceleration", "default_acceleration"}));
        const CalibrationMachineLimits limits = calibration_machine_limits(m_presets, CalibrationAxes::XY);
        if (profile > 0. && !(limits.acceleration > 0. && limits.acceleration <= profile))
        {
            resolved.sizing_acceleration = profile;
            resolved.acceleration_from = CalibrationAccelerationFrom::profile;
        }
        else if (limits.acceleration > 0.)
        {
            resolved.sizing_acceleration = limits.acceleration;
            resolved.acceleration_from = CalibrationAccelerationFrom::limit;
            resolved.acceleration_limit = limits.acceleration_key;
        }
        else
        {
            resolved.sizing_acceleration = CAL_ASSUMED_ACCELERATION;
            resolved.acceleration_from = CalibrationAccelerationFrom::assumed;
        }
    }

    // The faster of the two feeds the generator writes for the test's walls on the layers the test reads, its bands; a
    // ridge's layers and the first layer are never read. Under a sweep of a wall speed a wall whose speed follows the
    // swept one prints at the fastest band's value times its shares. Any other wall's speed is its speed key in
    // absolute terms, and automatic where the objects have Auto speed on or that speed is 0; an automatic speed is the
    // flow limit over the wall's own bead, held to the maximum print speed. Every speed is held to the flow limit the
    // test's print has over that bead: none on a speed test. None where a wall's speed is automatic and there is no
    // flow limit.
    std::optional<double> wall_feed() const
    {
        // A flow test's walls print at each band's bead's speed, with no flow limit
        if (m_result.resolved.flow_test)
        {
            std::optional<double> fastest;
            for (const CalibrationBand &band : m_result.resolved.bands)
                fastest = std::max(fastest.value_or(band.speed), band.speed);
            return fastest;
        }
        const float nozzle = float(listed(m_presets, "nozzle_diameter", tool()).value_or(0.));
        const float h = float(printed_layer_height());
        const double flow = speed_test() ? 0. : flow_limit();
        const bool auto_speed = scalar(m_objects, "auto_speed").value_or(0.) != 0.;
        std::optional<double> fastest_band;
        if (m_result.resolved.speed_sweep)
            for (const CalibrationBand &band : m_result.resolved.bands)
                fastest_band = std::max(fastest_band.value_or(band.value), band.value);
        std::optional<double> feed;
        const auto bead_of = [&](const WallRole &role) -> std::optional<Bead>
        {
            const std::optional<ConfigOptionFloatOrPercent> width = width_of(role.width_key);
            return width ? line_bead(*width, nozzle, h) : std::nullopt;
        };
        for (const WallRole &role : WALL_ROLES)
        {
            const std::optional<std::vector<double>> shares = fastest_band ? follows_sweep(role.speed_key)
                                                                           : std::nullopt;
            if (shares)
            {
                // A percentage of a percentage is taken from the swept key down, as the engine takes it
                double speed = *fastest_band;
                for (auto share = shares->rbegin(); share != shares->rend(); ++share)
                    speed = speed * *share / 100.;
                // A wall with no cross-section is refused by the engine when the test slices
                if (bead_of(role))
                    feed = std::max(feed.value_or(0.), speed);
                continue;
            }
            const double set = absolute(m_objects, role.speed_key).value_or(0.);
            const bool automatic = auto_speed || set == 0.;
            if (automatic && !(flow > 0.))
                return std::nullopt;
            const std::optional<Bead> wall = bead_of(role);
            if (!wall)
                continue;
            const double speed = volumetric_speed_cap(automatic ? flow / wall->area : set, flow, wall->area,
                                                      maximum_print_speed(), automatic);
            feed = std::max(feed.value_or(0.), speed);
        }
        return feed;
    }

    // The size a sized tower is wanted at: the recipe's, or the side its walls need where that is larger. A wall's own
    // path is shorter than the side by the allowance, and needs factor * v * v / a to reach the speed v at the
    // acceleration a and hold it, with v the wall feed lowered to the printer's maximum speed. Where the feed is not known
    // the size is the recipe's.
    void size_wanted()
    {
        if (!sized_tower())
            return;
        sized_acceleration();
        if (!box_tower())
            return body_size_wanted();
        CalibrationResolved &resolved = m_result.resolved;
        const Vec2d recipe_size(m_recipe.body.size_mm.x(), m_recipe.body.size_mm.y());
        const double nozzle = listed(m_presets, "nozzle_diameter", tool()).value_or(0.);
        const double h = printed_layer_height();
        m_sized.a = resolved.sizing_acceleration;
        m_sized.factor = std::max(CAL_REACH_FACE_FACTOR, calibration_bare_face_factor(m_presets));
        m_sized.allowance = walls_allowance(nozzle, h);
        resolved.size_wanted = recipe_size;
        resolved.size_why = CalibrationSizeWhy::Unknown;
        const std::optional<double> feed = wall_feed();
        if (feed && *feed > 0. && m_sized.a > 0.)
        {
            double v = *feed;
            const CalibrationMachineLimits limits = calibration_machine_limits(m_presets, CalibrationAxes::XY);
            if (limits.speed > 0. && limits.speed < v)
            {
                v = limits.speed;
                resolved.wall_speed_limit = limits.speed_key;
                DBG_COUNT_LOAD("CAL_WALL_SPEED_LIMITED");
            }
            resolved.wall_feed = *feed;
            resolved.wall_speed = v;
            m_sized.feed = *feed;
            m_sized.v = v;
            m_sized.need = m_sized.factor * v * v / m_sized.a;
            const double side = std::ceil(m_sized.need + m_sized.allowance - 1e-6);
            resolved.size_needed = Vec2d(side, side);
            resolved.size_wanted = recipe_size.cwiseMax(resolved.size_needed);
            resolved.size_why = resolved.size_wanted == recipe_size ? CalibrationSizeWhy::Recipe
                                                                    : CalibrationSizeWhy::Reach;
        }
        resolved.body_size.x() = resolved.size_wanted.x();
        resolved.body_size.y() = resolved.size_wanted.y();
    }

    // What a wall's own path loses against the side: the outer and the inner wall's widths at each end. A flow test
    // prints one wall, at each band's own width, and the size is worked out for its fastest band, taken for both.
    double walls_allowance(double nozzle, double h) const
    {
        const std::vector<CalibrationBand> &bands = m_result.resolved.bands;
        if (m_result.resolved.flow_test && !bands.empty())
            return 4. * std::max_element(bands.begin(), bands.end(),
                                         [](const CalibrationBand &a, const CalibrationBand &b)
                                         { return a.speed < b.speed; })
                            ->width;
        return 2. * (drawn_width("external_perimeter_extrusion_width", nozzle, h) +
                     drawn_width("perimeter_extrusion_width", nozzle, h));
    }

    // The middle of the highest band as a share of the body's height, where a sized body's outline is read: a body
    // that narrows has its shortest walls there. The middle of the body where there is no band.
    double highest_band_share() const
    {
        // A flow test's highest band has its own count of layers
        const std::vector<CalibrationBand> &bands = m_result.resolved.bands;
        const int highest = m_result.resolved.flow_test && !bands.empty() ? bands.back().layers : m_band_layers;
        const size_t layers = size_t(std::max(highest, 0));
        if (m_tops.size() <= layers || !(m_tops.back() > 0.))
            return 0.5;
        return 0.5 * (m_tops[m_tops.size() - 1 - layers] + m_tops.back()) / m_tops.back();
    }

    // The X and Y of a sized body's box at its recipe's size: the box of a column's corners, or a fixed mesh's box
    Vec2d body_box() const
    {
        if (const CalibrationMesh *fixed = fixed_mesh())
            return Vec2d(fixed->highest.x() - fixed->lowest.x(), fixed->highest.y() - fixed->lowest.y());
        const std::vector<Vec2d> corners = calibration_column_outline(m_recipe.body.sides, m_recipe.body.diameter_mm);
        if (corners.empty())
            return Vec2d::Zero();
        Vec2d lowest = corners.front();
        Vec2d highest = corners.front();
        for (const Vec2d &corner : corners)
        {
            lowest = lowest.cwiseMin(corner);
            highest = highest.cwiseMax(corner);
        }
        return highest - lowest;
    }

    // The size a sized body that is not a box is wanted at: one scale for X and Y, at which the printer runs at the
    // wall speed over a third of the walls' length or more on the body's outline at the middle of its highest band.
    // The longer side of the body's box at that scale is rounded up to a whole millimetre, and the body is never wanted
    // smaller than its recipe has it. The speed is the wall feed lowered to the printer's maximum speed, as for a box.
    // Where the feed is not known, or the outline has no edge, the size is the recipe's and not known.
    void body_size_wanted()
    {
        const auto started = std::chrono::steady_clock::now();
        CalibrationResolved &resolved = m_result.resolved;
        const double nozzle = listed(m_presets, "nozzle_diameter", tool()).value_or(0.);
        const double h = printed_layer_height();
        m_sized.a = resolved.sizing_acceleration;
        m_reach.bare = calibration_bare_face_factor(m_presets);
        m_sized.factor = std::max(CAL_REACH_FACE_FACTOR, m_reach.bare);
        m_sized.allowance = walls_allowance(nozzle, h);
        m_reach.box = body_box();
        m_reach.longer = std::max(m_reach.box.x(), m_reach.box.y());

        // The outline is read once; its hull measures the skirt's loops when the body is placed
        const std::vector<ExPolygons> outlines = calibration_body_outlines(m_recipe, {highest_band_share()});
        const ExPolygons outline = outlines.empty() ? ExPolygons() : outlines.front();
        for (const ExPolygon &island : outline)
        {
            m_reach.outline += unscaled(island.contour.length());
            for (const Polygon &hole : island.holes)
                m_reach.outline += unscaled(hole.length());
        }
        m_reach.hull = outline.empty() ? 0. : unscaled(Geometry::convex_hull(outline).length());
        // The innermost wall lies inside the outline by the outer wall's width and the inner wall's
        m_reach.runs = calibration_runs(outline, 0.5 * m_sized.allowance);

        resolved.size_why = CalibrationSizeWhy::Unknown;
        double needed = 0.;
        const std::optional<double> feed = wall_feed();
        if (feed && *feed > 0. && m_sized.a > 0. && m_reach.longer > 0. && !m_reach.runs.empty())
        {
            double v = *feed;
            const CalibrationMachineLimits limits = calibration_machine_limits(m_presets, CalibrationAxes::XY);
            if (limits.speed > 0. && limits.speed < v)
            {
                v = limits.speed;
                resolved.wall_speed_limit = limits.speed_key;
                DBG_COUNT_LOAD("CAL_WALL_SPEED_LIMITED");
            }
            resolved.wall_feed = *feed;
            resolved.wall_speed = v;
            m_sized.feed = *feed;
            m_sized.v = v;
            m_sized.need = m_sized.factor * v * v / m_sized.a;
            const double exact = calibration_needed_scale({m_reach.runs}, v, m_sized.a, m_reach.bare);
            // A scale that is not a finite number above 0 leaves the size not known
            if (std::isfinite(exact) && exact > 0.)
            {
                m_reach.needed_side = std::ceil(exact * m_reach.longer - 1e-6);
                needed = m_reach.needed_side / m_reach.longer;
                resolved.size_needed = m_reach.box * needed;
                resolved.size_why = needed > 1. ? CalibrationSizeWhy::Reach : CalibrationSizeWhy::Recipe;
            }
        }
        m_reach.wanted_side = needed > 1. ? m_reach.needed_side : m_reach.longer;
        resolved.body_scale = m_reach.longer > 0. ? m_reach.wanted_side / m_reach.longer : 1.;
        resolved.size_wanted = m_reach.box * resolved.body_scale;
        resolved.body_size.x() = resolved.size_wanted.x();
        resolved.body_size.y() = resolved.size_wanted.y();
        m_reach.ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    }

    // The fast part of a drawn line: the speed asked for it, the speed the flow limit lets it print at, and the speed
    // the printer can reach over its length. They are worked out for the layers above the first, where the test's
    // speeds and values are printed. A fast part that the flow limit brings too close to the slow part is still built,
    // and the test is refused. Every other test leaves the three at 0.
    void drawn_speeds()
    {
        CalibrationResolved &resolved = m_result.resolved;
        if (!resolved.drawn || resolved.drawn->kind != DrawnPatternKind::Lines)
            return;
        const DrawnInput &input = *resolved.drawn;
        const double h = input.layer_height;
        const double area = h * (input.width - h * (1. - PI / 4.));
        const double flow = flow_limit();
        // The speed a part prints at under that limit, from the engine's own cap; a speed within the tolerance of the
        // limit is not lowered
        const auto printed = [&](double speed)
        {
            return flow > 0. && speed * area - CAL_FLOW_TOLERANCE_MM3_S > flow
                       ? volumetric_speed_cap(speed, flow, area, 0., false)
                       : speed;
        };
        const double asked = absolute(m_objects, "external_perimeter_speed").value_or(0.);
        const double slow = printed(absolute(m_objects, "perimeter_speed").value_or(0.));
        const double fast = printed(asked);
        resolved.fast_speed_asked = asked;
        resolved.fast_speed_held_by_flow = fast < asked ? fast : 0.;
        if (!(fast >= slow + CAL_DRAWN_MIN_SPEED_STEP_MM_S))
        {
            DBG_COUNT_LOAD("CAL_FAST_SPEED_TOO_LOW");
            // The cause carries the least step between the speeds, so its sentence can say how far apart they must be
            cause(CalibrationCode::fast_speed_too_low, {calibration_number_token(slow), calibration_number_token(fast),
                                                        calibration_number_token(CAL_DRAWN_MIN_SPEED_STEP_MM_S)});
        }

        // The firmware and How to apply limits, read once. The two Marlin rows below are read on a Marlin printer
        // alone, and where the presets lack either setting neither row is read.
        const std::optional<double> flavor_read = scalar(m_presets, "gcode_flavor");
        const std::optional<double> usage_read = scalar(m_presets, "machine_limits_usage");
        bool acceleration_lowered = false;
        bool feed_capped = false;
        if (flavor_read && usage_read)
        {
            const GCodeFlavor flavor = GCodeFlavor(int(*flavor_read));
            const MachineLimitsUsage usage = MachineLimitsUsage(int(*usage_read));
            acceleration_lowered = machine_limits_written(flavor, usage);
            feed_capped = machine_limits_family(flavor) == MachineLimitsFamily::Marlin &&
                          machine_limits_in_use(flavor, usage);
        }

        // The speed reached when accelerating from the slow part's speed over the fast part's length, at the
        // acceleration the engine uses for an outer wall above the first layer, then capped by the feed rate limit
        // along the line on a Marlin printer whose machine limits are in use
        std::optional<double> reach;
        if (scalar(m_objects, "default_acceleration").value_or(0.) > 0.)
        {
            double acceleration = 0.;
            for (const char *key :
                 {"external_perimeter_acceleration", "perimeter_acceleration", "default_acceleration"})
                if (const double value = scalar(m_objects, key).value_or(0.); value > 0.)
                {
                    acceleration = value;
                    break;
                }
            // The writer lowers a print acceleration to Maximum acceleration when extruding, rounded to a whole
            // number, where the machine limits are written to the G-code: on a Marlin printer alone
            const double limit = std::round(listed(m_presets, "machine_max_acceleration_extruding", 0).value_or(0.));
            if (acceleration_lowered && limit > 0.)
                acceleration = std::min(acceleration, limit);
            reach = std::sqrt(slow * slow + acceleration * input.fast_length);
        }
        // The lines run along X, so unturned Maximum feedrate X alone caps them. Turned, each axis's limit caps the
        // line at that limit over the share of the line's length that runs along the axis, and the lower of the two
        // holds; an axis with no limit, or along which the line does not run, holds nothing.
        double feed = 0.;
        if (feed_capped)
        {
            const double x_limit = listed(m_presets, "machine_max_feedrate_x", 0).value_or(0.);
            if (resolved.rotation == 0.)
                feed = x_limit;
            else
            {
                const double y_limit = listed(m_presets, "machine_max_feedrate_y", 0).value_or(0.);
                const Vec2d along = calibration_turned({Vec2d(1., 0.)}, resolved.rotation).front();
                double held = std::numeric_limits<double>::infinity();
                if (x_limit > 0. && along.x() != 0.)
                    held = std::min(held, x_limit / std::abs(along.x()));
                if (y_limit > 0. && along.y() != 0.)
                    held = std::min(held, y_limit / std::abs(along.y()));
                if (std::isfinite(held))
                    feed = held;
            }
        }
        if (feed > 0.)
            reach = reach ? std::min(*reach, feed) : feed;
        resolved.fast_speed_held_by_acceleration = reach && *reach < fast ? *reach : 0.;
    }

    // ---- the bed and the printer's height

    // The largest value of a length the sweep varies, or the objects' value of it
    double length_of(const char *key) const
    {
        if (m_sweep.vary.kind == CalibrationVaryKind::Setting && m_sweep.vary.name == key)
        {
            double largest = m_base.value_or(-std::numeric_limits<double>::infinity());
            for (const CalibrationBand &band : m_result.resolved.bands)
                largest = std::max(largest, band.value);
            return largest;
        }
        return scalar(m_objects, key).value_or(0.);
    }

    // What the objects print outside their own outline: the brim and its gap, a positive XY compensation and the
    // fuzzy skin. A brim on the inside only is counted all the same.
    double objects_margin() const
    {
        double margin = 0.;
        const double brim = length_of("brim_width");
        if (brim > 0.)
            margin += brim + std::max(0., length_of("brim_separation"));
        margin += std::max(0., length_of("xy_size_compensation"));
        const ConfigOption *fuzzy = preset_option(m_objects, "fuzzy_skin");
        if (fuzzy != nullptr && fuzzy->serialize() != "none")
            margin += std::max(0., length_of("fuzzy_skin_thickness"));
        return margin;
    }

    // True when the print lays a skirt: at least one loop, with a height or as a draft shield
    bool skirt_printed() const
    {
        const double loops_set = scalar(m_presets, "skirts").value_or(0.);
        const double height = scalar(m_presets, "skirt_height").value_or(0.);
        const bool shield = scalar(m_presets, "draft_shield").value_or(0.) == double(dsEnabled);
        return loops_set > 0. && (height > 0. || shield);
    }

    // The skirt's line as the print forms it, once for every outline the fit measures it around. None when the print
    // lays no skirt or the line has no cross-section.
    std::optional<Bead> skirt_line() const
    {
        if (!skirt_printed())
            return std::nullopt;
        ConfigOptionFloatOrPercent width;
        if (const auto *first = preset_option_of<ConfigOptionFloatOrPercent>(m_presets, "first_layer_extrusion_width"))
            width = *first;
        if (width.value == 0.)
            if (const auto *perimeter = preset_option_of<ConfigOptionFloatOrPercent>(m_objects,
                                                                                     "perimeter_extrusion_width"))
                width = *perimeter;
        if (width.value == 0.)
            if (const auto *fallback = preset_option_of<ConfigOptionFloatOrPercent>(m_objects, "extrusion_width"))
                width = *fallback;
        // The skirt's nozzle is the support extruder's; 0 there reads as the first extruder
        const size_t support_tool = size_t(int(scalar(m_objects, "support_material_extruder").value_or(1.)) - 1);
        const float nozzle = float(listed(m_presets, "nozzle_diameter", support_tool).value_or(0.));
        const float first_height = float(absolute(m_presets, "first_layer_height").value_or(0.));
        return line_bead(width, nozzle, first_height);
    }

    // How far the print's skirt reaches beyond the objects' margin when it goes around an outline of that length: its
    // distance and its loops, each loop one line spacing of the first layer. Each loop is taken as short as the outline
    // it goes around, so the loops that a minimum length asks for are counted high.
    double skirt_margin(double outline, const std::optional<Bead> &line) const
    {
        if (!skirt_printed())
            return 0.;
        double spacing = 0.;
        double loops = scalar(m_presets, "skirts").value_or(0.);
        if (line)
        {
            spacing = line->spacing;
            // The loops a minimum length of filament asks for, at the test's tool
            const double minimum = scalar(m_presets, "min_skirt_length").value_or(0.);
            const double diameter = listed(m_presets, "filament_diameter", tool()).value_or(0.);
            // The skirt prints at the profile's Flow ratio, not at an object's
            const double multiplier = listed(m_presets, "extrusion_multiplier", tool()).value_or(1.) *
                                      flow_ratio_factor(scalar(m_presets, "print_flow_ratio").value_or(100.));
            const bool volumetric = scalar(m_presets, "use_volumetric_e").value_or(0.) != 0.;
            const double filament_section = volumetric ? 1. : diameter * diameter * 0.25 * PI;
            const double per_loop = filament_section > 0. ? outline * line->area * multiplier / filament_section : 0.;
            if (minimum > 0. && per_loop > 0.)
                loops = std::max(loops, std::ceil(minimum / per_loop));
        }
        return scalar(m_presets, "skirt_distance").value_or(0.) + loops * spacing;
    }

    // The bed's outline, or null for a bed with no outline: fewer than three points, or a point with a coordinate that
    // is not a finite number. It is read without preset_option, because a missing bed refuses the test and is not
    // counted as a missing key.
    const std::vector<Vec2d> *bed_outline() const
    {
        const auto *bed = m_presets.option<ConfigOptionPoints>("bed_shape");
        if (bed == nullptr || bed->values.size() < 3)
            return nullptr;
        for (const Vec2d &point : bed->values)
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return nullptr;
        return &bed->values;
    }

    // The test's objects laid out on the bed
    struct Placed
    {
        int columns = 1;
        Vec2d size = Vec2d::Zero();  // of all the objects together, with no margin
        double margin = 0.;          // what the print adds around them on each side
        Vec2d first = Vec2d::Zero(); // the center of the first object's footprint
        Vec2d pitch = Vec2d::Zero(); // the grid's, from one object's center to the next; zero for one object
        bool fits = false;           // the objects and the margin lie on the bed there
    };

    // The room one object takes on the bed at a size and a Rotation
    struct Room
    {
        std::vector<Vec2d> hull;         // mm: the body's convex outline around its origin, unturned
        std::vector<Vec2d> outline;      // mm: that outline turned by the Rotation
        Vec2d footprint = Vec2d::Zero(); // mm: the box of the turned outline, with round ridges on every side
        Vec2d center = Vec2d::Zero();    // mm: that box's center from the object's origin
        double round_out = 0.;           // mm: how far round ridges stand past the outline on every side
    };

    // The room one object takes at the size and the Rotation of at. A box tower's ridges have square corners and turn
    // with its box, so its outline holds them; a column's and a fixed mesh's are round and stand mark_out past the
    // outline on every side at any angle. At exactly 0 the footprint is the body's box with its ridges and its center
    // the origin, by the arithmetic of the fit with no turn, so an unturned test is placed and refused as it was. A
    // fixed mesh on a base is its hull's box at every angle, 0 included, since the base reaches past its ridges. A body
    // with no outline, which only a recipe made past the reader can ask for, is taken as its box and counted.
    Room room_of(const CalibrationResolved &at) const { return room_around(calibration_body_hull(m_recipe, at), at); }

    // The same with the body's outline at the size of at already worked out
    Room room_around(std::vector<Vec2d> hull, const CalibrationResolved &at) const
    {
        Room room;
        // A base reaches past the ridges on every side, so its hull holds them at any angle
        const bool on_base = fixed_on_base();
        room.round_out = box_tower() || on_base ? 0. : at.mark_out;
        room.hull = std::move(hull);
        if (room.hull.empty())
        {
            // The hull's own counter says why it is empty; this one says the room was taken from the body's box
            DBG_COUNT_LOAD("CAL_HULL_BOX_FALLBACK");
            const double square_out = box_tower() || on_base ? at.mark_out : 0.;
            const Vec2d half(0.5 * at.body_size.x() + square_out, 0.5 * at.body_size.y() + square_out);
            room.hull = {Vec2d(-half.x(), -half.y()), Vec2d(half.x(), -half.y()), half, Vec2d(-half.x(), half.y())};
        }
        room.outline = calibration_turned(room.hull, at.rotation);
        // A body on a base takes the box of its hull at every angle
        if (at.rotation == 0. && !on_base)
        {
            room.footprint = Vec2d(at.body_size.x() + 2. * at.mark_out, at.body_size.y() + 2. * at.mark_out);
            return room;
        }
        Vec2d lowest = room.outline.front();
        Vec2d highest = lowest;
        for (const Vec2d &point : room.outline)
        {
            lowest = lowest.cwiseMin(point);
            highest = highest.cwiseMax(point);
        }
        room.footprint = highest - lowest + Vec2d::Constant(2. * room.round_out);
        room.center = 0.5 * (lowest + highest);
        return room;
    }

    // Places one object with the center of its footprint at the middle of the bed's box, rounded to a whole millimetre
    // on each axis, or at the exact middle where only that fits. It fits where its turned outline lies on the bed with
    // the margin, and its round ridges, to spare all round it.
    static Placed place_one(const Room &room, double margin, const std::vector<Vec2d> *outline,
                            const CalibrationLayout &bed)
    {
        Placed placed;
        placed.size = room.footprint;
        placed.margin = margin;
        const auto on_bed = [&](const Vec2d &first)
        {
            if (outline == nullptr)
                return false;
            // The object's origin is the footprint's center less the center's place from the origin
            std::vector<Vec2d> laid = room.outline;
            for (Vec2d &point : laid)
                point += first - room.center;
            return calibration_outline_on_bed(*outline, laid, margin + room.round_out);
        };
        const Vec2d centred = 0.5 * (bed.bed_lowest + bed.bed_highest);
        Vec2d first(to_nearest(centred.x()), to_nearest(centred.y()));
        placed.fits = on_bed(first);
        if (!placed.fits && on_bed(centred))
        {
            first = centred;
            placed.fits = true;
        }
        placed.first = first;
        return placed;
    }

    // Places the objects with the first one centred on the bed's box, rounded to a whole millimetre on each axis. Where
    // several objects and their margin would then pass the box's rear or right edge, they are moved back by whole
    // millimetres, so that what does not fit is off the front or the left. Where they then do not lie on the bed but
    // would when centred exactly, they are centred exactly.
    static Placed place(int columns, const Vec2d &size, const Vec2d &footprint, double margin, bool several,
                        const std::vector<Vec2d> *outline, const CalibrationLayout &bed)
    {
        Placed placed;
        placed.columns = columns;
        placed.size = size;
        placed.margin = margin;
        // From the first object's centre to the front left corner, and from the last object's to the rear right
        const Vec2d reach(0.5 * footprint.x() + margin, 0.5 * footprint.y() + margin);
        const auto on_bed = [&](const Vec2d &first)
        {
            return outline != nullptr && rectangle_on_bed(*outline, first - reach, first + size - footprint + reach);
        };
        const Vec2d centred = 0.5 * (bed.bed_lowest + bed.bed_highest) - 0.5 * (size - footprint);
        Vec2d first(to_nearest(centred.x()), to_nearest(centred.y()));
        for (int axis = 0; axis < 2 && several; ++axis)
            if (first[axis] + size[axis] - 0.5 * footprint[axis] + margin > bed.bed_highest[axis] + LAYOUT_TOLERANCE_MM)
                first[axis] = rounded_down(bed.bed_highest[axis] - margin - size[axis] + 0.5 * footprint[axis]);
        placed.fits = on_bed(first);
        if (!placed.fits && on_bed(centred))
        {
            first = centred;
            placed.fits = true;
        }
        placed.first = first;
        return placed;
    }

    // True when layout a is chosen over layout b: the shorter longer side, then the shorter shorter side, then more
    // columns. Two lengths within the tolerance are equal.
    static bool chosen_over(const Placed &a, const Placed &b)
    {
        const std::pair<double, double> sides[] = {{a.size.maxCoeff(), b.size.maxCoeff()},
                                                   {a.size.minCoeff(), b.size.minCoeff()}};
        for (const auto &[mine, theirs] : sides)
        {
            if (mine < theirs - LAYOUT_TOLERANCE_MM)
                return true;
            if (mine > theirs + LAYOUT_TOLERANCE_MM)
                return false;
        }
        return a.columns > b.columns;
    }

    // Writes the layout and refuses a test that does not fit the bed or the printer's height
    void fit()
    {
        CalibrationResolved &resolved = m_result.resolved;
        CalibrationLayout &layout = resolved.layout;
        const Vec3d &size = resolved.body_size;
        const double grown = objects_margin();
        const std::optional<Bead> skirt = skirt_line();

        // A bed with no outline leaves its box at the origin, and nothing fits on it
        const std::vector<Vec2d> *outline = bed_outline();
        if (outline != nullptr)
        {
            layout.bed_lowest = outline->front();
            layout.bed_highest = outline->front();
            for (const Vec2d &point : *outline)
            {
                layout.bed_lowest = layout.bed_lowest.cwiseMin(point);
                layout.bed_highest = layout.bed_highest.cwiseMax(point);
            }
        }

        Placed chosen;
        if (m_sweep.axis == CalibrationAxis::Copy)
        {
            // Two copies stand far enough apart that neither prints over the other, and the skirt goes once around
            // them all: around the grid's outline unturned, and around the objects' turned outlines at their places
            // turned. The grid is laid out on each object's footprint, turned with it. Of the column counts that fit,
            // the one chosen has the smallest grid; where none fits, the smallest grid is the one the cause names.
            layout.gap_mm = CAL_COPY_GAP_MM + 2. * grown;
            const size_t count = resolved.bands.size();
            const Room room = room_of(resolved);
            resolved.footprint = room.footprint;
            resolved.footprint_center = room.center;
            std::optional<Placed> best;
            for (size_t columns = 1; columns <= count; ++columns)
            {
                const CalibrationGrid grid = calibration_grid(room.footprint, count, int(columns), layout.gap_mm);
                const double around = resolved.rotation == 0.
                                          ? grid.outline_mm
                                          : calibration_length_around(room.hull, resolved.rotation, grid.places);
                const double margin = grown + skirt_margin(around + 8. * grown, skirt);
                Placed candidate = place(int(columns), grid.size, room.footprint, margin, count > 1, outline, layout);
                candidate.pitch = grid.pitch;
                if (!best || (candidate.fits && !best->fits) ||
                    (candidate.fits == best->fits && chosen_over(candidate, *best)))
                    best = candidate;
            }
            if (best)
                chosen = *best;
            if (!chosen.fits)
                DBG_COUNT_LOAD("CAL_GRID_NOT_ON_BED");
        }
        else if (sized_tower())
            chosen = fit_sized_tower(outline, layout, grown, skirt);
        else
        {
            // One object: the room its turned outline takes; its margin is what it prints outside its outline, and
            // the skirt around its own box with its ridges, which stand mark_out out on every side, at any angle
            const Room room = room_of(resolved);
            resolved.footprint = room.footprint;
            resolved.footprint_center = room.center;
            const Vec2d ridged(size.x() + 2. * resolved.mark_out, size.y() + 2. * resolved.mark_out);
            const double margin = grown + skirt_margin(2. * (ridged.x() + ridged.y()) + 8. * grown, skirt);
            chosen = place_one(room, margin, outline, layout);
        }
        layout.columns = chosen.columns;
        layout.pitch = chosen.pitch;
        layout.first = chosen.first;
        // The cause carries the room the objects need with their margin, and the angle where the test is turned
        if (!chosen.fits)
        {
            std::vector<std::string> args{calibration_number_token(chosen.size.x() + 2. * chosen.margin),
                                          calibration_number_token(chosen.size.y() + 2. * chosen.margin)};
            if (resolved.rotation != 0.)
                args.push_back(calibration_number_token(resolved.rotation));
            cause(CalibrationCode::body_does_not_fit_bed, std::move(args));
        }
        if (resolved.rotation != 0.)
        {
            DBG_COUNT_LOAD("CAL_TURNED");
            dbg_log(DBG_PERIMETERS, 0., "CALTURN", "rotation=%s footprint=%sx%s center=%s;%s larger_unturned=%d",
                    calibration_number_token(resolved.rotation).c_str(),
                    calibration_number_token(resolved.footprint.x()).c_str(),
                    calibration_number_token(resolved.footprint.y()).c_str(),
                    calibration_number_token(resolved.footprint_center.x()).c_str(),
                    calibration_number_token(resolved.footprint_center.y()).c_str(), resolved.larger_unturned ? 1 : 0);
        }

        if (const std::optional<double> maximum = scalar(m_presets, "max_print_height");
            maximum && size.z() > *maximum + EPSILON)
        {
            std::vector<std::string> args{calibration_number_token(size.z()), calibration_number_token(*maximum)};
            // The field whose value lowers the tower, where lowering it can
            if (const std::optional<std::string> field = shorter_by())
                args.push_back(*field);
            cause(CalibrationCode::body_taller_than_printer, std::move(args));
        }
    }

    // ---- the retraction a test holds

    // A test that sets a retraction by band holds the rest of it, and the swept value wherever no band's is in force,
    // at the user's own retraction as far as the profile knows it (calibration_retraction). A value the firmware gives
    // is written for the print at the filament's override, and a setting's default at the printer's key, both at the
    // test's tool, so that the print has it whatever the profile holds; a value that is the filament's or the
    // printer's own is in force already. A speed test with no length to hold is refused; otherwise the speed its
    // retraction reaches and the bands an extended wipe makes alike are worked out for its warnings.
    void held_retraction()
    {
        const CalibrationStateRow *state = state_row();
        if (state == nullptr)
            return;
        const CalibrationRetraction held = calibration_retraction(m_presets, m_committed.extruder);
        m_result.resolved.retraction = held;
        held_telemetry(held);
        write_held(held.length, "retract_length");
        write_held(held.speed, "retract_speed");
        write_held(held.deretract_speed, "deretract_speed");
        write_held(held.restart_extra, "retract_restart_extra");
        // The lift is written only where the firmware's Z was added to the profile's own, which is in force already
        if (lift_added(held))
            write_held(held.lift, ramping_lift() ? "travel_max_lift" : "retract_lift");
        custom_firmware_words();
        if (state->id != CalibrationStateId::RetractionSpeed)
            return;
        if (!(held.length.value > 0.))
        {
            DBG_COUNT_LOAD("CAL_RETRACT_LENGTH_NOT_SET");
            // The field the 0 was read from: the filament's override, or the printer's setting where that is in force
            const char *key = held.length.source == CalibrationRetractionSource::Filament ? "filament_retract_length"
                                                                                          : "retract_length";
            cause(CalibrationCode::retraction_length_not_set,
                  {calibration_number_token(double(m_committed.extruder) + 1.), key});
            return;
        }
        retraction_reach(held.length.value);
        held_by_wipe(held.length.value);
    }

    // A retraction setting at the test's tool as the print has it: the filament's override where it is not nil, else
    // the printer's own
    std::optional<double> retraction_setting(const std::string &key) const
    {
        const std::string own = "filament_" + key;
        if (m_presets.option(own) != nullptr)
            if (const std::optional<double> value = listed(m_presets, own, tool()))
                return value;
        return listed(m_presets, key, tool());
    }

    bool ramping_lift() const { return retraction_setting("travel_ramping_lift").value_or(0.) != 0.; }

    // The lift the profile has in force at the test's tool: Maximum ramping lift where Use ramping lift is on, else
    // Lift height
    double profile_lift() const
    {
        return retraction_setting(ramping_lift() ? "travel_max_lift" : "retract_lift").value_or(0.);
    }

    // True where the held lift is the profile's with the firmware's Z added
    bool lift_added(const CalibrationRetraction &held) const
    {
        return held.lift.source == CalibrationRetractionSource::Firmware &&
               held.lift.value - profile_lift() > HELD_VALUE_DIFFERS;
    }

    // The key a held value is written at: the filament's override for the firmware's value, so that no override the
    // filament has can take its place; the printer's own for a setting's default
    static std::string held_key(const CalibrationHeldValue &held, const char *printer_key)
    {
        return held.source == CalibrationRetractionSource::Firmware ? std::string("filament_") + printer_key
                                                                    : std::string(printer_key);
    }

    // A held value written for the print, where the profile does not have it in force already
    void write_held(const CalibrationHeldValue &held, const char *printer_key)
    {
        if (held.source != CalibrationRetractionSource::Firmware && held.source != CalibrationRetractionSource::Default)
            return;
        const std::string key = held_key(held, printer_key);
        const CalibrationPrintKey *row = print_row(key);
        m_result.resolved.print_overrides.push_back(
            {key, row != nullptr && row->at_tool ? m_committed.extruder : -1, held.value});
    }

    // The number a held speed was read as before it was rounded to a whole mm/s; none where it cannot be read again
    std::optional<double> unrounded_speed(const CalibrationHeldValue &held, const char *printer_key, char letter) const
    {
        switch (held.source)
        {
        case CalibrationRetractionSource::Firmware:
        {
            if (held.miss == CalibrationFirmwareMiss::LetterDefault)
                return 0.;
            // M207 (Retract) gives a speed in mm/min
            const LimitField m207 = limit_field(m_presets, "machine_rrf_m207", "M207");
            const std::optional<double> &number = letter == 'F' ? m207.f : m207.t;
            return number ? std::optional<double>(*number / 60.) : std::nullopt;
        }
        case CalibrationRetractionSource::Filament:
            return listed(m_presets, std::string("filament_") + printer_key, tool());
        case CalibrationRetractionSource::Printer:
            return listed(m_presets, printer_key, tool());
        case CalibrationRetractionSource::Default:
            return setting_default(printer_key);
        }
        return std::nullopt;
    }

    // The counters of the held values and their five [CALRETRACT] lines, once a resolve
    void held_telemetry(const CalibrationRetraction &held) const
    {
        struct Named
        {
            const char *name;
            const CalibrationHeldValue &value;
            const char *printer_key; // the greyed field under firmware retraction; null for the lift, never greyed
        };
        const Named values[] = {{"length", held.length, "retract_length"},
                                {"speed", held.speed, "retract_speed"},
                                {"deretract_speed", held.deretract_speed, "deretract_speed"},
                                {"restart_extra", held.restart_extra, "retract_restart_extra"},
                                {"lift", held.lift, nullptr}};
        for (const Named &named : values)
        {
            const CalibrationHeldValue &value = named.value;
            switch (value.source)
            {
            case CalibrationRetractionSource::Firmware:
                DBG_COUNT_LOAD("CAL_RETRACT_FROM_FIRMWARE");
                break;
            case CalibrationRetractionSource::Filament:
                DBG_COUNT_LOAD("CAL_RETRACT_FROM_FILAMENT");
                break;
            case CalibrationRetractionSource::Printer:
                DBG_COUNT_LOAD("CAL_RETRACT_FROM_PRINTER");
                break;
            case CalibrationRetractionSource::Default:
                DBG_COUNT_LOAD("CAL_RETRACT_FROM_DEFAULT");
                break;
            }
            if (held.firmware_retraction && value.source != CalibrationRetractionSource::Firmware)
                DBG_COUNT_LOAD("CAL_RETRACT_FIRMWARE_MISSED");
            if (value.filament_differs)
                DBG_COUNT_LOAD("CAL_RETRACT_PLACES_DIFFER");
            // A greyed field that holds another number than the default the test uses in its place
            if (held.firmware_retraction && value.source == CalibrationRetractionSource::Default &&
                named.printer_key != nullptr)
                if (const std::optional<double> greyed = listed(m_presets, named.printer_key, tool());
                    greyed && std::abs(*greyed - setting_default(named.printer_key)) > HELD_VALUE_DIFFERS)
                    DBG_COUNT_LOAD("CAL_RETRACT_GREYED_NOT_READ");
            const std::string filament = value.filament_differs
                                             ? " filament=" + calibration_number_token(*value.filament_differs)
                                             : std::string();
            dbg_log(DBG_PERIMETERS, 0., "CALRETRACT", "value=%s v=%s from=%s why=%s%s", named.name,
                    calibration_number_token(value.value).c_str(), retraction_source_word(value.source),
                    firmware_miss_word(value.miss), filament.c_str());
        }
        // A held speed the rounding to a whole mm/s moved
        const auto moved = [this](const CalibrationHeldValue &value, const char *key, char letter)
        {
            const std::optional<double> read = unrounded_speed(value, key, letter);
            return read && std::abs(*read - value.value) > HELD_VALUE_DIFFERS;
        };
        if (moved(held.speed, "retract_speed", 'F'))
            DBG_COUNT_LOAD("CAL_RETRACT_SPEED_ROUNDED");
        if (moved(held.deretract_speed, "deretract_speed", 'T'))
            DBG_COUNT_LOAD("CAL_RETRACT_SPEED_ROUNDED");
        if (!held.firmware_retraction)
            return;
        DBG_COUNT_LOAD("CAL_FIRMWARE_RETRACTION_BYPASSED");
        // The firmware's own lift has no limits by height, where the slicer's has Only lift Z above and below
        if (lift_added(held) && (retraction_setting("retract_lift_above").value_or(0.) > 0. ||
                                 retraction_setting("retract_lift_below").value_or(0.) > 0.))
            DBG_COUNT_LOAD("CAL_RETRACT_LIFT_LIMITED");
        // A filament's override can switch Wipe while retracting on, which the user's prints wipe as a travel under
        // firmware retraction and the test wipes while it retracts
        if (retraction_setting("wipe").value_or(0.) != 0.)
            DBG_COUNT_LOAD("CAL_RETRACT_WIPE_UNDER_FIRMWARE");
    }

    // The firmware's retraction commands in the user's own G-code, which the test's print runs as written: each custom
    // G-code field of the test's printer and filament that has one as a word, comments left out, gets a line that
    // names the first it has, and the counter rises once a resolve that has any
    void custom_firmware_words() const
    {
        static const char *const printer_fields[] = {"start_gcode",          "end_gcode",
                                                     "before_layer_gcode",   "layer_gcode",
                                                     "toolchange_gcode",     "between_objects_gcode",
                                                     "color_change_gcode",   "pause_print_gcode",
                                                     "template_custom_gcode"};
        static const char *const filament_fields[] = {"start_filament_gcode", "end_filament_gcode"};
        bool found = false;
        const auto search = [&found](const char *key, std::string_view text)
        {
            if (const std::optional<std::string> word = firmware_retraction_word(text))
            {
                found = true;
                dbg_log(DBG_PERIMETERS, 0., "CALRETRACT", "custom=%s word=%s", key, word->c_str());
            }
        };
        for (const char *key : printer_fields)
            if (const auto *field = m_presets.option<ConfigOptionString>(key); field != nullptr)
                search(key, field->value);
        for (const char *key : filament_fields)
            if (const auto *field = m_presets.option<ConfigOptionStrings>(key);
                field != nullptr && !field->values.empty())
                search(key, field->get_at(tool()));
        if (found)
            DBG_COUNT_LOAD("CAL_RETRACT_CUSTOM_FIRMWARE_WORD");
    }

    // A speed test's reach: the speed a retraction of the held length reaches from rest to rest at the acceleration the
    // firmware holds the extruder to, and the first band set faster. It is worked out only where the whole retraction
    // is one move of the extruder alone; part of it made during a wipe moves with the head, which this does not model.
    // The [CALRETRACT] line says the reach, or why there is none.
    void retraction_reach(double length)
    {
        CalibrationResolved &resolved = m_result.resolved;
        const auto unknown = [](const char *why)
        {
            DBG_COUNT_LOAD("CAL_RETRACT_REACH_UNKNOWN");
            dbg_log(DBG_PERIMETERS, 0., "CALRETRACT", "reach=unknown why=%s", why);
        };
        if (retraction_setting("wipe").value_or(0.) != 0. &&
            retraction_setting("retract_before_wipe").value_or(0.) < 100.)
            return unknown("wipe");
        const std::optional<CalibrationExtruderAcceleration> acceleration = calibration_extruder_acceleration(
            m_presets);
        if (!acceleration)
        {
            // Klipper's extruder acceleration is printer.cfg's own, which no field of the profile gives
            const std::optional<double> flavor = scalar(m_presets, "gcode_flavor");
            const bool klipper = flavor &&
                                 machine_limits_family(GCodeFlavor(int(*flavor))) == MachineLimitsFamily::Klipper;
            return unknown(klipper ? "klipper" : "no_limits");
        }
        const double reach = std::sqrt(acceleration->value * length);
        int band = 0;
        for (size_t k = 0; k < resolved.bands.size() && band == 0; ++k)
            if (resolved.bands[k].value > reach + CAL_BAND_ABOVE_SPEED_MM_S)
                band = int(k) + 1;
        resolved.retraction_speed_reach = reach;
        resolved.first_band_above_retraction_reach = band;
        if (band > 0)
            DBG_COUNT_LOAD("CAL_RETRACT_SPEED_NOT_REACHED");
        dbg_log(DBG_PERIMETERS, 0., "CALRETRACT", "reach=%s acceleration=%s key=%s length=%s first_band_above=%d",
                calibration_number_token(std::round(reach * 100.) / 100.).c_str(),
                calibration_number_token(acceleration->value).c_str(), acceleration->key.c_str(),
                calibration_number_token(length).c_str(), band);
    }

    // The bands an extended wipe makes alike in a speed test. With Wipe while retracting, Extend wipe and a Wipe length
    // in force, the wipe is one straight move of the Wipe length that carries the smaller of what is left of the
    // retraction and what the band's speed takes back over that move. Once a band is fast enough to take all that is
    // left, every faster band retracts alike there, spreading it over the whole Wipe length at one rate. The
    // [CALRETRACT] line says that rate and the first band held to it.
    void held_by_wipe(double length)
    {
        if (retraction_setting("wipe").value_or(0.) == 0. || retraction_setting("wipe_extend").value_or(0.) == 0.)
            return;
        const double wipe_length = retraction_setting("wipe_length").value_or(0.);
        if (!(wipe_length > 0.))
            return;
        CalibrationResolved &resolved = m_result.resolved;
        const double before = std::clamp(retraction_setting("retract_before_wipe").value_or(0.), 0., 100.);
        const double left = length * (1. - before / 100.);
        const double rate = left * WIPE_TRAVEL_SHARE * scalar(m_presets, "travel_speed").value_or(0.) / wipe_length;
        int band = 0;
        if (rate > 0.)
            for (size_t k = 0; k < resolved.bands.size() && band == 0; ++k)
                if (resolved.bands[k].value >= rate / WIPE_RETRACTION_SHARE - CAL_BAND_ABOVE_SPEED_MM_S)
                    band = int(k) + 1;
        resolved.wipe_length = wipe_length;
        resolved.wipe_retraction_left = left;
        resolved.wipe_retraction_rate = rate;
        resolved.first_band_held_by_wipe = band;
        if (band > 0)
            DBG_COUNT_LOAD("CAL_RETRACT_SPEED_HELD_BY_WIPE");
        dbg_log(DBG_PERIMETERS, 0., "CALRETRACT", "wipe_rate=%s wipe_length=%s left=%s first_band_held=%d",
                calibration_number_token(std::round(rate * 100.) / 100.).c_str(),
                calibration_number_token(wipe_length).c_str(), calibration_number_token(left).c_str(), band);
    }

    // ---- the seam spots

    // The outer loops of the body's outline at the middle of its height, at the size its file gives it, each a ring in
    // mm from the middle of the body's box: a box's rectangle, or the cut of a fixed mesh or a column; none where the
    // outline is not read here (a stack)
    std::optional<std::vector<std::vector<Vec2d>>> outline_loops() const
    {
        const CalibrationBody &body = m_recipe.body;
        std::vector<std::vector<Vec2d>> loops;
        if (body.kind == CalibrationBodyKind::Tower && body.shape == CalibrationTowerShape::Box)
        {
            const Vec2d half(0.5 * body.size_mm.x(), 0.5 * body.size_mm.y());
            loops.push_back(
                {Vec2d(-half.x(), -half.y()), Vec2d(half.x(), -half.y()), half, Vec2d(-half.x(), half.y())});
            return loops;
        }
        const bool column = body.kind == CalibrationBodyKind::Tower && body.shape == CalibrationTowerShape::Column;
        if (fixed_mesh() == nullptr && !column)
            return std::nullopt;
        const std::vector<ExPolygons> outlines = calibration_body_outlines(m_recipe, {0.5});
        if (!outlines.empty())
            for (const ExPolygon &island : outlines.front())
            {
                std::vector<Vec2d> ring;
                for (const Point &point : island.contour.points)
                    ring.emplace_back(unscaled(point.x()), unscaled(point.y()));
                loops.push_back(std::move(ring));
            }
        return loops;
    }

    // Where the body has more than one seam spot, or the test sets a retraction by band, each spot's loop is found on
    // the outline before anything else is worked out. Two spots nearest one loop, or more spots than loops, are
    // recipe_malformed and nothing is built, since each seam line belongs to one loop of its own. Each spot's loop is
    // kept for its wipe_stretch.
    bool spots_on_loops()
    {
        const std::vector<Vec2d> &spots = m_recipe.body.seams;
        if (spots.empty() || (spots.size() < 2 && !sets_retraction()))
            return true;
        const std::optional<std::vector<std::vector<Vec2d>>> loops = outline_loops();
        if (!loops)
            return true;
        std::vector<size_t> taken;
        for (const Vec2d &spot : spots)
        {
            size_t nearest = loops->size();
            double distance = std::numeric_limits<double>::infinity();
            for (size_t i = 0; i < loops->size(); ++i)
                if (const double to = distance_to_ring((*loops)[i], spot); to < distance)
                {
                    distance = to;
                    nearest = i;
                }
            if (nearest == loops->size() || std::find(taken.begin(), taken.end(), nearest) != taken.end())
            {
                DBG_COUNT_LOAD("CAL_SEAM_SPOTS_REFUSED");
                return cause(CalibrationCode::recipe_malformed, {"structure", "body.seam"});
            }
            taken.push_back(nearest);
        }
        for (const size_t loop : taken)
            m_spot_loops.push_back((*loops)[loop]);
        return true;
    }

    // The body's seam spots at the size built: each of its file's spots times the box built over the box its file gives
    // it, in X and in Y, which for a sized body that is not a box is its scale. A test that sets a retraction by band
    // also gets wipe_stretch: the shorter straight stretch of the outline that leaves a spot's point, the least over
    // the spots, at the size built, which holds its wipe to the body's side.
    void seam_spots(const Vec2d &file_box)
    {
        const std::vector<Vec2d> &spots = m_recipe.body.seams;
        if (spots.empty())
            return;
        const Vec3d &built = m_result.resolved.body_size;
        Vec2d scale(1., 1.);
        for (const Vec2d &spot : spots)
        {
            Vec2d at = spot;
            for (int axis = 0; axis < 2; ++axis)
                if (file_box[axis] > 0.)
                {
                    at[axis] = spot[axis] * built[axis] / file_box[axis];
                    scale[axis] = built[axis] / file_box[axis];
                }
            m_result.resolved.seam_spots.push_back(at);
        }
        if (!sets_retraction() || m_spot_loops.size() != spots.size())
            return;
        double stretch = std::numeric_limits<double>::infinity();
        for (size_t k = 0; k < spots.size(); ++k)
            stretch = std::min(stretch, shorter_stretch(m_spot_loops[k], spots[k], scale));
        m_result.resolved.wipe_stretch = stretch;
    }

    // The parameter the sweep's band_height is, where band_height is that one parameter's name and nothing else and a
    // band would have fewer layers with the parameter at its lowest bound than it has now, so that a lower value makes
    // the test shorter; none otherwise
    std::optional<std::string> shorter_by() const
    {
        if (!m_sweep.band_height || !m_sweep.band_height->is_expression())
            return std::nullopt;
        const std::string &text = m_sweep.band_height->text;
        const size_t first = text.find_first_not_of(" \t");
        const size_t last = text.find_last_not_of(" \t");
        if (first == std::string::npos)
            return std::nullopt;
        const std::string name = text.substr(first, last - first + 1);
        for (const CalibrationParam &param : m_recipe.params)
        {
            if (param.id != name)
                continue;
            // The lowest bound the resolver holds the parameter to, and never under a band's least height
            double lowest = -std::numeric_limits<double>::infinity();
            double highest = std::numeric_limits<double>::infinity();
            if (param.min)
                if (const std::optional<double> written = number(*param.min))
                    lowest = *written;
            narrow_to_setting(param.bind, lowest, highest);
            // A flow test's bands each have their own count: the band with the most layers, at its own layer height
            int most = m_band_layers;
            double layer_height = scalar(m_presets, "layer_height").value_or(0.);
            for (const CalibrationBand &band : m_result.resolved.bands)
                if (m_result.resolved.flow_test && band.layers > most)
                {
                    most = band.layers;
                    layer_height = band.layer_height;
                }
            const std::optional<int> fewest = calibration_band_layers(std::max(lowest, CAL_BAND_MM_LEAST), layer_height,
                                                                      m_recipe.marks);
            if (!fewest || !(*fewest < most))
                return std::nullopt;
            return param.id;
        }
        return std::nullopt;
    }

    // What one pass of a sized body's fit gives: the size it builds, where it places the body and the room it takes
    struct SizedFit
    {
        Vec2d side = Vec2d::Zero(); // mm: a box tower's two sides; a body's longer side in X
        Placed placed;
        Room room;
    };

    // A sized tower is built at the size wanted where the bed holds it with its ridges, which stand mark_out out on
    // every side. Otherwise both sides are lowered 1 mm at a time until the bed holds them, never under the least size,
    // CAL_TOWER_LEAST_MM or the recipe's size where that is smaller; the steps that leave a side larger than the bed
    // holds at any place are taken at once. Only when the least size does not fit either is the tower built at it, and
    // the caller refuses it. Where Rotation is not 0 and the bed keeps the tower smaller, the fit runs again unturned,
    // and larger_unturned says whether the bed would hold it larger there. Writes the size built, its footprint, why,
    // and on a speed sweep the speeds its walls hold and reach at that size (band_reach), then the counters, the
    // [CALSIZE] line and the [CALACCEL] line, once a resolve: the unturned pass writes and counts nothing.
    Placed fit_sized_tower(const std::vector<Vec2d> *outline, const CalibrationLayout &bed, double grown,
                           const std::optional<Bead> &skirt)
    {
        if (!box_tower())
            return fit_sized_body(outline, bed, grown, skirt);
        CalibrationResolved &resolved = m_result.resolved;
        const SizedFit pass = tower_sides(resolved.rotation, outline, bed, grown, skirt);
        const Vec2d side = pass.side;
        const Placed placed = pass.placed;
        const bool held_by_bed = side.x() < resolved.size_wanted.x() || side.y() < resolved.size_wanted.y();
        if (held_by_bed && resolved.rotation != 0.)
        {
            const SizedFit unturned = tower_sides(0., outline, bed, grown, skirt);
            resolved.larger_unturned = unturned.side.x() > side.x() || unturned.side.y() > side.y();
        }
        resolved.body_size.x() = side.x();
        resolved.body_size.y() = side.y();
        resolved.footprint = pass.room.footprint;
        resolved.footprint_center = pass.room.center;
        if (held_by_bed)
            resolved.size_why = CalibrationSizeWhy::Bed;

        switch (resolved.size_why)
        {
        case CalibrationSizeWhy::Reach:
            DBG_COUNT_LOAD("CAL_TOWER_SIZED");
            break;
        case CalibrationSizeWhy::Bed:
            DBG_COUNT_LOAD("CAL_TOWER_HELD_BY_BED");
            break;
        case CalibrationSizeWhy::Unknown:
            DBG_COUNT_LOAD("CAL_TOWER_SIZE_UNKNOWN");
            break;
        case CalibrationSizeWhy::Recipe:
            break;
        }
        if (!placed.fits)
            DBG_COUNT_LOAD("CAL_TOWER_BELOW_LEAST");
        if (side.x() < resolved.size_needed.x() || side.y() < resolved.size_needed.y())
            DBG_COUNT_LOAD("CAL_TOWER_SMALLER_THAN_IDEAL");
        // A box has no outline read: its runs are its four sides as built, two of X and two of Y, each as much shorter
        // than its side as its walls lose at the two corners
        const std::vector<CalibrationWallRun> runs = {{side.x(), m_sized.allowance},
                                                      {side.x(), m_sized.allowance},
                                                      {side.y(), m_sized.allowance},
                                                      {side.y(), m_sized.allowance}};
        band_reach(runs, 1.);
        sized_telemetry(side);
        return placed;
    }

    // The sides a sized box tower is built at turned by degrees, from the size wanted, and where it stands. Writes
    // nothing, so that the fit can run unturned as well.
    SizedFit tower_sides(double degrees, const std::vector<Vec2d> *outline, const CalibrationLayout &bed, double grown,
                         const std::optional<Bead> &skirt) const
    {
        const CalibrationResolved &resolved = m_result.resolved;
        const double out = resolved.mark_out;
        // The tower at each size tried, turned by degrees
        CalibrationResolved at = resolved;
        at.rotation = degrees;
        SizedFit pass;
        const auto placed_at = [&](const Vec2d &side)
        {
            at.body_size.x() = side.x();
            at.body_size.y() = side.y();
            pass.room = room_of(at);
            // The skirt goes around the tower's own box with its ridges, whatever the angle
            const Vec2d ridged(side.x() + 2. * out, side.y() + 2. * out);
            const double margin = grown + skirt_margin(2. * (ridged.x() + ridged.y()) + 8. * grown, skirt);
            return place_one(pass.room, margin, outline, bed);
        };
        const Vec2d least(std::min(CAL_TOWER_LEAST_MM, m_recipe.body.size_mm.x()),
                          std::min(CAL_TOWER_LEAST_MM, m_recipe.body.size_mm.y()));
        Vec2d side(resolved.body_size.x(), resolved.body_size.y());
        // A side whose box with its ridges is larger than the bed's box cannot fit, so the loop's steps are taken at once
        // while the side that stands furthest above what the bed's box holds is more than 1 mm above it: both sides are
        // lowered by the same whole number of millimetres. Under 2^52 that one subtraction is exact, as each step is,
        // and the size built is the loop's. From 2^52 up every side is a whole number, and from 2^53 a step of 1 mm
        // leaves it as it is, so such a side, or an infinite one, is put where the steps would bring it in exact
        // arithmetic, and the other side keeps its distance from it. A NaN side is never above what the bed holds;
        // where the other side is lowered it becomes its least, since std::max(least, NaN) is least, as on the loop's
        // first step. Turned, a side with its ridges longer than the diagonal of the bed's box fits at no angle, so the
        // diagonal holds both sides in place of the box's: the steps left to the loop stay few whatever the two sides,
        // and the size built is still the loop's.
        const Vec2d bed_box = bed.bed_highest - bed.bed_lowest;
        const double diagonal = std::hypot(bed_box.x(), bed_box.y()) - 2. * out;
        const Vec2d held = degrees == 0. ? Vec2d(bed_box.x() - 2. * out, bed_box.y() - 2. * out)
                                         : Vec2d(diagonal, diagonal);
        int furthest = -1;
        for (int axis = 0; axis < 2; ++axis)
            if (side[axis] > held[axis] + 1. &&
                (furthest < 0 || side[axis] - held[axis] > side[furthest] - held[furthest]))
                furthest = axis;
        if (furthest >= 0)
        {
            const double from = side[furthest];
            if (from < 1. / std::numeric_limits<double>::epsilon())
            {
                const double steps = std::floor(from - held[furthest] - 1.);
                side = Vec2d(std::max(least.x(), side.x() - steps), std::max(least.y(), side.y() - steps));
            }
            else
            {
                const double landed = std::ceil(held[furthest]) + 1.;
                for (int axis = 0; axis < 2; ++axis)
                    side[axis] = std::max(least[axis], side[axis] == from ? landed : landed + (side[axis] - from));
            }
        }
        pass.placed = placed_at(side);
        while (!pass.placed.fits && (side.x() > least.x() || side.y() > least.y()))
        {
            side = Vec2d(std::max(least.x(), side.x() - 1.), std::max(least.y(), side.y() - 1.));
            pass.placed = placed_at(side);
        }
        pass.side = side;
        return pass;
    }

    // On a sized test swept by wall speed or a flow test, once the size is built: the speeds its walls hold over a third
    // of their length and touch on the longest of them, by their runs at that scale and the acceleration the test is
    // sized with alone, and the first band above each and, where a limit holds the walls under their feed, above the
    // printer's maximum speed. The three bands are compared only where no band's value is under the band's below it,
    // since each warning says that every band from the one it names up is set faster; otherwise they stay 0 and
    // CAL_TOWER_BANDS_NOT_COMPARED counts it. A flow test's bands are compared with the printer's maximum after the fit,
    // in any order (flow_maximum). Every other test keeps the five at 0.
    void band_reach(const std::vector<CalibrationWallRun> &runs, double scale)
    {
        CalibrationResolved &resolved = m_result.resolved;
        if (!(resolved.speed_sweep || resolved.flow_test) || !(resolved.sizing_acceleration > 0.))
            return;
        const double a = resolved.sizing_acceleration;
        const double bare = calibration_bare_face_factor(m_presets);
        resolved.wall_speed_held = calibration_held_speed(runs, scale, a, bare);
        resolved.wall_speed_reach = calibration_reach_speed(runs, scale, a, bare);
        const std::vector<CalibrationBand> &bands = resolved.bands;
        const bool falls = std::adjacent_find(bands.begin(), bands.end(),
                                              [](const CalibrationBand &below, const CalibrationBand &above)
                                              { return above.value < below.value; }) != bands.end();
        if (falls)
        {
            DBG_COUNT_LOAD("CAL_TOWER_BANDS_NOT_COMPARED");
            return;
        }
        const auto first_above = [&bands](double speed)
        {
            for (size_t k = 0; k < bands.size(); ++k)
                if (bands[k].value > speed + CAL_BAND_ABOVE_SPEED_MM_S)
                    return int(k) + 1;
            return 0;
        };
        // A flow test names the lowest band from which every band up is above the speed, else the lowest band above it,
        // and counts each comparison whose bands above are not those from the named band up
        const auto above_reach = [&](double speed)
        {
            bool out_of_order = false;
            const int band = calibration_band_above_reach(bands, speed, out_of_order);
            if (out_of_order)
                DBG_COUNT_LOAD("CAL_FLOW_BANDS_OUT_OF_ORDER");
            return band;
        };
        // A body with no run has no path to reach a speed on, and its size is not known (CAL_TOWER_SIZE_UNKNOWN), so no
        // band is said to be above its speeds
        if (resolved.wall_speed_reach > 0.)
        {
            resolved.first_band_above_held = resolved.flow_test ? above_reach(resolved.wall_speed_held)
                                                                : first_above(resolved.wall_speed_held);
            resolved.first_band_above_reach = resolved.flow_test ? above_reach(resolved.wall_speed_reach)
                                                                 : first_above(resolved.wall_speed_reach);
        }
        if (!resolved.flow_test && !resolved.wall_speed_limit.empty())
            resolved.first_band_above_limit = first_above(resolved.wall_speed);
    }

    // A flow test's [CALFLOW] lines, once a resolve after the fit: one for the test, then one for each band with where
    // its height range starts, band 1's on the first layer's top and every other's CAL_FLOW_RANGE_LEAD of the band
    // below's layer height under the band's start, as the builder writes the ranges
    void flow_lines() const
    {
        const CalibrationResolved &resolved = m_result.resolved;
        if (!resolved.flow_test || resolved.bands.empty())
            return;
        const std::vector<CalibrationBand> &bands = resolved.bands;
        const std::optional<CalibrationFlowBounds> bounds = flow_bounds();
        if (!bounds || m_flow_beads.size() != bands.size())
        {
            DBG_COUNT_LOAD("CAL_RESOLVER_GUARD");
            return;
        }
        const auto token = [](double value)
        {
            return calibration_number_token(value);
        };
        double fastest = 0.;
        for (const CalibrationBand &band : bands)
            fastest = std::max(fastest, band.speed);
        const double smallest = calibration_flow_area(bounds->smallest_width, bounds->smallest_height);
        const double largest = calibration_flow_area(bounds->largest_width, bounds->largest_height);
        dbg_log(DBG_PERIMETERS, 0., "CALFLOW",
                "first=%s step=%s bands=%zu base_speed=%s smallest=%sx%s largest=%sx%s grows=%s..%s fastest=%s held=%s "
                "touched=%s",
                token(bands.front().value).c_str(),
                token(bands.size() > 1 ? bands[1].value - bands[0].value : 0.).c_str(), bands.size(),
                token(bounds->base_speed).c_str(), token(bounds->smallest_width).c_str(),
                token(bounds->smallest_height).c_str(), token(bounds->largest_width).c_str(),
                token(bounds->largest_height).c_str(), token(bounds->base_speed * smallest).c_str(),
                token(bounds->base_speed * largest).c_str(), token(fastest).c_str(),
                token(resolved.wall_speed_held).c_str(), token(resolved.wall_speed_reach).c_str());
        for (size_t k = 0; k < bands.size(); ++k)
        {
            const CalibrationBand &band = bands[k];
            const CalibrationFlowPart part = m_flow_beads[k].part;
            const char *how = part == CalibrationFlowPart::Base   ? "base"
                              : part == CalibrationFlowPart::Fast ? "fast"
                                                                  : "grow";
            const double from = k == 0 ? band.lower_mm
                                       : band.lower_mm - CAL_FLOW_RANGE_LEAD * bands[k - 1].layer_height;
            dbg_log(DBG_PERIMETERS, 0., "CALFLOW",
                    "band=%zu flow=%s how=%s width=%s height=%s speed=%s layers=%d from=%s", k + 1,
                    token(band.value).c_str(), how, token(band.width).c_str(), token(band.layer_height).c_str(),
                    token(band.speed).c_str(), band.layers, token(from).c_str());
        }
    }

    // A flow test is compared with the printer's maximum speed whether or not it is sized: its walls' feed is its
    // fastest band's speed, and every band is compared by its own speed, in any order. A sized test has already held
    // its feed to the maximum as it was sized.
    void flow_maximum()
    {
        CalibrationResolved &resolved = m_result.resolved;
        if (!resolved.flow_test || resolved.bands.empty())
            return;
        if (resolved.wall_speed_limit.empty())
        {
            const std::optional<double> feed = wall_feed();
            const CalibrationMachineLimits limits = calibration_machine_limits(m_presets, CalibrationAxes::XY);
            if (feed && limits.speed > 0. && limits.speed < *feed)
            {
                resolved.wall_feed = *feed;
                resolved.wall_speed = limits.speed;
                resolved.wall_speed_limit = limits.speed_key;
            }
        }
        if (!resolved.wall_speed_limit.empty())
            resolved.first_band_above_limit = calibration_lowest_band_above(resolved.bands, resolved.wall_speed);
        flow_above_maximum();
    }

    // A flow test with a band above the printer's maximum speed is refused: the firmware would print that band slower,
    // and the run would show a flow that never printed. The cause names the lowest such band, its speed, the limit, and
    // the highest flow the test prints at that speed: the largest bead's where that band prints the largest bead, else
    // the smallest bead's at the lower of the limit and the base speed, up to which every flow prints within it. The
    // body is built.
    void flow_above_maximum()
    {
        const CalibrationResolved &resolved = m_result.resolved;
        const int band = resolved.first_band_above_limit;
        if (!resolved.flow_test || band <= 0)
            return;
        // Every band has its bead and the nozzle its bounds by now; a guard for a resolve that has none
        const std::optional<CalibrationFlowBounds> bounds = flow_bounds();
        if (!bounds || size_t(band) > m_flow_beads.size() || size_t(band) > resolved.bands.size())
        {
            DBG_COUNT_LOAD("CAL_RESOLVER_GUARD");
            return;
        }
        const double limit = resolved.wall_speed;
        const double flow = m_flow_beads[size_t(band) - 1].part == CalibrationFlowPart::Fast
                                ? limit * calibration_flow_area(bounds->largest_width, bounds->largest_height)
                                : std::min(limit, bounds->base_speed) *
                                      calibration_flow_area(bounds->smallest_width, bounds->smallest_height);
        DBG_COUNT_LOAD("CAL_FLOW_SPEED_ABOVE_MAXIMUM");
        cause(CalibrationCode::speed_above_printer_maximum,
              {calibration_number_token(double(band)), calibration_number_token(resolved.bands[size_t(band) - 1].speed),
               resolved.wall_speed_limit, calibration_number_token(limit), calibration_number_token(flow)});
    }

    // What a sized test counts and writes once a resolve, after the pass that is built: where its acceleration comes
    // from, the one band warning it shows, its [CALSIZE] line and its [CALACCEL] line
    void sized_telemetry(const Vec2d &built) const
    {
        const CalibrationResolved &resolved = m_result.resolved;
        if (resolved.acceleration_from == CalibrationAccelerationFrom::limit)
            DBG_COUNT_LOAD("CAL_ACCELERATION_FROM_LIMIT");
        else if (resolved.acceleration_from == CalibrationAccelerationFrom::assumed)
            DBG_COUNT_LOAD("CAL_ACCELERATION_ASSUMED");
        // Counted by the function the warning is chosen by, so the counter and the warning shown never disagree
        switch (calibration_band_warning(resolved))
        {
        case CalibrationBandWarning::above_limit:
            DBG_COUNT_LOAD("CAL_TOWER_BANDS_ABOVE_LIMIT");
            break;
        case CalibrationBandWarning::not_reached:
            // A flow test's own warning takes the place of the speed tower's
            if (resolved.flow_test)
                DBG_COUNT_LOAD("CAL_FLOW_NOT_REACHED");
            else
                DBG_COUNT_LOAD("CAL_TOWER_BANDS_NOT_REACHED");
            break;
        case CalibrationBandWarning::held_briefly:
            DBG_COUNT_LOAD("CAL_TOWER_BANDS_BRIEF");
            break;
        case CalibrationBandWarning::none:
            break;
        }
        log_sized(built);
        dbg_log(DBG_PERIMETERS, 0., "CALACCEL", "from=%s a=%s key=%s",
                acceleration_from_word(resolved.acceleration_from),
                calibration_number_token(resolved.sizing_acceleration).c_str(),
                resolved.acceleration_limit.empty() ? "-" : resolved.acceleration_limit.c_str());
    }

    // The [CALSIZE] line of a sized tower or body built at those X and Y sizes
    void log_sized(const Vec2d &built) const
    {
        const CalibrationResolved &resolved = m_result.resolved;
        const auto token = [](double value)
        {
            return calibration_number_token(value);
        };
        const auto pair = [&token](const Vec2d &size)
        {
            return token(size.x()) + "x" + token(size.y());
        };
        const char *why = resolved.size_why == CalibrationSizeWhy::Recipe  ? "recipe"
                          : resolved.size_why == CalibrationSizeWhy::Reach ? "reach"
                          : resolved.size_why == CalibrationSizeWhy::Bed   ? "bed"
                                                                           : "unknown";
        // The key of the limit that holds the acceleration the test is sized with, as the [CALACCEL] line names it
        const std::string a_limit = resolved.acceleration_limit.empty() ? "none" : resolved.acceleration_limit;
        const std::string v_limit = resolved.wall_speed_limit.empty() ? "none" : resolved.wall_speed_limit;
        dbg_log(DBG_PERIMETERS, 0., "CALSIZE",
                "feed=%s v=%s a=%s factor=%s a_limit=%s v_limit=%s need=%s allowance=%s needed=%s wanted=%s built=%s "
                "why=%s held=%s first_above_held=%d reach=%s first_above=%d",
                token(m_sized.feed).c_str(), token(m_sized.v).c_str(), token(m_sized.a).c_str(),
                token(m_sized.factor).c_str(), a_limit.c_str(), v_limit.c_str(), token(m_sized.need).c_str(),
                token(m_sized.allowance).c_str(), pair(resolved.size_needed).c_str(),
                pair(resolved.size_wanted).c_str(), pair(built).c_str(), why, token(resolved.wall_speed_held).c_str(),
                resolved.first_band_above_held, token(resolved.wall_speed_reach).c_str(),
                resolved.first_band_above_reach);
    }

    // A sized body that is not a box is built at the size wanted where the bed holds its outline with its ridges, which
    // stand mark_out out on every side. Otherwise the longer side of its box is lowered 1 mm at a time, X and Y at one
    // scale, until the bed holds it, never under CAL_TOWER_LEAST_MM or the recipe's longer side where that is smaller.
    // Only when the least size does not fit either is the body built at it, and the caller refuses it. The skirt's
    // loops are counted around the hull of the outline the size was read from, at its scale: no loop around the body
    // is shorter. Where Rotation is not 0 and the bed keeps the body smaller, the fit runs again unturned, and
    // larger_unturned says whether the bed would hold it larger there. Writes the size built, its scale, its footprint,
    // why, and on a speed sweep the speeds its walls hold and reach at that scale (band_reach), then the counters, the
    // [CALSIZE] line, the [CALACCEL] line and the [CALREACH] line, once a resolve: the unturned pass writes and counts
    // nothing.
    Placed fit_sized_body(const std::vector<Vec2d> *outline, const CalibrationLayout &bed, double grown,
                          const std::optional<Bead> &skirt)
    {
        CalibrationResolved &resolved = m_result.resolved;
        const Vec2d &box = m_reach.box;
        const double longer = m_reach.longer;
        const auto scale_of = [longer](double side)
        {
            return longer > 0. ? side / longer : 1.;
        };
        const SizedFit pass = body_side(resolved.rotation, outline, bed, grown, skirt);
        const double side = pass.side.x();
        const Placed placed = pass.placed;
        const bool held_by_bed = side < m_reach.wanted_side;
        if (held_by_bed && resolved.rotation != 0.)
            resolved.larger_unturned = body_side(0., outline, bed, grown, skirt).side.x() > side;
        const double scale = scale_of(side);
        resolved.body_scale = scale;
        resolved.body_size.x() = box.x() * scale;
        resolved.body_size.y() = box.y() * scale;
        resolved.footprint = pass.room.footprint;
        resolved.footprint_center = pass.room.center;
        if (held_by_bed)
            resolved.size_why = CalibrationSizeWhy::Bed;

        switch (resolved.size_why)
        {
        case CalibrationSizeWhy::Reach:
            DBG_COUNT_LOAD("CAL_TOWER_SIZED");
            break;
        case CalibrationSizeWhy::Bed:
            DBG_COUNT_LOAD("CAL_TOWER_HELD_BY_BED");
            break;
        case CalibrationSizeWhy::Unknown:
            DBG_COUNT_LOAD("CAL_TOWER_SIZE_UNKNOWN");
            break;
        case CalibrationSizeWhy::Recipe:
            break;
        }
        if (!placed.fits)
            DBG_COUNT_LOAD("CAL_TOWER_BELOW_LEAST");
        if (side < m_reach.needed_side)
            DBG_COUNT_LOAD("CAL_TOWER_SMALLER_THAN_IDEAL");
        // The runs were read at the file's size, so they are taken at the scale built
        band_reach(m_reach.runs, scale);
        sized_telemetry(Vec2d(resolved.body_size.x(), resolved.body_size.y()));

        const auto token = [](double value)
        {
            return calibration_number_token(value);
        };
        // The share of the walls' length at the wall speed at the scale built; 0 where the speed is not known
        const double share = m_sized.v > 0. && m_sized.a > 0.
                                 ? calibration_speed_share(m_reach.runs, scale, m_sized.v, m_sized.a, m_reach.bare)
                                 : 0.;
        dbg_log(DBG_PERIMETERS, 0., "CALREACH", "runs=%zu outline=%s share=%s scale=%s;%s;%s ms=%lld",
                m_reach.runs.size(), token(m_reach.outline).c_str(), token(share).c_str(),
                token(scale_of(m_reach.needed_side)).c_str(), token(scale_of(m_reach.wanted_side)).c_str(),
                token(scale).c_str(), m_reach.ms);
        return placed;
    }

    // The longer side a sized body that is not a box is built at turned by degrees, from the size wanted, and where it
    // stands; side's X holds it. Writes nothing, so that the fit can run unturned as well.
    SizedFit body_side(double degrees, const std::vector<Vec2d> *outline, const CalibrationLayout &bed, double grown,
                       const std::optional<Bead> &skirt) const
    {
        const CalibrationResolved &resolved = m_result.resolved;
        const double out = resolved.mark_out;
        const Vec2d &box = m_reach.box;
        const double longer = m_reach.longer;
        const auto scale_of = [longer](double side)
        {
            return longer > 0. ? side / longer : 1.;
        };
        // The body at each size tried, turned by degrees
        CalibrationResolved at = resolved;
        at.rotation = degrees;
        const auto scaled_to = [&](double scale)
        {
            at.body_scale = scale;
            at.body_size.x() = box.x() * scale;
            at.body_size.y() = box.y() * scale;
        };
        // The body grows at one scale in X and Y about its origin, so its outline at the file's size is worked out once
        // and scaled at each size tried
        scaled_to(1.);
        const std::vector<Vec2d> file_hull = calibration_body_hull(m_recipe, at);
        SizedFit pass;
        const auto placed_at = [&](double side)
        {
            const double scale = scale_of(side);
            scaled_to(scale);
            std::vector<Vec2d> hull = file_hull;
            for (Vec2d &point : hull)
                point *= scale;
            pass.room = room_around(std::move(hull), at);
            const double margin = grown + skirt_margin(m_reach.hull * scale, skirt);
            return place_one(pass.room, margin, outline, bed);
        };
        const double least = std::min(CAL_TOWER_LEAST_MM, longer);
        double side = m_reach.wanted_side;
        // A side whose box with its ridges is larger than the bed's box cannot fit, so the sides above the largest one
        // the bed's box holds are passed over by whole millimetres at once, and a body asked to be far larger than the
        // bed is not lowered one millimetre at a time from there. Turned, the body is measured by the box of its
        // outline turned at its file's size, as it is measured by its own box unturned.
        Vec2d measured = box;
        if (degrees != 0.)
        {
            const Room file = room_around(file_hull, at);
            measured = file.footprint - Vec2d::Constant(2. * file.round_out);
        }
        if (measured.x() > 0. && measured.y() > 0.)
        {
            const double held = std::min((bed.bed_highest.x() - bed.bed_lowest.x() - 2. * out) / measured.x(),
                                         (bed.bed_highest.y() - bed.bed_lowest.y() - 2. * out) / measured.y()) *
                                longer;
            if (side > held + 1.)
                side = std::max(least, side - std::floor(side - held - 1.));
        }
        pass.placed = placed_at(side);
        while (!pass.placed.fits && side > least)
        {
            side = std::max(least, side - 1.);
            pass.placed = placed_at(side);
        }
        pass.side = Vec2d(side, 0.);
        return pass;
    }

    // ---- causes

    bool cause(const char *code, std::vector<std::string> args)
    {
        m_result.causes.push_back({code, std::move(args)});
        return false;
    }

    // Returns true when the value is within both bounds; otherwise adds value_out_of_bounds with the side and the
    // bound it crossed. A NaN passes neither and is refused at the lower bound.
    bool held_to(const char *kind, const std::string &name, double value, double lowest, double highest)
    {
        if (!(value >= lowest))
            return out_of_bounds(kind, name, value, "min", lowest);
        if (!(value <= highest))
            return out_of_bounds(kind, name, value, "max", highest);
        return true;
    }

    // The cause of a value past its bound; the two numbers never read alike
    bool out_of_bounds(const char *kind, const std::string &name, double value, const char *side, double bound)
    {
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(value, bound);
        std::vector<std::string> args{kind, name, tokens.first, side, tokens.second};
        // A copy's value is shown with the label of the setting the copies vary
        if (std::string_view(kind) == "copy")
            args.push_back(m_sweep.vary.name);
        // A parameter, an override and a profile's own setting are not values of the sweep, so their causes end at the
        // bound
        if (std::string_view(kind) != "param" && std::string_view(kind) != "override" &&
            std::string_view(kind) != "setting")
        {
            const std::vector<std::string> trailing = trailing_args();
            args.insert(args.end(), trailing.begin(), trailing.end());
        }
        return cause(CalibrationCode::value_out_of_bounds, std::move(args));
    }

    const CalibrationRecipe &m_recipe;
    const CalibrationRecipe &m_file; // the recipe of the test's file, which says whether a committed id is the test's
    const CalibrationCommitted &m_committed;
    const DynamicPrintConfig &m_presets;
    const CalibrationSweepSpec &m_sweep;
    CalibrationExprLookup m_lookup;
    CalibrationResolveResult m_result;
    // The parameters with their values in force, in the order computed
    std::vector<std::pair<std::string, double>> m_values;
    std::optional<double> m_typed_flow_limit;
    std::optional<double> m_typed_flow_floor;
    std::optional<double> m_typed_rotation;
    size_t m_count = 0;
    // The height of the body's mesh, known once the count is
    std::optional<double> m_body_height;
    std::optional<double> m_base;
    // The object's first layer is outside the bands: it takes the base where there is one, and otherwise prints with
    // the profile's own value
    bool m_bands_from_second_layer = false;
    // The value of the band whose number shown is being worked out; none at any other time
    std::optional<double> m_band_value;
    // For an action sweep: its row on the printer's flavour, the argument whose bounds its bands must be within, the
    // flavour's own name, and on a nozzle temperature sweep the extruder's maximum, or 0 when none is set
    const CalibrationCommandRow *m_row = nullptr;
    const CalibrationCommandArg *m_swept_arg = nullptr;
    std::string m_flavour;
    double m_maximum = 0.;
    std::vector<CalibrationActionArg> m_action_args;
    std::vector<CalibrationBand> m_bands;
    // A sweep by height with ridges: the slicer's layer tops the bands are laid on, the layers of each band (0 on a flow
    // test, whose bands each have their own), and each band's ridge; empty and 0 for every other test
    std::vector<double> m_tops;
    int m_band_layers = 0;
    // One fixed mesh laid on layers over a base: the base's layers, the first layer among them; 0 for every other test
    size_t m_base_layers = 0;
    std::vector<CalibrationMark> m_marks;
    // A flow test: each band's bead, and where each band's first layer is among m_tops, then where the last band ends;
    // empty for every other test
    std::vector<CalibrationFlowBead> m_flow_beads;
    std::vector<size_t> m_flow_starts;
    // A sized tower: what its [CALSIZE] line writes besides the sizes
    struct SizeWorked
    {
        double feed = 0.;
        double v = 0.;
        double a = 0.;
        double factor = 0.;
        double need = 0.;
        double allowance = 0.;
    } m_sized;
    // A sized body that is not a box: what its size is worked out from, and what its [CALREACH] line writes besides
    struct BodyReach
    {
        Vec2d box = Vec2d::Zero(); // mm: the body's box in X and Y at its recipe's size
        double longer = 0.;        // mm: the box's longer side
        double needed_side = 0.;   // mm: the longer side the walls need, whole; 0 where it is not known
        double wanted_side = 0.;   // mm: the longer side the body is wanted at
        double bare = 1.;          // calibration_bare_face_factor of the printer
        double outline = 0.;       // mm: the length of the outline read
        double hull = 0.;          // mm: the length of the outline's convex hull
        std::vector<CalibrationWallRun> runs;
        long long ms = 0; // how long reading the outline, its runs and the scale took
    } m_reach;
    std::vector<CalibrationObjectOverride> m_overrides;
    // The speeds the engine pinned to the slowest band because the presets leave them automatic
    std::vector<std::string> m_pinned_speeds;
    DynamicPrintConfig m_objects;
    // A drawn body's size: the box of its pattern and the sum of its layers' heights; none for any other body
    std::optional<Vec3d> m_drawn_size;
    // The loop of the body's outline each seam spot lies on, at the size its file gives it, in the order of the spots;
    // empty where the spots were not found on the outline
    std::vector<std::vector<Vec2d>> m_spot_loops;
};

} // namespace

const std::vector<CalibrationPrintKey> &calibration_print_keys()
{
    static const std::vector<CalibrationPrintKey> keys(std::begin(PRINT_KEYS), std::end(PRINT_KEYS));
    return keys;
}

const std::vector<CalibrationDrawnKey> &calibration_drawn_keys()
{
    // The box prints no wall, no single wall on top, no top or bottom layer, no infill, no ironing and no Serpentine fill
    // of its own, so seven of the keys act on nothing the test prints. The test prints with the value of the other four.
    static const std::vector<CalibrationDrawnKey> keys = {{"perimeters", true},
                                                          {"top_one_perimeter_type", true},
                                                          {"top_solid_layers", true},
                                                          {"bottom_solid_layers", true},
                                                          {"fill_density", true},
                                                          {"ironing", true},
                                                          {"auto_speed", false},
                                                          {"only_retract_when_crossing_perimeters", false},
                                                          {"avoid_crossing_perimeters", false},
                                                          {"perimeter_acceleration", false},
                                                          {"serpentine_enabled", true}};
    return keys;
}

const std::vector<CalibrationObjectKey> &calibration_object_keys()
{
    static const std::vector<CalibrationObjectKey> keys(std::begin(OBJECT_KEYS), std::end(OBJECT_KEYS));
    return keys;
}

CalibrationResolveResult resolve_calibration(const CalibrationRecipe &recipe, const CalibrationCommitted &committed,
                                             const DynamicPrintConfig &presets, const CalibrationRecipe *file)
{
    return Resolver(recipe, committed, presets, file).run();
}

bool calibration_has_parameter(const CalibrationRecipe &recipe, const std::string &id)
{
    // A hidden parameter is computed at every resolve and is never committed
    for (const CalibrationParam &param : recipe.params)
        if (param.id == id)
            return param.type != CalibrationParamType::Hidden;
    // The engine makes the Rotation field for every test
    if (id == ROTATION_ID)
        return true;
    return speed_sweep_of(recipe.sweep) && (id == FLOW_LIMIT_ID || id == FLOW_FLOOR_ID);
}

CalibrationParamStops calibration_param_stops(const CalibrationParam &param)
{
    double lowest = -std::numeric_limits<double>::infinity();
    double highest = std::numeric_limits<double>::infinity();
    // A bound written as an expression is known to the resolver alone
    if (param.min && !param.min->is_expression())
        lowest = param.min->literal;
    if (param.max && !param.max->is_expression())
        highest = param.max->literal;
    narrow_to_setting(param.bind, lowest, highest);
    CalibrationParamStops stops;
    // A side with no bound has no stop
    if (std::isfinite(lowest))
        stops.lowest = lowest;
    if (std::isfinite(highest))
        stops.highest = highest;
    return stops;
}

bool calibration_param_takes_percent(const CalibrationParam &param)
{
    if (param.type != CalibrationParamType::Number || !param.unit.empty())
        return false;
    // The window shows a bound setting's own unit where the recipe gives none
    const ConfigOptionDef *bound = param.bind.empty() ? nullptr : print_config_def.get(param.bind);
    return bound == nullptr || bound->sidetext.empty();
}

double calibration_snapped_to_bounds(double value, double lowest, double highest)
{
    if (std::isfinite(lowest) && std::abs(value - lowest) <= CAL_SNAP_TO_BOUND)
        return lowest;
    if (std::isfinite(highest) && std::abs(value - highest) <= CAL_SNAP_TO_BOUND)
        return highest;
    return value;
}

std::vector<CalibrationCause> calibration_flow_warnings(const CalibrationResolved &resolved)
{
    std::vector<CalibrationCause> warnings;
    if (resolved.bands.empty())
        return warnings;
    if (resolved.speed_sweep)
    {
        const double tolerance = CAL_FLOW_TOLERANCE_MM3_S;
        if (resolved.fastest_flow - tolerance > resolved.flow_limit)
            warnings.push_back(
                {CalibrationCode::flow_above_ceiling,
                 {calibration_number_token(resolved.fastest_flow), calibration_number_token(resolved.flow_limit)}});
        if (resolved.flow_floor > 0. && resolved.slowest_flow + tolerance < resolved.flow_floor)
            warnings.push_back(
                {CalibrationCode::flow_below_floor,
                 {calibration_number_token(resolved.slowest_flow), calibration_number_token(resolved.flow_floor)}});
        if (resolved.filament_flow_unset)
            warnings.push_back({CalibrationCode::filament_flow_limit_unset, {}});
    }
    // The fast part of a drawn line, when the flow limit lowers its speed, then when the printer cannot reach it
    if (resolved.drawn)
    {
        if (resolved.fast_speed_held_by_flow > 0.)
            warnings.push_back({CalibrationCode::fast_speed_capped,
                                {calibration_number_token(resolved.fast_speed_asked),
                                 calibration_number_token(resolved.fast_speed_held_by_flow)}});
        if (resolved.fast_speed_held_by_acceleration > 0.)
            warnings.push_back({CalibrationCode::fast_speed_not_reached,
                                {calibration_number_token(resolved.fast_speed_asked),
                                 calibration_number_token(resolved.fast_speed_held_by_acceleration)}});
    }
    // A sized test with no acceleration from its file, its profile or its printer is sized with the one assumed
    if (resolved.acceleration_from == CalibrationAccelerationFrom::assumed)
        warnings.push_back(
            {CalibrationCode::acceleration_assumed,
             {"default_acceleration", calibration_number_token(CAL_ASSUMED_ACCELERATION),
              resolved.acceleration_limit_field.empty() ? std::string("_") : resolved.acceleration_limit_field}});
    // A sized test swept by wall speed, and a flow test, shows the one band warning chosen for it, and none of the
    // three below: their sentences speak of the pressure advance tower's Acceleration field and its one wall speed,
    // which such a test lacks, and a flow test's maximum speed is a refusal of its own
    if (resolved.speed_sweep || resolved.flow_test)
    {
        const std::string built_x = calibration_number_token(resolved.body_size.x());
        const std::string built_y = calibration_number_token(resolved.body_size.y());
        const std::string reach = calibration_number_token(resolved.wall_speed_reach);
        const std::string reach_band = calibration_number_token(double(resolved.first_band_above_reach));
        switch (calibration_band_warning(resolved))
        {
        case CalibrationBandWarning::above_limit:
            warnings.push_back({CalibrationCode::band_speed_above_limit,
                                {resolved.wall_speed_limit, calibration_number_token(resolved.wall_speed),
                                 calibration_number_token(double(resolved.first_band_above_limit))}});
            break;
        case CalibrationBandWarning::not_reached:
            // A flow test's bands are flows, so it has a sentence of its own. On a speed sweep, raising a wall
            // acceleration changes the tower only where the profile's own value is in use. At the printer's limit the
            // warning names the limit and its value, and with the assumed value or the file's it asks only for other
            // bands.
            if (resolved.flow_test)
                warnings.push_back({CalibrationCode::flow_band_not_reached, {built_x, built_y, reach, reach_band}});
            else if (resolved.acceleration_from == CalibrationAccelerationFrom::profile)
                warnings.push_back({CalibrationCode::band_speed_not_reached, {built_x, built_y, reach, reach_band}});
            else if (resolved.acceleration_from == CalibrationAccelerationFrom::limit)
                warnings.push_back({CalibrationCode::band_speed_not_reached_at_limit,
                                    {built_x, built_y, reach, reach_band, resolved.acceleration_limit,
                                     calibration_number_token(resolved.sizing_acceleration)}});
            else
                warnings.push_back(
                    {CalibrationCode::band_speed_not_reached_bands_only, {built_x, built_y, reach, reach_band}});
            break;
        case CalibrationBandWarning::held_briefly:
            warnings.push_back({CalibrationCode::band_speed_held_briefly,
                                {built_x, built_y, calibration_number_token(resolved.size_needed.x()),
                                 calibration_number_token(resolved.size_needed.y())}});
            break;
        case CalibrationBandWarning::none:
            break;
        }
        return warnings;
    }
    // Any other sized tower: a limit of the printer that lowers the walls' acceleration, then one that holds them under
    // their speed, then a tower the bed holds smaller than its walls need
    if (!resolved.wall_acceleration_limit.empty())
        warnings.push_back({CalibrationCode::wall_acceleration_limited,
                            {resolved.wall_acceleration_limit, calibration_number_token(resolved.wall_acceleration),
                             calibration_number_token(resolved.wall_acceleration_asked)}});
    if (!resolved.wall_speed_limit.empty())
        warnings.push_back({CalibrationCode::wall_speed_limited,
                            {resolved.wall_speed_limit, calibration_number_token(resolved.wall_speed),
                             calibration_number_token(resolved.wall_feed)}});
    if (resolved.body_size.x() < resolved.size_needed.x() || resolved.body_size.y() < resolved.size_needed.y())
    {
        std::vector<std::string> args{calibration_number_token(resolved.body_size.x()),
                                      calibration_number_token(resolved.body_size.y()),
                                      calibration_number_token(resolved.size_needed.x()),
                                      calibration_number_token(resolved.size_needed.y())};
        // A tower the turn keeps smaller than the bed would hold it unturned names the angle
        if (resolved.larger_unturned)
            args.push_back(calibration_number_token(resolved.rotation));
        warnings.push_back({CalibrationCode::tower_smaller_than_ideal, std::move(args)});
    }
    // A retraction speed test's bands that print alike: those the extruder cannot reach, then those an extended wipe
    // holds to one rate
    if (resolved.retraction && resolved.first_band_above_retraction_reach > 0)
    {
        // The field the sentence links is the one the held length was read from, never a greyed one: M207 (Retract)
        // for the firmware's length; the filament's override for its own, and for the default under firmware
        // retraction, where it is the one field that holds the firmware's length; else the printer's Retraction length
        const char *length_key = "retract_length";
        switch (resolved.retraction->length.source)
        {
        case CalibrationRetractionSource::Firmware:
            length_key = "machine_rrf_m207";
            break;
        case CalibrationRetractionSource::Filament:
        case CalibrationRetractionSource::Default:
            length_key = "filament_retract_length";
            break;
        case CalibrationRetractionSource::Printer:
            break;
        }
        warnings.push_back(
            {CalibrationCode::retraction_speed_not_reached,
             {calibration_number_token(resolved.retraction->length.value),
              calibration_number_token(rounded_down(resolved.retraction_speed_reach)),
              calibration_number_token(double(resolved.first_band_above_retraction_reach)), length_key}});
    }
    if (resolved.first_band_held_by_wipe > 0)
        warnings.push_back(
            {CalibrationCode::retraction_speed_held_by_wipe,
             {calibration_number_token(resolved.wipe_length), calibration_number_token(resolved.wipe_retraction_left),
              calibration_number_token(rounded_down(resolved.wipe_retraction_rate)),
              calibration_number_token(double(resolved.first_band_held_by_wipe))}});
    return warnings;
}

CalibrationBandWarning calibration_band_warning(const CalibrationResolved &resolved)
{
    if (!(resolved.speed_sweep || resolved.flow_test) || resolved.bands.empty() ||
        resolved.acceleration_from == CalibrationAccelerationFrom::none)
        return CalibrationBandWarning::none;
    // A tower at exactly the size its walls need can hold its fastest band by a hair less than the band's value, and
    // is not built small: only a body under its needed size on X or on Y is
    const bool smaller = resolved.body_size.x() < resolved.size_needed.x() ||
                         resolved.body_size.y() < resolved.size_needed.y();
    // The printer's maximum speed holds the bands where the body is as large as its walls need, or where that speed is
    // the lower of the two. On a flow test a band above it refuses the test, so the choice is between the other two.
    if (!resolved.flow_test && resolved.first_band_above_limit > 0 &&
        (!smaller || resolved.wall_speed <= resolved.wall_speed_reach))
        return CalibrationBandWarning::above_limit;
    if (smaller && resolved.first_band_above_reach > 0)
        return CalibrationBandWarning::not_reached;
    if (smaller && resolved.first_band_above_held > 0)
        return CalibrationBandWarning::held_briefly;
    return CalibrationBandWarning::none;
}

bool calibration_variants_by_extruder_type(const CalibrationRecipe &recipe)
{
    const std::vector<CalibrationVariant> &variants = recipe.variants;
    if (variants.size() != 2)
        return false;
    return (variants[0].id == "direct" && variants[1].id == "bowden") ||
           (variants[0].id == "bowden" && variants[1].id == "direct");
}

namespace
{

// The firmware and How to apply limits of the presets; none where either is missing
std::optional<std::pair<GCodeFlavor, MachineLimitsUsage>> firmware_of(const ConfigBase &presets)
{
    const std::optional<double> flavor = scalar(presets, "gcode_flavor");
    const std::optional<double> usage = scalar(presets, "machine_limits_usage");
    if (!flavor || !usage)
        return std::nullopt;
    return std::make_pair(GCodeFlavor(int(*flavor)), MachineLimitsUsage(int(*usage)));
}

// Takes a limit where it is above 0 and lower than the one held; of equal values the one held stays
void take_lower(double &held, std::string &held_key, std::optional<double> value, const char *key)
{
    if (!value || !(*value > 0.) || (held > 0. && !(*value < held)))
        return;
    held = *value;
    held_key = key;
}

} // namespace

std::optional<CalibrationExtruderAcceleration> calibration_extruder_acceleration(const DynamicPrintConfig &presets)
{
    const auto firmware = firmware_of(presets);
    if (!firmware || !machine_limits_in_use(firmware->first, firmware->second))
        return std::nullopt;
    switch (machine_limits_family(firmware->first))
    {
    case MachineLimitsFamily::Marlin:
    {
        // The lower of the two, each the first of its two values, the normal mode's; of equal values the retraction's
        CalibrationExtruderAcceleration read;
        take_lower(read.value, read.key, listed(presets, "machine_max_acceleration_retracting", 0),
                   "machine_max_acceleration_retracting");
        take_lower(read.value, read.key, listed(presets, "machine_max_acceleration_e", 0),
                   "machine_max_acceleration_e");
        if (read.key.empty())
            return std::nullopt;
        return read;
    }
    case MachineLimitsFamily::RepRapFirmware:
    {
        // A field at its default text is not read, and the firmware's own default is in force there as it is where the
        // field has no E
        const LimitField m201 = limit_field(presets, "machine_rrf_m201", "M201");
        const double e = m201.e && *m201.e > 0. ? *m201.e : RRF_DEFAULT_E_ACCELERATION;
        return CalibrationExtruderAcceleration{e, "machine_rrf_m201"};
    }
    // Klipper's extruder acceleration is printer.cfg's max_extrude_only_accel, which no field of the profile holds
    case MachineLimitsFamily::Klipper:
    case MachineLimitsFamily::None:
        break;
    }
    return std::nullopt;
}

CalibrationMachineLimits calibration_machine_limits(const DynamicPrintConfig &presets, CalibrationAxes axes)
{
    CalibrationMachineLimits limits;
    const auto firmware = firmware_of(presets);
    if (!firmware || !machine_limits_in_use(firmware->first, firmware->second))
        return limits;
    const bool xy = axes == CalibrationAxes::XY;
    switch (machine_limits_family(firmware->first))
    {
    case MachineLimitsFamily::Marlin:
        // The first of a limit's two values, the normal mode's, as the writer reads it
        take_lower(limits.acceleration, limits.acceleration_key,
                   listed(presets, "machine_max_acceleration_extruding", 0), "machine_max_acceleration_extruding");
        if (machine_limits_written(firmware->first, firmware->second))
        {
            take_lower(limits.acceleration, limits.acceleration_key, listed(presets, "machine_max_acceleration_x", 0),
                       "machine_max_acceleration_x");
            if (xy)
                take_lower(limits.acceleration, limits.acceleration_key,
                           listed(presets, "machine_max_acceleration_y", 0), "machine_max_acceleration_y");
        }
        take_lower(limits.speed, limits.speed_key, listed(presets, "machine_max_feedrate_x", 0),
                   "machine_max_feedrate_x");
        if (xy)
            take_lower(limits.speed, limits.speed_key, listed(presets, "machine_max_feedrate_y", 0),
                       "machine_max_feedrate_y");
        break;
    case MachineLimitsFamily::Klipper:
        take_lower(limits.acceleration, limits.acceleration_key, scalar(presets, "machine_klipper_max_accel"),
                   "machine_klipper_max_accel");
        take_lower(limits.speed, limits.speed_key, scalar(presets, "machine_klipper_max_velocity"),
                   "machine_klipper_max_velocity");
        break;
    case MachineLimitsFamily::RepRapFirmware:
    {
        const LimitField m204 = limit_field(presets, "machine_rrf_m204", "M204");
        const LimitField m201 = limit_field(presets, "machine_rrf_m201", "M201");
        const LimitField m203 = limit_field(presets, "machine_rrf_m203", "M203");
        take_lower(limits.acceleration, limits.acceleration_key, m204.p, "machine_rrf_m204");
        take_lower(limits.acceleration, limits.acceleration_key, m201.x, "machine_rrf_m201");
        if (xy)
            take_lower(limits.acceleration, limits.acceleration_key, m201.y, "machine_rrf_m201");
        // M203 is in mm/min
        const auto per_second = [](std::optional<double> value)
        {
            return value ? std::optional<double>(*value / 60.) : std::nullopt;
        };
        take_lower(limits.speed, limits.speed_key, per_second(m203.x), "machine_rrf_m203");
        if (xy)
            take_lower(limits.speed, limits.speed_key, per_second(m203.y), "machine_rrf_m203");
        break;
    }
    case MachineLimitsFamily::None:
        break;
    }
    return limits;
}

CalibrationLimit calibration_limit(const ConfigBase &config, std::string_view name)
{
    const auto firmware = firmware_of(config);
    if (!firmware || !machine_limits_in_use(firmware->first, firmware->second))
        return {};
    const MachineLimitsFamily family = machine_limits_family(firmware->first);
    std::optional<double> value;
    const char *key = nullptr;
    if (name == "square_corner_velocity" && family == MachineLimitsFamily::Klipper)
    {
        key = "machine_klipper_square_corner_velocity";
        value = scalar(config, key);
    }
    else if (name == "junction_deviation" && family == MachineLimitsFamily::Marlin)
    {
        key = "machine_max_junction_deviation";
        value = listed(config, key, 0);
    }
    else if (name == "jerk_xy" && family == MachineLimitsFamily::Marlin)
    {
        const std::optional<double> x = listed(config, "machine_max_jerk_x", 0);
        const std::optional<double> y = listed(config, "machine_max_jerk_y", 0);
        if (x && y)
        {
            // Of two equal values, X is named
            const bool y_lower = *y < *x;
            key = y_lower ? "machine_max_jerk_y" : "machine_max_jerk_x";
            value = y_lower ? *y : *x;
        }
    }
    else if (name == "jerk_xy" && family == MachineLimitsFamily::RepRapFirmware)
    {
        // The field is read up to a semicolon and not at its default text, and M566 takes mm/min
        const LimitField m566 = limit_field(config, "machine_rrf_m566", "M566");
        if (m566.x && m566.y)
        {
            key = "machine_rrf_m566";
            value = std::min(*m566.x, *m566.y) / CAL_M566_PER_MM_S;
        }
    }
    if (key == nullptr || !value || !(*value > 0.))
        return {};
    return {*value, key};
}

double calibration_bare_face_factor(const DynamicPrintConfig &presets)
{
    const auto firmware = firmware_of(presets);
    if (!firmware || machine_limits_family(firmware->first) != MachineLimitsFamily::Klipper)
        return 1.;
    // Klipper's own minimum cruise ratio where the machine limits are ignored
    double ratio = 0.5;
    if (machine_limits_in_use(firmware->first, firmware->second))
        ratio = scalar(presets, "machine_klipper_minimum_cruise_ratio").value_or(0.5);
    // The setting's own range, so that the factor stays finite
    ratio = std::clamp(ratio, 0., 0.99);
    return 1. / (1. - ratio);
}

} // namespace Luminary
