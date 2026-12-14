///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2022 Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2016 Alessandro Ranellucci @alranel
///|/
///|/ Copyright (c) Prusa Research 2016 - 2017 Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2013 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2016 Chow Loong Jin @hyperair
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <stddef.h>
#include <map>
#include <string>
#include <string_view>
#include <array>
#include <vector>
#include <cstddef>

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "FanRampEstimator.hpp"

namespace Luminary
{

class GCodeGenerator;
class Layer;
struct PerExtruderAdjustments;
class PrintConfig;

// The machine state the fan spin-up ramp splits a move from. An axis is known only after a line set it to an
// absolute value; a line the buffer cannot account for makes it unknown again.
struct FanRampShadow
{
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
    float e = 0.f;
    bool x_known = false;
    bool y_known = false;
    bool z_known = false;
    bool e_known = false;
    // G91 is in force: axis words are relative and are not tracked
    bool relative_xyz = false;
    // The E mode in force (M82 / M83) is the configured one
    bool e_mode_configured = true;
};

// Does a fan line of custom G-code (M106 or M107 at the line start, the line without its newline) name a fan
// other than the part cooling fan: a P word whose value is not the number zero. Always false on Mach3 and
// Machinekit, where P is the fan speed.
bool fan_line_names_other_fan(std::string_view line, GCodeFlavor flavor);

// A standalone G-code filter, to control cooling of the print.
// The G-code is processed per layer. Once a layer is collected, fan start / stop commands are edited
// and the print is modified to stretch over a minimum layer time.
//
// The simple it sounds, the actual implementation is significantly more complex.
// Namely, for a multi-extruder print, each material may require a different cooling logic.
// For example, some materials may not like to print too slowly, while with some materials
// we may slow down significantly.
//
class CoolingBuffer
{
public:
    CoolingBuffer(GCodeGenerator &gcodegen);
    void reset(const Vec3d &position);
    void set_current_extruder(unsigned int extruder_id) { m_current_extruder = extruder_id; }
    std::string process_layer(std::string &&gcode, size_t layer_id, bool flush);
    std::string process_layer(const std::string &gcode, size_t layer_id, bool flush)
    {
        return this->process_layer(std::string(gcode), layer_id, flush);
    }

private:
    CoolingBuffer &operator=(const CoolingBuffer &) = delete;
    std::vector<PerExtruderAdjustments> parse_layer_gcode(const std::string &gcode,
                                                          std::array<float, 5> &current_pos) const;
    float calculate_layer_slowdown(std::vector<PerExtruderAdjustments> &per_extruder_adjustments);
    // Apply slow down over G-code lines stored in per_extruder_adjustments, enable fan if needed.
    // Returns the adjusted G-code.
    std::string apply_layer_cooldown(const std::string &gcode, size_t layer_id, float layer_time,
                                     std::vector<PerExtruderAdjustments> &per_extruder_adjustments);

    // G-code snippet cached for the support layers preceding an object layer.
    std::string m_gcode;
    // Internal data.
    std::vector<char> m_axis;
    enum AxisIdx : int
    {
        X = 0,
        Y,
        Z,
        E,
        F,
        I,
        J,
        K,
        R,
        Count
    };
    std::array<float, 5> m_current_pos;
    // Current known fan speed or -1 if not known yet.
    int m_fan_speed;
    // Cached from GCodeWriter.
    // Printing extruder IDs, zero based.
    std::vector<unsigned int> m_extruder_ids;
    // Highest of m_extruder_ids plus 1.
    unsigned int m_num_extruders{0};
    const std::string m_toolchange_prefix;
    // Referencs GCodeGenerator::m_config, which is FullPrintConfig. While the PrintObjectConfig slice of FullPrintConfig is being modified,
    // the PrintConfig slice of FullPrintConfig is constant, thus no thread synchronization is required.
    const PrintConfig &m_config;
    // The machine limits the time estimator resolved for the flavor (fan-ramp timing input).
    MachineEnvelopeConfig m_machine_limits;
    unsigned int m_current_extruder;

    // Per-extruder fan ramp estimators, initialized from printer config
    std::vector<FanRampEstimator> m_fan_ramp_estimators;

    // Initialize fan ramp estimators from config
    void init_fan_ramp_estimators();

    // Advance m_ramp_shadow over one G-code line (its newline excluded) or over a run of lines
    void advance_ramp_shadow(std::string_view line);
    void advance_ramp_shadow_over(const char *begin, const char *end);
    // Carried across layers: between two resets every line of the print passes through the buffer
    FanRampShadow m_ramp_shadow;
    // The extrusion axis letter, 0 when the flavor extrudes nothing
    char m_extrusion_axis = 'E';
};

} // namespace Luminary
