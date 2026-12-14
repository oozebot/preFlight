///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena
///|/ Copyright (c) 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2014 - 2015 Alessandro Ranellucci @alranel
///|/
///|/ Copyright (c) Slic3r 2011 - 2014 Alessandro Ranellucci @alranel
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "Extruder.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

#include "luminary/gcode/writer/GCodeWriter.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/Exception.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

namespace Luminary
{

Extruder::Extruder(unsigned int id, GCodeConfig *config) : m_id(id), m_config(config)
{
    // cache values that are going to be called often
    m_e_per_mm3 = this->extrusion_multiplier();
    if (!m_config->use_volumetric_e)
        m_e_per_mm3 /= this->filament_crossection();
}

std::pair<double, double> Extruder::extrude(double dE)
{
    assert(!std::isnan(dE));
    // in case of relative E distances we always reset to 0 before any output
    if (m_config->use_relative_e_distances)
        m_E = 0.;
    // Quantize extruder delta to G-code resolution.
    dE = GCodeFormatter::quantize_e(dE);
    m_E += dE;
    m_absolute_E += dE;
    if (dE < 0.)
    {
        m_retracted -= dE;
        // A move that retracts, as a wipe's moves do, leaves the extra length to the next retract() call
        m_moves_retracted = true;
    }
    return std::make_pair(dE, m_E);
}

/* This method makes sure the extruder is retracted by the specified amount
   of filament and returns the amount of filament retracted.
   If the extruder is already retracted by the same or a greater amount,
   nothing more is retracted.
   The restart_extra argument sets the extra length to be used for
   unretraction when this call retracts filament, or when moves have retracted
   filament since the extra was last set, as a wipe does before the call that
   ends its retraction. Otherwise the extra already set stays.
   A tool change's call (toolchange true) that leaves the tool retracted, with a
   tool change retraction length above 0, sets its extra even when the tool was
   retracted already. Later calls keep that extra until the tool moves back, so
   a tool returning from a tool change moves back with the tool change's extra
   alone, however far its next travel retracts. */
std::pair<double, double> Extruder::retract(double retract_length, double restart_extra, bool toolchange)
{
    assert(!std::isnan(retract_length));
    assert(!std::isnan(restart_extra) && restart_extra >= 0);
    // in case of relative E distances we always reset to 0 before any output
    if (m_config->use_relative_e_distances)
        m_E = 0.;
    // Quantize extruder delta to G-code resolution.
    double to_retract = this->retract_to_go(retract_length);
    if (to_retract > 0.)
    {
        m_E -= to_retract;
        m_absolute_E -= to_retract;
        m_retracted += to_retract;
    }
    const bool retracted_since_extra = to_retract > 0. || m_moves_retracted;
    // The configured length decides, not the length asked: before a wipe that is a share of it, and under firmware
    // retraction it is 1
    if (toolchange && this->retract_length_toolchange() > 0. && m_retracted > 0.)
    {
        // Counts a tool change that replaces a different extra of a retraction it did not add to
        if (!retracted_since_extra && !m_toolchange_extra && restart_extra != m_restart_extra)
            DBG_COUNT("RETRACT_TC_EXTRA_NO_MOVE");
        m_restart_extra = restart_extra;
        m_toolchange_extra = true;
    }
    else if (m_toolchange_extra)
    {
        // Counts a later call that retracted, or followed moves that did, and kept a different tool change's extra
        if (retracted_since_extra && restart_extra != m_restart_extra)
            DBG_COUNT("RETRACT_TC_EXTRA_OVER_TRAVEL");
    }
    else if (retracted_since_extra)
        m_restart_extra = restart_extra;
    m_moves_retracted = false;
    return std::make_pair(to_retract, m_E);
}

double Extruder::retract_to_go(double retract_length) const
{
    return std::max(0., GCodeFormatter::quantize_e(retract_length - m_retracted));
}

std::pair<double, double> Extruder::unretract()
{
    auto [dE, emitE] = this->extrude(m_retracted + m_restart_extra);
    // Under firmware retraction the move back is G11, which carries no length. The extra length is never pushed, so the
    // filament counted as used gets back only the retraction, quantized as dE is.
    if (m_config->use_firmware_retraction)
        m_absolute_E -= dE - GCodeFormatter::quantize_e(m_retracted);
    m_retracted = 0.;
    m_restart_extra = 0.;
    m_moves_retracted = false;
    m_toolchange_extra = false;
    return std::make_pair(dE, emitE);
}

void Extruder::mark_primed()
{
    // The filament counted as used is m_absolute_E + m_retracted, so the retraction moves into m_absolute_E. The extra
    // length was never pushed and is not counted.
    m_absolute_E += m_retracted;
    m_retracted = 0.;
    m_restart_extra = 0.;
    m_moves_retracted = false;
    m_toolchange_extra = false;
}

// Setting the retract state from the script.
// Sets current retraction value & restart extra filament amount if retracted > 0.
void Extruder::set_retracted(double retracted, double restart_extra)
{
    if (retracted < -EPSILON)
        throw Luminary::RuntimeError("Custom G-code reports negative z_retracted.");
    if (restart_extra < -EPSILON)
        throw Luminary::RuntimeError("Custom G-code reports negative z_restart_extra.");

    if (retracted > EPSILON)
    {
        m_retracted = retracted;
        m_restart_extra = restart_extra < EPSILON ? 0 : restart_extra;
    }
    else
    {
        m_retracted = 0;
        m_restart_extra = 0;
    }
    // The script states the whole retraction and its extra: earlier moves leave nothing for the next retract() call
    // to settle, and a tool change no longer holds the extra
    m_moves_retracted = false;
    m_toolchange_extra = false;
}

// Used filament volume in mm^3.
double Extruder::extruded_volume() const
{
    return m_config->use_volumetric_e ? m_absolute_E + m_retracted
                                      : this->used_filament() * this->filament_crossection();
}

// Used filament length in mm.
double Extruder::used_filament() const
{
    return m_config->use_volumetric_e ? this->extruded_volume() / this->filament_crossection()
                                      : m_absolute_E + m_retracted;
}

double Extruder::filament_diameter() const
{
    return m_config->filament_diameter.get_at(m_id);
}

double Extruder::filament_density() const
{
    return m_config->filament_density.get_at(m_id);
}

double Extruder::filament_cost() const
{
    return m_config->filament_cost.get_at(m_id);
}

double Extruder::extrusion_multiplier() const
{
    return m_config->extrusion_multiplier.get_at(m_id);
}

// Return a "retract_before_wipe" percentage as a factor clamped to <0, 1>
double Extruder::retract_before_wipe() const
{
    return std::min(1., std::max(0., m_config->retract_before_wipe.get_at(m_id) * 0.01));
}

// A calibration test's length for the layer takes the configuration's place
double Extruder::retract_length() const
{
    return m_retract_length.has_value() ? *m_retract_length : m_config->retract_length.get_at(m_id);
}

// A calibration test's speed for the layer takes the configuration's place, rounded the same way
int Extruder::retract_speed() const
{
    const double speed = m_retract_speed.has_value() ? *m_retract_speed : m_config->retract_speed.get_at(m_id);
    return int(floor(speed + 0.5));
}

int Extruder::deretract_speed() const
{
    int speed = int(floor(m_config->deretract_speed.get_at(m_id) + 0.5));
    return (speed > 0) ? speed : this->retract_speed();
}

double Extruder::retract_restart_extra() const
{
    return m_config->retract_restart_extra.get_at(m_id);
}

double Extruder::retract_length_toolchange() const
{
    return m_config->retract_length_toolchange.get_at(m_id);
}

double Extruder::retract_restart_extra_toolchange() const
{
    return m_config->retract_restart_extra_toolchange.get_at(m_id);
}

void Extruder::set_retract_length(std::optional<double> length)
{
    m_retract_length = length;
}

void Extruder::set_retract_speed(std::optional<double> speed)
{
    m_retract_speed = speed;
}

} // namespace Luminary
