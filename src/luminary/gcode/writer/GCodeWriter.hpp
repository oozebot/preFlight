///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Oleksandra Iushchenko @YuSanka, David Kocík @kocikdav
///|/ Copyright (c) 2016 Chow Loong Jin @hyperair
///|/ Copyright (c) Slic3r 2014 - 2015 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2015 Maksim Derbasov @ntfshard
///|/ Copyright (c) 2015 Alexander Rössler @machinekoder
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string.h>
#include <string>
#include <string_view>
#include <charconv>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <cstring>

#include "luminary/core/Prelude.hpp"
#include "luminary/gcode/extruder/Extruder.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/gcode/filters/CoolingBuffer.hpp"

namespace Luminary
{

class GCodeWriter
{
public:
    GCodeConfig config;
    bool multiple_extruders;

    GCodeWriter()
        : multiple_extruders(false)
        , m_extrusion_axis("E")
        , m_extruder(nullptr)
        , m_single_extruder_multi_material(false)
        , m_last_acceleration(0)
        , m_max_acceleration(0)
        , m_max_travel_acceleration(0)
        , m_last_bed_temperature(0)
        , m_last_bed_temperature_reached(true)
    {
    }
    Extruder *extruder() { return m_extruder; }
    const Extruder *extruder() const { return m_extruder; }

    // Returns empty string for gcfNoExtrusion.
    std::string extrusion_axis() const { return m_extrusion_axis; }
    void apply_print_config(const PrintConfig &print_config);
    // Extruders are expected to be sorted in an increasing order.
    void set_extruders(std::vector<unsigned int> extruder_ids);
    const std::vector<Extruder> &extruders() const { return m_extruders; }
    std::vector<unsigned int> extruder_ids() const
    {
        std::vector<unsigned int> out;
        out.reserve(m_extruders.size());
        for (const Extruder &e : m_extruders)
            out.push_back(e.id());
        return out;
    }
    std::string preamble();
    std::string postamble() const;
    std::string set_temperature(unsigned int temperature, bool wait = false, int tool = -1) const;
    std::string set_bed_temperature(unsigned int temperature, bool wait = false);
    std::string set_pressure_advance(double pa, unsigned int extruder_id = 0) const;
    // The pressure advance as the command of set_pressure_advance writes it, with four decimals
    static std::string pressure_advance_number(double pa);
    std::string set_chamber_temperature(unsigned int temperature, bool wait, bool accurate) const;
    std::string set_print_acceleration(unsigned int acceleration)
    {
        return set_acceleration_internal(Acceleration::Print, acceleration);
    }
    std::string set_travel_acceleration(unsigned int acceleration)
    {
        return set_acceleration_internal(Acceleration::Travel, acceleration);
    }
    // Allows or refuses a travel acceleration on a firmware with one acceleration command for printing and travel.
    // While it is refused, set_travel_acceleration returns nothing there and changes no state. A firmware with a
    // travel command of its own ignores it, and a new writer allows it.
    void allow_shared_travel_acceleration(bool allow) { m_allow_shared_travel_acceleration = allow; }
    // Tells whether a travel's acceleration is in force. It is true on a firmware with one acceleration command while
    // the last acceleration above 0 that was asked for was a travel's, whether it was written or was already in
    // force. It is always false on a firmware with a travel command of its own.
    bool travel_acceleration_in_force() const { return m_travel_acceleration_in_force; }
    std::string reset_e(bool force = false);
    std::string update_progress(unsigned int num, unsigned int tot, bool allow_100 = false) const;
    // return false if this extruder was already selected
    bool need_toolchange(unsigned int extruder_id) const
    {
        return m_extruder == nullptr || m_extruder->id() != extruder_id;
    }
    std::string set_extruder(unsigned int extruder_id)
    {
        return this->need_toolchange(extruder_id) ? this->toolchange(extruder_id) : "";
    }
    // Prefix of the toolchange G-code line, to be used by the CoolingBuffer to separate sections of the G-code
    // printed with the same extruder.
    std::string toolchange_prefix() const;
    std::string toolchange(unsigned int extruder_id);
    std::string set_speed(double F, const std::string_view comment = {},
                          const std::string_view cooling_marker = {}) const;

