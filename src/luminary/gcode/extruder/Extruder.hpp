///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena
///|/ Copyright (c) 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2014 - 2015 Alessandro Ranellucci @alranel
///|/
///|/ Copyright (c) Slic3r 2011 - 2014 Alessandro Ranellucci @alranel
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <optional>
#include <utility>

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary
{

class GCodeConfig;

class Extruder
{
public:
    Extruder(unsigned int id, GCodeConfig *config);
    ~Extruder() = default;

    unsigned int id() const { return m_id; }

    // Following three methods emit:
    // first  - extrusion delta
    // second - number to emit to G-code: This may be delta for relative mode or a distance from last reset_E() for absolute mode.
    // They also quantize the E axis to G-code resolution.
    std::pair<double, double> extrude(double dE);
    // toolchange: the retraction is a tool change's, which decides the extra length the tool moves back with
    std::pair<double, double> retract(double retract_length, double restart_extra, bool toolchange);
    std::pair<double, double> unretract();
    // Marks the extruder primed by the printer itself, as a firmware colour change leaves it: the retraction and its
    // extra length are dropped with no move, so neither the E the writer sends nor the filament counted as used changes
    void mark_primed();
    // How much to retract yet before retract_length is reached?
    // The value is quantized to G-code resolution.
    double retract_to_go(double retract_length) const;

    // Reset the current state of the E axis (this is only needed for relative extruder addressing mode anyways).
    // Returns true if the extruder was non-zero before reset.
    bool reset_E()
    {
        bool modified = m_E != 0;
        m_E = 0.;
        return modified;
    }
    double e_per_mm(double mm3_per_mm) const { return mm3_per_mm * m_e_per_mm3; }
    double e_per_mm3() const { return m_e_per_mm3; }
    // Used filament volume in mm^3.
    double extruded_volume() const;
    // Used filament length in mm.
    double used_filament() const;

    // Getters for the PlaceholderParser.
    // Get current extruder position. Only applicable with absolute extruder addressing.
    double position() const { return m_E; }
    // Get current retraction value. Only non-negative values.
    double retracted() const { return m_retracted; }
    // Get extra retraction planned after
    double restart_extra() const { return m_restart_extra; }
    // Setters for the PlaceholderParser.
    // Set current extruder position. Only applicable with absolute extruder addressing.
    void set_position(double e) { m_E = e; }
    // Sets current retraction value & restart extra filament amount if retracted > 0.
    void set_retracted(double retracted, double restart_extra);

    double filament_diameter() const;
    double filament_crossection() const { return this->filament_diameter() * this->filament_diameter() * 0.25 * PI; }
    double filament_density() const;
    double filament_cost() const;
    double extrusion_multiplier() const;
    double retract_before_wipe() const;
    double retract_length() const;
    double retract_lift() const;
    int retract_speed() const;
    int deretract_speed() const;
    double retract_restart_extra() const;
    double retract_length_toolchange() const;
    double retract_restart_extra_toolchange() const;
    // A calibration test's length for this layer; none for the configuration's
    void set_retract_length(std::optional<double> length);
    // A calibration test's speed for this layer, rounded as the configuration's is; none for the configuration's
    void set_retract_speed(std::optional<double> speed);

private:
    // Private constructor to create a key for a search in std::set.
    Extruder(unsigned int id) : m_id(id) {}

    // Reference to GCodeWriter instance owned by GCodeWriter.
    GCodeConfig *m_config;
    // Print-wide global ID of this extruder.
    unsigned int m_id;
    // Current state of the extruder axis.
    // For absolute extruder addressing, it is the current state since the last reset (G92 E0) issued at the end of the last retraction.
    // For relative extruder addressing, it is the E axis difference emitted into the G-code the last time.
    double m_E{0};
    // Current state of the extruder tachometer, used to output the extruded_volume() and used_filament() statistics.
    double m_absolute_E{0};
    // Current positive amount of retraction.
    double m_retracted{0};
    // When retracted, this value stores the extra amount of priming on deretraction.
    double m_restart_extra{0};
    // Moves have retracted filament since the extra amount was last set, so the next retract() call sets it.
    bool m_moves_retracted{false};
    // The extra amount is a tool change's: later retract() calls may retract further but keep it until the move back.
    bool m_toolchange_extra{false};
    // A calibration test's retraction length and speed for the layer being written; none for the configuration's
    std::optional<double> m_retract_length, m_retract_speed;
    double m_e_per_mm3;
};

// Sort Extruder objects by the extruder id by default.
inline bool operator==(const Extruder &e1, const Extruder &e2)
{
    return e1.id() == e2.id();
}
inline bool operator!=(const Extruder &e1, const Extruder &e2)
{
    return e1.id() != e2.id();
}
inline bool operator<(const Extruder &e1, const Extruder &e2)
{
    return e1.id() < e2.id();
}
inline bool operator>(const Extruder &e1, const Extruder &e2)
{
    return e1.id() > e2.id();
}

} // namespace Luminary