    /**
     * @brief Return gcode to travel to the specified point.
     * Feed rate is computed based on the vector (to - m_pos).
     * Maintains the internal m_pos position.
     * Movements less than XYZ_EPSILON generate no output.
     *
     * @param to Where to travel to.
     * @param comment Description of the travel purpose.
     */
    std::string travel_to_xyz(const Vec3d &to, const std::string_view comment = {});
    std::string travel_to_xy(const Vec2d &point, const std::string_view comment = {});
    std::string travel_to_z(double z, const std::string_view comment = {});

    std::string travel_to_xy_G2G3IJ(const Vec2d &point, const Vec2d &ij, const bool ccw,
                                    const std::string_view comment = {});

    /**
     * @brief Generate G-Code to travel to the specified point unconditionally.
     * Feed rate is computed based on the vector (to - m_pos).
     * Maintains the internal m_pos position.
     * The distance test XYZ_EPSILON is not performed.
     * @param to The point to travel to.
     * @param comment Description of the travel purpose.
     */
    std::string travel_to_xyz_force(const Vec3d &to, const std::string_view comment = {});
    std::string travel_to_xy_force(const Vec2d &point, const std::string_view comment = {});
    std::string travel_to_z_force(double z, const std::string_view comment = {});

    /**
     * @brief Generate G-Code to move to the specified point while extruding.
     * Maintains the internal m_pos position.
     * The distance test XYZ_EPSILON is not performed.
     * @param point The point to move to.
     * @param dE The E-steps to extrude while moving.
     * @param comment Description of the movement purpose.
     */
    std::string extrude_to_xy(const Vec2d &point, double dE, const std::string_view comment = {});
    std::string extrude_to_xyz(const Vec3d &point, double dE, const std::string_view comment = {});

    std::string extrude_to_xy_G2G3IJ(const Vec2d &point, const Vec2d &ij, const bool ccw, double dE,
                                     const std::string_view comment);

    std::string retract(bool before_wipe = false);
    std::string retract_for_toolchange(bool before_wipe = false);
    std::string unretract();

    // Current position of the printer, in G-code coordinates.
    Vec3d get_position() const { return m_pos; }
    // The lift of a travel or a layer change always comes down again before a custom G-code block starts, so there
    // is no lift to report. Kept for the scripts that read zhop.
    double get_zhop() const { return 0; }
    // Sets the position of the print head after moves the writer did not write, such as the moves of a custom G-code
    // block that reports where it ends.
    void update_position(const Vec3d &new_pos);

    // Returns whether this flavor supports separate print and travel acceleration.
    static bool supports_separate_travel_acceleration(GCodeFlavor flavor);

    // To be called by the CoolingBuffer from another thread.
    static std::string set_fan(const GCodeFlavor gcode_flavor, bool gcode_comments, unsigned int speed);
    // To be called by the main thread. It always emits the G-code, it does not remember the previous state.
    // Keeping the state is left to the CoolingBuffer, which runs asynchronously on another thread.
    std::string set_fan(unsigned int speed) const;

private:
    // Extruders are sorted by their ID, so that binary search is possible.
    std::vector<Extruder> m_extruders;
    std::string m_extrusion_axis;
    bool m_single_extruder_multi_material;
    Extruder *m_extruder;
    unsigned int m_last_acceleration = (unsigned int) (-1);
    unsigned int m_last_travel_acceleration =
        (unsigned int) (-1); // only used for flavors supporting separate print/travel acc
    // Limit for setting the acceleration, to respect the machine limits set for the Marlin firmware.
    // If set to zero, the limit is not in action.
    unsigned int m_max_acceleration;
    unsigned int m_max_travel_acceleration;
    // False while the print writes no travel acceleration on a firmware with one acceleration command
    bool m_allow_shared_travel_acceleration = true;
    // True while the value in force on a firmware with one acceleration command was last asked for by a travel
    bool m_travel_acceleration_in_force = false;

    unsigned int m_last_bed_temperature;
    bool m_last_bed_temperature_reached;
    Vec3d m_pos = Vec3d::Zero();

    // Travel speed override for first layer (mm/s). If > 0, used instead of config.travel_speed.
    double m_travel_speed_override = 0.0;

public:
    // Set travel speed override (mm/s). Set to 0 to clear override and use config value.
    void set_travel_speed_override(double speed) { m_travel_speed_override = speed; }
    // Get effective travel speed (mm/s) - returns override if set, otherwise config value.
    double get_travel_speed() const
    {
        return m_travel_speed_override > 0.0 ? m_travel_speed_override : config.travel_speed.value;
    }

    // True when set_temperature has returned a command since the note was last cleared. A schedule that sweeps the
    // nozzle temperature reads it, so that it can write its own value again after an engine command.
    bool nozzle_temperature_noted() const { return m_nozzle_temperature_noted; }
    void clear_nozzle_temperature_note() const { m_nozzle_temperature_noted = false; }

    // True when set_pressure_advance has returned a command since the note was last cleared. A schedule that sweeps
    // the pressure advance reads it, so that it can write its own value again after an engine command.
    bool pressure_advance_noted() const { return m_pressure_advance_noted; }
    void clear_pressure_advance_note() const { m_pressure_advance_noted = false; }

private:
    mutable bool m_nozzle_temperature_noted = false;
    mutable bool m_pressure_advance_noted = false;

    enum class Acceleration
    {
        Travel,
        Print
    };

    std::string _retract(double length, double restart_extra, bool toolchange, const std::string_view comment);
    std::string set_acceleration_internal(Acceleration type, unsigned int acceleration);
};

// Remove trailing standalone G1-F-only lines from gcode, then append new_line.
// Walks backwards over comments/blanks, deleting any G1 lines that have F but no X/Y/Z/E/I/J.
void inject_feedrate(std::string &gcode, const std::string &new_line);

class GCodeFormatter
{
public:
    GCodeFormatter()
    {
        this->buf_end = buf + buflen;
        this->ptr_err.ptr = this->buf;
    }

    GCodeFormatter(const GCodeFormatter &) = delete;
    GCodeFormatter &operator=(const GCodeFormatter &) = delete;

    // At layer height 0.15mm, extrusion width 0.2mm and filament diameter 1.75mm,
    // the crossection of extrusion is 0.4 * 0.15 = 0.06mm2
    // and the filament crossection is 1.75^2 = 3.063mm2
    // thus the filament moves 3.063 / 0.6 = 51x slower than the XY axes
    // and we need roughly two decimal digits more on extruder than on XY.
    static constexpr const int XYZF_EXPORT_DIGITS = 3;
    static constexpr const int E_EXPORT_DIGITS = 5;

    static constexpr const std::array<double, 10> pow_10{1.,      10.,      100.,      1000.,      10000.,
                                                         100000., 1000000., 10000000., 100000000., 1000000000.};
    static constexpr const std::array<double, 10> pow_10_inv{1. / 1.,         1. / 10.,       1. / 100.,
                                                             1. / 1000.,      1. / 10000.,    1. / 100000.,
                                                             1. / 1000000.,   1. / 10000000., 1. / 100000000.,
                                                             1. / 1000000000.};

    // Compute XYZ_EPSILON based on XYZF_EXPORT_DIGITS
    static constexpr double XYZ_EPSILON = pow_10_inv[XYZF_EXPORT_DIGITS];

    // Quantize doubles to a resolution of the G-code.
    static double quantize(double v, size_t ndigits) { return std::round(v * pow_10[ndigits]) * pow_10_inv[ndigits]; }
    static double quantize_xyzf(double v) { return quantize(v, XYZF_EXPORT_DIGITS); }
    static double quantize_e(double v) { return quantize(v, E_EXPORT_DIGITS); }
    static Vec2d quantize(const Vec2d &pt)
    {
        return {quantize(pt.x(), XYZF_EXPORT_DIGITS), quantize(pt.y(), XYZF_EXPORT_DIGITS)};
    }
    static Vec3d quantize(const Vec3d &pt)
    {
        return {quantize(pt.x(), XYZF_EXPORT_DIGITS), quantize(pt.y(), XYZF_EXPORT_DIGITS),
                quantize(pt.z(), XYZF_EXPORT_DIGITS)};
    }
    static Vec2d quantize(const Vec2f &pt)
    {
        return {quantize(double(pt.x()), XYZF_EXPORT_DIGITS), quantize(double(pt.y()), XYZF_EXPORT_DIGITS)};
    }

    void emit_axis(const char axis, const double v, size_t digits);

    void emit_xy(const Vec2d &point)
    {
        this->emit_axis('X', point.x(), XYZF_EXPORT_DIGITS);
        this->emit_axis('Y', point.y(), XYZF_EXPORT_DIGITS);
    }

    void emit_xyz(const Vec3d &point)
    {
        this->emit_axis('X', point.x(), XYZF_EXPORT_DIGITS);
        this->emit_axis('Y', point.y(), XYZF_EXPORT_DIGITS);
        this->emit_z(point.z());
    }

    void emit_z(const double z) { this->emit_axis('Z', z, XYZF_EXPORT_DIGITS); }

    void emit_ij(const Vec2d &point)
    {
        if (point.x() != 0)
            this->emit_axis('I', point.x(), XYZF_EXPORT_DIGITS);
        if (point.y() != 0)
            this->emit_axis('J', point.y(), XYZF_EXPORT_DIGITS);
    }

    void emit_e(const std::string_view axis, double v)
    {
        const double precision{pow_10_inv[E_EXPORT_DIGITS]};
        if (std::abs(v) < precision)
        {
            v = v < 0 ? -precision : precision;
        }
        if (!axis.empty())
        {
            // not gcfNoExtrusion
            this->emit_axis(axis[0], v, E_EXPORT_DIGITS);
        }
    }

    void emit_f(double speed) { this->emit_axis('F', std::round(speed), XYZF_EXPORT_DIGITS); }

    void emit_string(const std::string_view s)
    {
        // Be aware that std::string_view::data() returns a pointer to a buffer that is not necessarily null-terminated.
        memcpy(ptr_err.ptr, s.data(), s.size());
        ptr_err.ptr += s.size();
    }

    void emit_comment(bool allow_comments, const std::string_view comment)
    {
        if (allow_comments && !comment.empty())
        {
            *ptr_err.ptr++ = ' ';
            *ptr_err.ptr++ = ';';
            *ptr_err.ptr++ = ' ';
            this->emit_string(comment);
        }
    }

    std::string string()
    {
        *ptr_err.ptr++ = '\n';
        return std::string(this->buf, ptr_err.ptr - buf);
    }

protected:
    static constexpr const size_t buflen = 256;
    char buf[buflen];
    char *buf_end;
    std::to_chars_result ptr_err;
};

class GCodeG1Formatter : public GCodeFormatter
{
public:
    GCodeG1Formatter()
    {
        this->buf[0] = 'G';
        this->buf[1] = '1';
        this->ptr_err.ptr += 2;
    }

    GCodeG1Formatter(const GCodeG1Formatter &) = delete;
    GCodeG1Formatter &operator=(const GCodeG1Formatter &) = delete;
};

class GCodeG2G3Formatter : public GCodeFormatter
{
public:
    GCodeG2G3Formatter(bool ccw)
    {
        this->buf[0] = 'G';
        this->buf[1] = ccw ? '3' : '2';
        this->ptr_err.ptr += 2;
    }

    GCodeG2G3Formatter(const GCodeG2G3Formatter &) = delete;
    GCodeG2G3Formatter &operator=(const GCodeG2G3Formatter &) = delete;
};

} /* namespace Luminary */
