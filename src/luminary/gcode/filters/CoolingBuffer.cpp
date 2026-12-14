///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Lukáš Matěna @lukasmatena, Pavel Mikuš @Godrak, Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2016 Alessandro Ranellucci @alranel
///|/
///|/ Copyright (c) Prusa Research 2016 - 2017 Vojtěch Bubník @bubnikv
///|/ Copyright (c) Slic3r 2013 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2016 Chow Loong Jin @hyperair
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <string_view>

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include <system_error>
#include <utility>
#include <cassert>
#include <cfloat>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <set>

#include "luminary/gcode/emit/GCode.hpp"
#include "CoolingBuffer.hpp"
#include "luminary/gcode/extruder/Extruder.hpp"
#include "luminary/gcode/writer/GCodeWriter.hpp"
#include "luminary/toolpath/arc_welder/ArcWelder.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/gcode/interpret/GCodeProcessor.hpp"
#include "luminary/core/Prelude.hpp"

#include <fast_float.h>

namespace Luminary
{

const constexpr float SEGMENT_SPLIT_EPSILON = static_cast<float>(10.0 * GCodeFormatter::XYZ_EPSILON);

CoolingBuffer::CoolingBuffer(GCodeGenerator &gcodegen)
    : m_config(gcodegen.config()), m_toolchange_prefix(gcodegen.writer().toolchange_prefix()), m_current_extruder(0)
{
    m_extrusion_axis = get_extrusion_axis(m_config)[0];
    this->reset(gcodegen.writer().get_position());
    m_machine_limits = GCodeProcessor::resolve_machine_limits(m_config);

    const std::vector<Extruder> &extruders = gcodegen.writer().extruders();
    m_extruder_ids.reserve(extruders.size());
    for (const Extruder &ex : extruders)
    {
        m_num_extruders = std::max(ex.id() + 1, m_num_extruders);
        m_extruder_ids.emplace_back(ex.id());
    }

    init_fan_ramp_estimators();
}

void CoolingBuffer::init_fan_ramp_estimators()
{
    m_fan_ramp_estimators.clear();
    m_fan_ramp_estimators.reserve(m_num_extruders);

    for (unsigned int extruder_id = 0; extruder_id < m_num_extruders; ++extruder_id)
    {
        // Config stores ms, convert to seconds for the estimator
        const float spinup_time = m_config.fan_spinup_time.get_at(extruder_id) / 1000.0f;

        // Get response type and convert to exponent
        // Axial=0.7 (fast), Blower=0.5 (moderate), HighInertia=0.4 (slow)
        float exponent = 0.5f; // Default: blower
        if (!m_config.fan_spinup_response_type.empty())
        {
            FanSpinupResponseType response_type = m_config.fan_spinup_response_type.get_at(extruder_id);
            switch (response_type)
            {
            case FanSpinupResponseType::fsrtAxial:
                exponent = 0.7f;
                break;
            case FanSpinupResponseType::fsrtBlower:
                exponent = 0.5f;
                break;
            case FanSpinupResponseType::fsrtHighInertia:
                exponent = 0.4f;
                break;
            }
        }

        m_fan_ramp_estimators.emplace_back(spinup_time, exponent);
    }
}

// Simplified from GCodeProcessor's time estimation with:
// - Trapezoidal motion profiles (acceleration/cruise/deceleration)
// - Retract/unretract time estimation

class MiniTimeEstimator
{
public:
    // Default acceleration values if not specified in config (mm/s^2)
    static constexpr float DEFAULT_ACCEL = 1500.0f;
    static constexpr float DEFAULT_RETRACT_ACCEL = 1500.0f;
    static constexpr float DEFAULT_TRAVEL_ACCEL = 1500.0f;

    // The accelerations and the Z feedrate come from the limits the time estimator resolved for
    // the flavor, not from the raw profile arrays (empty or hidden under Klipper and RRF).
    MiniTimeEstimator(const PrintConfig &config, const MachineEnvelopeConfig &limits, unsigned int extruder_id)
        : m_print_accel(get_limit_float(limits.machine_max_acceleration_extruding, DEFAULT_ACCEL))
        , m_retract_accel(get_limit_float(limits.machine_max_acceleration_retracting, DEFAULT_RETRACT_ACCEL))
        , m_travel_accel(get_limit_float(limits.machine_max_acceleration_travel, DEFAULT_TRAVEL_ACCEL))
        , m_z_accel(get_limit_float(limits.machine_max_acceleration_z, DEFAULT_ACCEL))
        , m_z_max_feedrate(get_limit_float(limits.machine_max_feedrate_z, 10.0f)) // mm/s, fallback 10 if not set
        , m_retract_length(get_config_float(config.retract_length, extruder_id, 0.0f))
        , m_retract_speed(get_config_float(config.retract_speed, extruder_id, 45.0f)) // mm/s
        , m_deretract_speed(get_config_float(config.deretract_speed, extruder_id, 0.0f))
        , m_retract_lift(get_config_float(config.retract_lift, extruder_id, 0.0f))
        , m_travel_speed(static_cast<float>(config.travel_speed.value)) // mm/s
    {
        // If deretract_speed is 0, use retract_speed
        if (m_deretract_speed <= 0.0f)
            m_deretract_speed = m_retract_speed;
    }

    // Estimate time for a linear move with simplified trapezoidal profile
    // feedrate_mms: feedrate in mm/s (NOT mm/min!)
    // For moves that start and end at cruise speed (typical for sequential moves)
    float estimate_move_time(float length, float feedrate_mms, bool is_travel = false) const
    {
        if (length <= 0.0f || feedrate_mms <= 0.0f)
            return 0.0f;

        // Simple distance/speed calculation
        // For medium complexity, we assume moves are at cruise speed (consecutive moves)
        // The trapezoidal profile matters most for isolated short moves
        float simple_time = length / feedrate_mms;

        // Apply acceleration effects for short moves
        float accel = is_travel ? m_travel_accel : m_print_accel;
        if (accel > 0.0f)
        {
            // Distance needed to accelerate from 0 to feedrate: d = v^2 / (2a)
            float accel_dist = (feedrate_mms * feedrate_mms) / (2.0f * accel);

            // If move is shorter than 2x accel_dist, we can't reach cruise speed
            if (length < 2.0f * accel_dist)
            {
                // Triangular profile: accelerate then decelerate, never reach cruise
                // Time = 2 * sqrt(length / accel)
                simple_time = 2.0f * std::sqrt(length / accel);
            }
            // Otherwise, trapezoidal profile - simple_time is close enough for medium complexity
        }

        return simple_time;
    }

    // Estimate time for a firmware retract (G10) - E-axis only, starts/ends at rest
    float estimate_retract_time() const
    {
        if (m_retract_length <= 0.0f)
            return 0.0f;
        return estimate_e_only_move(m_retract_length, m_retract_speed);
    }

    // Estimate time for a firmware unretract (G11) - E-axis only, starts/ends at rest
    float estimate_unretract_time() const
    {
        if (m_retract_length <= 0.0f)
            return 0.0f;
        return estimate_e_only_move(m_retract_length, m_deretract_speed);
    }

    // Estimate time for Z-lift during retract
    float estimate_zlift_time() const
    {
        if (m_retract_lift <= 0.0f)
            return 0.0f;
        // Use Z max feedrate from config (machine_max_feedrate_z)
        // This respects RepRapFirmware vs other firmware settings
        return estimate_z_move(m_retract_lift, m_z_max_feedrate);
    }

    // Estimate time for Z-only move using Z-specific acceleration
    float estimate_z_move(float length, float feedrate_mms) const
    {
        if (length <= 0.0f || feedrate_mms <= 0.0f)
            return 0.0f;

        float accel = m_z_accel;
        if (accel <= 0.0f)
            accel = DEFAULT_ACCEL;

        // Distance to accelerate from 0 to feedrate: d = v^2 / (2a)
        float accel_dist = (feedrate_mms * feedrate_mms) / (2.0f * accel);

        if (2.0f * accel_dist >= length)
        {
            // Triangle profile - never reaches target feedrate
            return 2.0f * std::sqrt(length / accel);
        }
        else
        {
            // Trapezoidal profile
            float accel_time = feedrate_mms / accel;
            float cruise_dist = length - 2.0f * accel_dist;
            float cruise_time = cruise_dist / feedrate_mms;
            return 2.0f * accel_time + cruise_time;
        }
    }

    // Combined retract time (E retract + Z lift)
    float estimate_full_retract_time() const { return estimate_retract_time() + estimate_zlift_time(); }

    // Combined unretract time (Z lower + E unretract)
    float estimate_full_unretract_time() const { return estimate_zlift_time() + estimate_unretract_time(); }

    // Get travel speed in mm/s
    float travel_speed() const { return m_travel_speed; }

private:
    float m_print_accel;
    float m_retract_accel;
    float m_travel_accel;
    float m_z_accel;
    float m_z_max_feedrate;
    float m_retract_length;
    float m_retract_speed;
    float m_deretract_speed;
    float m_retract_lift;
    float m_travel_speed;

    static float get_config_float(const ConfigOptionFloats &option, unsigned int id, float default_val)
    {
        if (option.values.empty())
        {
            DBG_COUNT("COOLING_TIME_ESTIMATOR_DEFAULT_LIMIT");
            return default_val;
        }
        size_t idx = (id < option.values.size()) ? id : option.values.size() - 1;
        float val = static_cast<float>(option.values[idx]);
        if (val > 0.0f)
            return val;
        DBG_COUNT("COOLING_TIME_ESTIMATOR_DEFAULT_LIMIT");
        return default_val;
    }

    // The machine limits are read from the Normal column. The Stealth column only times the stealth mode estimate.
    static float get_limit_float(const ConfigOptionFloats &option, float default_val)
    {
        return get_config_float(option, 0, default_val);
    }

    // Estimate time for E-only or Z-only move that starts and ends at rest
    // Uses trapezoidal profile
    float estimate_e_only_move(float length, float feedrate_mms) const
    {
        if (length <= 0.0f || feedrate_mms <= 0.0f)
            return 0.0f;

        float accel = m_retract_accel;
        if (accel <= 0.0f)
            accel = DEFAULT_RETRACT_ACCEL;

        // Distance to accelerate from 0 to feedrate: d = v^2 / (2a)
        float accel_dist = (feedrate_mms * feedrate_mms) / (2.0f * accel);

        float time;
        if (length <= 2.0f * accel_dist)
        {
            // Triangular profile: can't reach cruise speed
            // Time = 2 * sqrt(length / accel)
            time = 2.0f * std::sqrt(length / accel);
        }
        else
        {
            // Trapezoidal profile
            float cruise_dist = length - 2.0f * accel_dist;
            float accel_time = feedrate_mms / accel;
            float cruise_time = cruise_dist / feedrate_mms;
            time = 2.0f * accel_time + cruise_time;
        }

        return time;
    }
};

// Move type for enhanced tracking
enum class FanRampMoveType
{
    Extrude,  // G1 with E (printing move)
    Travel,   // G0 or G1 without E
    Wipe,     // Wipe move
    Retract,  // G10 or G1 E-only negative
    Unretract // G11 or G1 E-only positive
};

void CoolingBuffer::reset(const Vec3d &position)
{
    assert(m_current_pos.size() == 5);
    m_current_pos[AxisIdx::X] = float(position.x());
    m_current_pos[AxisIdx::Y] = float(position.y());
    m_current_pos[AxisIdx::Z] = float(position.z());
    m_current_pos[AxisIdx::E] = 0.f;
    m_current_pos[AxisIdx::F] = float(m_config.travel_speed.value);
    m_fan_speed = -1;
    // G-code written around the buffer (start G-code, priming, the travel between sequential objects) is not
    // seen by it, so the ramp's split position starts unknown
    m_ramp_shadow = FanRampShadow{};
}

enum class AdjustableFeatureType : uint32_t
{
    None = 0,
    ExternalPerimeters = 1 << 0,
    FirstInternalPerimeters = 1 << 1,
};

inline AdjustableFeatureType operator|(AdjustableFeatureType a, AdjustableFeatureType b)
{
    return static_cast<AdjustableFeatureType>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline AdjustableFeatureType operator&(AdjustableFeatureType a, AdjustableFeatureType b)
{
    return static_cast<AdjustableFeatureType>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

inline bool operator!(AdjustableFeatureType a)
{
    return static_cast<uint32_t>(a) == 0;
}

// GCodeMoveSegment must be fully defined before CoolingLine because
// std::vector<GCodeMoveSegment> requires a complete type.
// is_arc()/is_ccw() reference CoolingLine::Type, so they are defined after CoolingLine.
struct GCodeMoveSegment
{
    Vec4f position_start = Vec4f::Zero();
    Vec4f position_end = Vec4f::Zero();
    float length = 0.f;

    size_t line_start = 0; // Position in a G-code string.
    size_t line_end = 0;   // Position in a G-code string.

    uint32_t type = 0; // Same flags as CoolingLine::Type.

    Vec2f ij_params = {0.f, 0.f}; // I, J for arcs.

    GCodeMoveSegment(const Vec4f &position_start, const Vec4f &position_end, float length, size_t line_start,
                     size_t line_end, uint32_t type)
        : position_start(position_start)
        , position_end(position_end)
        , length(length)
        , line_start(line_start)
        , line_end(line_end)
        , type(type)
    {
    }

    GCodeMoveSegment(const Vec4f &position_start, const Vec4f &position_end, float length, size_t line_start,
                     size_t line_end, uint32_t type, const Vec2f &ij_params)
        : position_start(position_start)
        , position_end(position_end)
        , length(length)
        , line_start(line_start)
        , line_end(line_end)
        , type(type)
        , ij_params(ij_params)
    {
    }

    bool is_arc() const;
    bool is_ccw() const;
};

struct CoolingLine
{
    enum Type : uint32_t
    {
        TYPE_SET_TOOL = 1 << 0,
        TYPE_EXTRUDE_END = 1 << 1,
        TYPE_BRIDGE_FAN_START = 1 << 2,
        TYPE_BRIDGE_FAN_END = 1 << 3,
        TYPE_G0 = 1 << 4,
        TYPE_G1 = 1 << 5,
        // G2 or G3: Arc interpolation
        TYPE_G2G3 = 1 << 6,
        TYPE_ADJUSTABLE = 1 << 7,
        TYPE_EXTERNAL_PERIMETER = 1 << 8,
        // Arc interpolation, counter-clockwise.
        TYPE_G2G3_CCW = 1 << 9,
        // Arc interpolation, arc defined by IJ (offset of arc center from its start position).
        TYPE_G2G3_IJ = 1 << 10,
        // Arc interpolation, arc defined by R (arc radius, positive - smaller, negative - larger).
        TYPE_G2G3_R = 1 << 11,
        // The line sets a feedrate.
        TYPE_HAS_F = 1 << 12,
        TYPE_WIPE = 1 << 13,
        TYPE_G4 = 1 << 14,
        TYPE_G92 = 1 << 15,
        // Would be TYPE_ADJUSTABLE, but the block of G-code lines has zero extrusion length, thus the block
        // cannot have its speed adjusted. This should not happen (sic!).
        TYPE_ADJUSTABLE_EMPTY = 1 << 16,
        // Custom fan speed (introduced for overhang fan speed)
        TYPE_SET_FAN_SPEED = 1 << 17,
        // Reset fan speed back to speed calculate by the CoolingBuffer.
        TYPE_RESET_FAN_SPEED = 1 << 18,
        TYPE_INTERNAL_PERIMETER = 1 << 19,
        TYPE_FIRST_INTERNAL_PERIMETER = 1 << 20,
        // Set with TYPE_BRIDGE_FAN_START when the region is an external overhang perimeter.
        TYPE_BRIDGE_FAN_START_EXTERNAL = 1 << 21,
    };

    CoolingLine(unsigned int type, size_t line_start, size_t line_end)
        : type(type)
        , line_start(line_start)
        , line_end(line_end)
        , adjustable_length(0.f)
        , non_adjustable_length(0.f)
        , feedrate(0.f)
        , feedrate_original(0.f)
        , adjustable_time(0.f)
        , adjustable_time_max(0.f)
        , non_adjustable_time(0.f)
        , slowdown(false)
    {
    }

    bool adjustable(AdjustableFeatureType additional_slowdown_features) const
    {
        if (!(this->type & TYPE_ADJUSTABLE) || this->adjustable_length <= 0.f ||
            this->adjustable_time >= this->adjustable_time_max)
        {
            return false;
        }

        if (this->type & TYPE_EXTERNAL_PERIMETER)
        {
            return (additional_slowdown_features & AdjustableFeatureType::ExternalPerimeters) !=
                   AdjustableFeatureType::None;
        }

        if (this->type & TYPE_FIRST_INTERNAL_PERIMETER)
        {
            return (additional_slowdown_features & AdjustableFeatureType::FirstInternalPerimeters) !=
                   AdjustableFeatureType::None;
        }

        return true;
    }

    bool adjustable() const
    {
        return (this->type & TYPE_ADJUSTABLE) && this->adjustable_length > 0. &&
               this->adjustable_time < this->adjustable_time_max;
    }

    size_t type;
    // Start of this line at the G-code snippet.
    size_t line_start;
    // End of this line at the G-code snippet.
    size_t line_end;
    // XY Euclidian length of the adjustable part of this segment.
    float adjustable_length;
    // XY Euclidian length of the non-adjustable part of this segment (for ConsistentSurface logic).
    float non_adjustable_length;
    // Current feedrate, possibly adjusted.
    float feedrate;
    // Original unchanged feedrate.
    float feedrate_original;
    // Current duration of the adjustable part of this segment.
    float adjustable_time;
    // Current duration of the non-adjustable part of this segment (for ConsistentSurface logic).
    float non_adjustable_time;
    // Maximum duration of the adjustable part of this segment.
    float adjustable_time_max;
    // Requested fan speed
    int fan_speed;
    // If marked with the "slowdown" flag, the line has been slowed down.
    bool slowdown;
    // Set only for external and internal perimeters. The external perimeter has value 0, the first internal perimeter has 1, and so on.
    std::optional<uint16_t> perimeter_index;

    // Individual G-code segments within this CoolingLine block (for EXTRUDE_SET_SPEED blocks).
    std::vector<GCodeMoveSegment> move_segments;

    inline float time() const { return this->adjustable_time + this->non_adjustable_time; }

    inline float length() const { return this->adjustable_length + this->non_adjustable_length; }

    inline float time_max() const { return this->adjustable_time_max + this->non_adjustable_time; }
};

// Deferred definitions: they need the CoolingLine::Type enum.
inline bool GCodeMoveSegment::is_arc() const
{
    return (type & CoolingLine::TYPE_G2G3) != 0;
}
inline bool GCodeMoveSegment::is_ccw() const
{
    return (type & CoolingLine::TYPE_G2G3_CCW) != 0;
}

// Internal linkage: no other translation unit names it.
static std::string emit_feedrate(const float feedrate)
{
    GCodeG1Formatter feedrate_formatter;
    feedrate_formatter.emit_f(std::floor(60. * feedrate + 0.5));

    return feedrate_formatter.string();
}

static std::string emit_extrusion(const Vec4f &position_start, const Vec4f &position_end,
                                  const bool use_relative_e_distances)
{
    GCodeG1Formatter extrusion_formatter;
    for (int axis_idx = 0; axis_idx < 3; ++axis_idx)
    {
        if (position_start[axis_idx] != position_end[axis_idx])
        {
            extrusion_formatter.emit_axis(char('X' + axis_idx), position_end[axis_idx],
                                          GCodeFormatter::XYZF_EXPORT_DIGITS);
        }
    }

    if (position_start[3] != position_end[3])
    {
        extrusion_formatter.emit_axis('E',
                                      use_relative_e_distances ? (position_end[3] - position_start[3])
                                                               : position_end[3],
                                      GCodeFormatter::E_EXPORT_DIGITS);
    }

    return extrusion_formatter.string();
}

static std::string emit_arc(const Vec4f &position_start, const Vec4f &position_end, const Vec2f &ij_params,
                            const bool is_ccw, const bool use_relative_e_distances)
{
    GCodeG2G3Formatter arc_formatter(is_ccw);

    for (int axis_idx = 0; axis_idx < 3; ++axis_idx)
    {
        if (position_start[axis_idx] != position_end[axis_idx])
        {
            arc_formatter.emit_axis(char('X' + axis_idx), position_end[axis_idx], GCodeFormatter::XYZF_EXPORT_DIGITS);
        }
    }

    arc_formatter.emit_axis('I', ij_params.x(), GCodeFormatter::XYZF_EXPORT_DIGITS);
    arc_formatter.emit_axis('J', ij_params.y(), GCodeFormatter::XYZF_EXPORT_DIGITS);

    if (position_start[3] != position_end[3])
    {
        arc_formatter.emit_axis('E', use_relative_e_distances ? (position_end[3] - position_start[3]) : position_end[3],
                                GCodeFormatter::E_EXPORT_DIGITS);
    }

    return arc_formatter.string();
}

static std::pair<std::string, std::string> split_linear_segment(const GCodeMoveSegment &segment,
                                                                const float split_at_length,
                                                                const bool use_relative_e_distances)
{
    assert(segment.length > 0.f && !segment.is_arc());

    const float t = std::clamp(split_at_length / segment.length, 0.f, 1.f);
    const Vec4f position_middle = Luminary::lerp(segment.position_start, segment.position_end, t);

    return {emit_extrusion(segment.position_start, position_middle, use_relative_e_distances),
            emit_extrusion(position_middle, segment.position_end, use_relative_e_distances)};
}

static std::pair<std::string, std::string> split_arc_segment(const GCodeMoveSegment &segment,
                                                             const float split_at_length,
                                                             const bool use_relative_e_distances)
{
    assert(segment.length > 0.f && segment.is_arc() && (segment.type & CoolingLine::TYPE_G2G3_IJ));

    const Vec2f position_start = segment.position_start.head<2>();
    const Vec2f position_end = segment.position_end.head<2>();
    const Vec2f arc_center = position_start + segment.ij_params;

    const Vec2f position_middle = Geometry::ArcWelder::arc_point_at_distance(position_start, position_end, arc_center,
                                                                             segment.is_ccw(), split_at_length);
    const float arc_length_val = Geometry::ArcWelder::arc_length(position_start, position_end, arc_center,
                                                                 segment.is_ccw());
    const float t = std::clamp(split_at_length / arc_length_val, 0.f, 1.f);

    const Vec4f position_middle_4d = Vec4f(position_middle.x(), position_middle.y(),
                                           Luminary::lerp(segment.position_start.z(), segment.position_end.z(), t),
                                           Luminary::lerp(segment.position_start.w(), segment.position_end.w(), t));

    const std::string first_part_gcode = emit_arc(segment.position_start, position_middle_4d, segment.ij_params,
                                                  segment.is_ccw(), use_relative_e_distances);

    const Vec2f second_part_ij = arc_center - position_middle;
    const std::string second_part_gcode = emit_arc(position_middle_4d, segment.position_end, second_part_ij,
                                                   segment.is_ccw(), use_relative_e_distances);

    return {first_part_gcode, second_part_gcode};
}

// Calculate the required per extruder time stretches.
struct PerExtruderAdjustments
{
    // Calculate the total elapsed time per this extruder, adjusted for the slowdown.
    float elapsed_time_total() const
    {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
        {
            time_total += line.time();
        }

        return time_total;
    }

    // Calculate the total elapsed time when slowing down
    // to the minimum extrusion feed rate defined for the current material.
    float maximum_time_after_slowdown(const AdjustableFeatureType additional_slowdown_features) const
    {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
        {
            if (line.adjustable(additional_slowdown_features))
            {
                if (line.time_max() == FLT_MAX)
                    return FLT_MAX;
                else
                    time_total += line.time_max();
            }
            else
                time_total += line.time();
        }

        return time_total;
    }

    // Calculate the adjustable part of the total time.
    float adjustable_time(const AdjustableFeatureType additional_slowdown_features) const
    {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
        {
            if (line.adjustable(additional_slowdown_features))
                time_total += line.adjustable_time;
        }

        return time_total;
    }

    // Calculate the non-adjustable part of the total time.
    float non_adjustable_time(const AdjustableFeatureType additional_slowdown_features) const
    {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
        {
            if (line.adjustable(additional_slowdown_features))
            {
                time_total += line.non_adjustable_time;
            }
            else
            {
                time_total += line.time();
            }
        }

        return time_total;
    }

    // Slow down the adjustable extrusions to the minimum feedrate allowed for the current extruder material.
    // Used by both proportional and non-proportional slow down.
    float slowdown_to_minimum_feedrate(const AdjustableFeatureType additional_slowdown_features)
    {
        float time_total = 0.f;
        for (CoolingLine &line : lines)
        {
            if (line.adjustable(additional_slowdown_features))
            {
                assert(line.time_max() >= 0.f && line.time_max() < FLT_MAX);
                line.slowdown = true;
                line.adjustable_time = line.adjustable_time_max;
                assert(line.time() > 0);
                line.feedrate = line.adjustable_length / line.adjustable_time;
            }

            time_total += line.time();
        }

        return time_total;
    }

    // Slow down each adjustable G-code line proportionally by a factor.
    // Used by the proportional slow down.
    float slow_down_proportional(const float factor, const AdjustableFeatureType additional_slowdown_features)
    {
        assert(factor >= 1.f);
        float time_total = 0.f;
        for (CoolingLine &line : lines)
        {
            if (line.adjustable(additional_slowdown_features))
            {
                line.slowdown = true;
                line.adjustable_time = std::min(line.adjustable_time_max, line.adjustable_time * factor);
                assert(line.time() > 0);
                line.feedrate = line.adjustable_length / line.adjustable_time;
            }

            time_total += line.time();
        }

        return time_total;
    }

    // Sort the lines, adjustable first, higher feedrate first.
    // Used by non-proportional slow down.
    void sort_lines_by_decreasing_feedrate()
    {
        // Sorted on first use by a solver that needs the adjustable prefix; a layer whose
        // extruders never reach that solver keeps its lines in parse order.
        if (lines_sorted)
            return;
        lines_sorted = true;
        std::sort(lines.begin(), lines.end(),
                  [](const CoolingLine &l1, const CoolingLine &l2)
                  {
                      bool adj1 = l1.adjustable();
                      bool adj2 = l2.adjustable();
                      return (adj1 == adj2) ? l1.feedrate > l2.feedrate : adj1;
                  });
        for (n_lines_adjustable = 0; n_lines_adjustable < lines.size() && this->lines[n_lines_adjustable].adjustable();
             ++n_lines_adjustable)
            ;

        time_non_adjustable = 0.f;
        for (size_t i = n_lines_adjustable; i < lines.size(); ++i)
            time_non_adjustable += lines[i].time();
    }

    // Calculate the maximum time stretch when slowing down to min_feedrate.
    // Slowdown to min_feedrate shall be allowed for this extruder's material.
    // Used by non-proportional slow down.
    float time_stretch_when_slowing_down_to_feedrate(float min_feedrate,
                                                     const AdjustableFeatureType additional_slowdown_features) const
    {
        float time_stretch = 0.f;
        assert(this->min_print_speed < min_feedrate + EPSILON);
        for (size_t i = 0; i < n_lines_adjustable; ++i)
        {
            const CoolingLine &line = lines[i];
            if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate)
            {
                assert(min_feedrate > 0);
                time_stretch += line.adjustable_time * (line.feedrate / min_feedrate - 1.f);
            }
        }

        return time_stretch;
    }

    // Slow down all adjustable lines down to min_feedrate.
    // Slowdown to min_feedrate shall be allowed for this extruder's material.
    // Used by non-proportional slow down.
    void slow_down_to_feedrate(float min_feedrate, const AdjustableFeatureType additional_slowdown_features)
    {
        assert(this->min_print_speed < min_feedrate + EPSILON);
        for (size_t i = 0; i < n_lines_adjustable; ++i)
        {
            CoolingLine &line = lines[i];
            if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate)
            {
                assert(min_feedrate > 0);
                line.adjustable_time *= std::max(1.f, line.feedrate / min_feedrate);
                line.feedrate = min_feedrate;
                line.slowdown = true;
            }
        }
    }

    // Extruder, for which the G-code will be adjusted.
    unsigned int extruder_id = 0;
    // Is the cooling slow down logic enabled for this extruder's material?
    bool cooling_slow_down_enabled = false;
    CoolingSlowdownLogicType cooling_slowdown_logic = CoolingSlowdownLogicType::UniformCooling;
    // Slow down the print down to min_print_speed if the total layer time is below slowdown_below_layer_time.
    float slowdown_below_layer_time = 0.f;
    // Minimum print speed allowed for this extruder.
    float min_print_speed = 0.f;
    // If true, external perimeters are exempt from cooling slowdown.
    bool dont_slow_down_outer_wall = false;

    // Parsed lines.
    std::vector<CoolingLine> lines;
    // The following two values are set by sort_lines_by_decreasing_feedrate():
    // Number of adjustable lines, at the start of lines.
    size_t n_lines_adjustable = 0;
    bool lines_sorted = false;
    // Whether the parse keeps the per-move segments of adjustable blocks; only the
    // ConsistentSurface logic splits blocks and reads them.
    bool capture_move_segments = true;
    // Non-adjustable time of lines starting with n_lines_adjustable.
    float time_non_adjustable = 0;
    // Current total time for this extruder.
    float time_total = 0;
    // Maximum time for this extruder, when the maximum slow down is applied.
    float time_maximum = 0;

    // Temporaries for processing the slow down. Both thresholds go from 0 to n_lines_adjustable.
    size_t idx_line_begin = 0;
    size_t idx_line_end = 0;

    // Create non-adjustable segments that should not be slowed down into CoolingLine (for ConsistentSurface logic).
    void create_non_adjustable_segments(const float non_adjustable_length)
    {
        if (non_adjustable_length <= 0.f)
        {
            return;
        }

        // Accumulate length from the end, only for adjustable segments that are NOT external or
        // first internal perimeters
        float accumulated_length = 0.f;
        for (auto it = this->lines.rbegin(); it != this->lines.rend() && accumulated_length < non_adjustable_length;
             ++it)
        {
            CoolingLine &line = *it;
            assert(line.feedrate == line.feedrate_original);

            // Only consider adjustable lines that are not external or first internal perimeters
            if (line.adjustable(AdjustableFeatureType::None))
            {
                const float remaining_non_adjustable_length = non_adjustable_length - accumulated_length;
                if (line.adjustable_length <= remaining_non_adjustable_length)
                {
                    accumulated_length += line.adjustable_length;
                    line.non_adjustable_length += line.adjustable_length;
                    line.adjustable_length = 0.f;

                    line.adjustable_time = 0.f;
                    line.non_adjustable_time = line.non_adjustable_length / line.feedrate;
                    line.adjustable_time_max = 0.f;
                }
                else
                {
                    accumulated_length = non_adjustable_length;
                    line.non_adjustable_length += remaining_non_adjustable_length;
                    line.adjustable_length -= remaining_non_adjustable_length;

                    line.adjustable_time = line.adjustable_length / line.feedrate;
                    line.non_adjustable_time = line.non_adjustable_length / line.feedrate;
                    line.adjustable_time_max = line.adjustable_time_max == FLT_MAX
                                                   ? FLT_MAX
                                                   : std::max(line.adjustable_time,
                                                              line.adjustable_length / this->min_print_speed);
                    break;
                }
            }
        }
    }
};

// Calculate a new feedrate when slowing down by time_stretch for segments faster than min_feedrate.
// Used by non-proportional slow down. Internal linkage: no other translation unit names it.
static float new_feedrate_to_reach_time_stretch(std::vector<PerExtruderAdjustments *>::const_iterator it_begin,
                                                std::vector<PerExtruderAdjustments *>::const_iterator it_end,
                                                float min_feedrate, float time_stretch,
                                                const AdjustableFeatureType additional_slowdown_features,
                                                size_t max_iter = 20)
{
    float new_feedrate = min_feedrate;
    for (size_t iter = 0; iter < max_iter; ++iter)
    {
        float nomin = 0;
        float denom = time_stretch;
        for (auto it = it_begin; it != it_end; ++it)
        {
            assert((*it)->min_print_speed < min_feedrate + EPSILON);
            for (size_t i = 0; i < (*it)->n_lines_adjustable; ++i)
            {
                const CoolingLine &line = (*it)->lines[i];
                if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate)
                {
                    nomin += line.adjustable_time * line.feedrate;
                    denom += line.adjustable_time;
                }
            }
        }

        // Handle cases when all lines have feedrate below or equal to min_feedrate
        // or when the accumulated sum of time is a very small number.
        assert(denom > 0);
        if (nomin <= 0 || denom <= EPSILON)
            return min_feedrate;

        new_feedrate = nomin / denom;
        assert(new_feedrate > min_feedrate - EPSILON);
        if (new_feedrate < min_feedrate + EPSILON)
            goto finished;

        for (auto it = it_begin; it != it_end; ++it)
            for (size_t i = 0; i < (*it)->n_lines_adjustable; ++i)
            {
                const CoolingLine &line = (*it)->lines[i];
                if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate &&
                    line.feedrate < new_feedrate)
                    // Some of the line segments taken into account in the calculation of nomin / denom are now slower than new_feedrate,
                    // which makes the new_feedrate lower than it should be.
                    // Re-run the calculation with a new min_feedrate limit, so that the segments with current feedrate lower than new_feedrate
                    // are not taken into account.
                    goto not_finished_yet;
            }
        goto finished;
    not_finished_yet:
        min_feedrate = new_feedrate;
    }
    // Failed to find the new feedrate for the time_stretch.

finished:
    // Test whether the time_stretch was achieved.
#ifndef NDEBUG
{
    float time_stretch_final = 0.f;
    for (auto it = it_begin; it != it_end; ++it)
        time_stretch_final += (*it)->time_stretch_when_slowing_down_to_feedrate(new_feedrate,
                                                                                additional_slowdown_features);
    assert(std::abs(time_stretch - time_stretch_final) < EPSILON);
}
#endif /* NDEBUG */

    return new_feedrate;
}

std::string CoolingBuffer::process_layer(std::string &&gcode, size_t layer_id, bool flush)
{
    // Cache the input G-code.
    if (m_gcode.empty())
        m_gcode = std::move(gcode);
    else
        m_gcode += gcode;

    std::string out;
    if (flush)
    {
        // This is either an object layer or the very last print layer. Calculate cool down over the collected support layers
        // and one object layer.
        std::vector<PerExtruderAdjustments> per_extruder_adjustments = this->parse_layer_gcode(m_gcode, m_current_pos);
        float layer_time_stretched = this->calculate_layer_slowdown(per_extruder_adjustments);
        out = this->apply_layer_cooldown(m_gcode, layer_id, layer_time_stretched, per_extruder_adjustments);
        m_gcode.clear();
    }
    return out;
}

// Parse the layer G-code for the moves, which could be adjusted.
// Return the list of parsed lines, bucketed by an extruder.
std::vector<PerExtruderAdjustments> CoolingBuffer::parse_layer_gcode(const std::string &gcode,
                                                                     std::array<float, 5> &current_pos) const
{
    std::vector<PerExtruderAdjustments> per_extruder_adjustments(m_extruder_ids.size());
    std::vector<size_t> map_extruder_to_per_extruder_adjustment(m_num_extruders, 0);
    for (size_t i = 0; i < m_extruder_ids.size(); ++i)
    {
        PerExtruderAdjustments &adj = per_extruder_adjustments[i];
        unsigned int extruder_id = m_extruder_ids[i];
        adj.extruder_id = extruder_id;
        adj.cooling_slow_down_enabled = m_config.cooling.get_at(extruder_id);
        adj.cooling_slowdown_logic = m_config.cooling_slowdown_logic.get_at(extruder_id);
        adj.capture_move_segments = adj.cooling_slowdown_logic == CoolingSlowdownLogicType::ConsistentSurface &&
                                    m_config.cooling_perimeter_transition_distance.get_at(extruder_id) >= 0.;
        adj.slowdown_below_layer_time = float(m_config.slowdown_below_layer_time.get_at(extruder_id));
        adj.min_print_speed = float(m_config.min_print_speed.get_at(extruder_id));
        adj.dont_slow_down_outer_wall = m_config.dont_slow_down_outer_wall.get_at(extruder_id);
        map_extruder_to_per_extruder_adjustment[extruder_id] = i;
    }

    unsigned int current_extruder = m_current_extruder;
    PerExtruderAdjustments *adjustment =
        &per_extruder_adjustments[map_extruder_to_per_extruder_adjustment[current_extruder]];
    const char *line_start = gcode.c_str();
    const char *line_end = line_start;
    const char extrusion_axis = get_extrusion_axis(m_config)[0];
    // Index of an existing CoolingLine of the current adjustment, which holds the feedrate setting command
    // for a sequence of extrusion moves.
    size_t active_speed_modifier = size_t(-1);

    std::array<float, AxisIdx::Count> new_pos;
    for (; *line_start != 0; line_start = line_end)
    {
        while (*line_end != '\n' && *line_end != 0)
            ++line_end;
        // sline will not contain the trailing '\n'.
        std::string_view sline(line_start, line_end - line_start);
        // CoolingLine will contain the trailing '\n'.
        if (*line_end == '\n')
            ++line_end;
        CoolingLine line(0, line_start - gcode.c_str(), line_end - gcode.c_str());
        if (boost::starts_with(sline, "G0 "))
            line.type = CoolingLine::TYPE_G0;
        else if (boost::starts_with(sline, "G1 "))
            line.type = CoolingLine::TYPE_G1;
        else if (boost::starts_with(sline, "G2 "))
            // Arc, clockwise.
            line.type = CoolingLine::TYPE_G2G3;
        else if (boost::starts_with(sline, "G3 "))
            // Arc, counter-clockwise.
            line.type = CoolingLine::TYPE_G2G3 | CoolingLine::TYPE_G2G3_CCW;
        else if (boost::starts_with(sline, "G92 "))
            line.type = CoolingLine::TYPE_G92;
        if (line.type)
        {
            // G0, G1, G2, G3 or G92
            // Initialize current_pos from new_pos, set IJKR to zero.
            std::fill(std::copy(std::begin(current_pos), std::end(current_pos), std::begin(new_pos)), std::end(new_pos),
                      0.f);
            // Parse the G-code line.
            for (auto c = sline.begin() + 3;;)
            {
                // Skip whitespaces.
                for (; c != sline.end() && (*c == ' ' || *c == '\t'); ++c)
                    ;
                if (c == sline.end() || *c == ';')
                    break;

                // Parse the axis.
                size_t axis = (*c >= 'X' && *c <= 'Z')   ? (*c - 'X')
                              : (*c == extrusion_axis)   ? AxisIdx::E
                              : (*c == 'F')              ? AxisIdx::F
                              : (*c >= 'I' && *c <= 'K') ? int(AxisIdx::I) + (*c - 'I')
                              : (*c == 'R')              ? AxisIdx::R
                                                         : size_t(-1);
                if (axis != size_t(-1))
                {
                    //auto [pend, ec] =
                    fast_float::from_chars(&*(++c), sline.data() + sline.size(), new_pos[axis]);
                    if (axis == AxisIdx::F)
                    {
                        // Convert mm/min to mm/sec.
                        new_pos[AxisIdx::F] /= 60.f;
                        if ((line.type & CoolingLine::TYPE_G92) == 0)
                            // This is G0 or G1 line and it sets the feedrate. This mark is used for reducing the duplicate F calls.
                            line.type |= CoolingLine::TYPE_HAS_F;
                    }
                    else if (axis >= AxisIdx::I && axis <= AxisIdx::J)
                        line.type |= CoolingLine::TYPE_G2G3_IJ;
                    else if (axis == AxisIdx::R)
                        line.type |= CoolingLine::TYPE_G2G3_R;
                }
                // Skip this word.
                for (; c != sline.end() && *c != ' ' && *c != '\t'; ++c)
                    ;
            }
            // If G2 or G3, then either center of the arc or radius has to be defined.
            assert(!(line.type & CoolingLine::TYPE_G2G3) ||
                   (line.type & (CoolingLine::TYPE_G2G3_IJ | CoolingLine::TYPE_G2G3_R)));
            // Arc is defined either by IJ or by R, not by both.
            assert(!((line.type & CoolingLine::TYPE_G2G3_IJ) && (line.type & CoolingLine::TYPE_G2G3_R)));
            bool external_perimeter = boost::contains(sline, ";_EXTERNAL_PERIMETER");
            bool wipe = boost::contains(sline, ";_WIPE");
            auto internal_perimeter_it_range = boost::find_last(sline, ";_INTERNAL_PERIMETER");
            if (external_perimeter)
            {
                line.type |= CoolingLine::TYPE_EXTERNAL_PERIMETER;
                line.perimeter_index = 0;
            }
            else if (!internal_perimeter_it_range.empty())
            {
                uint16_t perimetr_index = 0;
                const char *start_ptr = sline.data() + std::distance(sline.begin(), internal_perimeter_it_range.end());
                const char *end_ptr = sline.data() + sline.size();
                const auto res = std::from_chars(start_ptr, end_ptr, perimetr_index);
                if (res.ec == std::errc())
                {
                    line.type |= perimetr_index == 1 ? CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER
                                                     : CoolingLine::TYPE_INTERNAL_PERIMETER;
                    line.perimeter_index = perimetr_index;
                }
            }

            if (wipe)
                line.type |= CoolingLine::TYPE_WIPE;
            if (boost::contains(sline, ";_EXTRUDE_SET_SPEED") && !wipe)
            {
                // Skip marking external perimeters as adjustable when dont_slow_down_outer_wall is set
                if (!(external_perimeter && adjustment->dont_slow_down_outer_wall))
                {
                    line.type |= CoolingLine::TYPE_ADJUSTABLE;
                    active_speed_modifier = adjustment->lines.size();
                }
            }
            if ((line.type & CoolingLine::TYPE_G92) == 0)
            {
                // G0, G1, G2, G3. Calculate the duration.
                assert((line.type & CoolingLine::TYPE_G0) != 0 + (line.type & CoolingLine::TYPE_G1) !=
                       0 + (line.type & CoolingLine::TYPE_G2G3) != 0 == 1);
                if (m_config.use_relative_e_distances.value)
                    // Reset extruder accumulator.
                    current_pos[AxisIdx::E] = 0.f;
                float dif[4];
                for (size_t i = 0; i < 4; ++i)
                    dif[i] = new_pos[i] - current_pos[i];
                float dxy2;
                if (line.type & CoolingLine::TYPE_G2G3)
                {
                    // Measure arc length.
                    if (line.type & CoolingLine::TYPE_G2G3_IJ)
                    {
                        dxy2 = sqr(
                            Geometry::ArcWelder::arc_length(Vec2d(current_pos[AxisIdx::X], current_pos[AxisIdx::Y]),
                                                            Vec2d(new_pos[AxisIdx::X], new_pos[AxisIdx::Y]),
                                                            Vec2d(current_pos[AxisIdx::X] + new_pos[AxisIdx::I],
                                                                  current_pos[AxisIdx::Y] + new_pos[AxisIdx::J]),
                                                            line.type & CoolingLine::TYPE_G2G3_CCW));
                    }
                    else if (line.type & CoolingLine::TYPE_G2G3_R)
                    {
                        dxy2 = sqr(
                            Geometry::ArcWelder::arc_length(Vec2d(current_pos[AxisIdx::X], current_pos[AxisIdx::Y]),
                                                            Vec2d(new_pos[AxisIdx::X], new_pos[AxisIdx::Y]),
                                                            double(new_pos[AxisIdx::R])));
                    }
                    else
                        dxy2 = 0;
                }
                else
                    dxy2 = sqr(dif[AxisIdx::X]) + sqr(dif[AxisIdx::Y]);

                const bool is_adjustable = (line.type & CoolingLine::TYPE_ADJUSTABLE) ||
                                           active_speed_modifier != size_t(-1);
                float dxyz2 = dxy2 + sqr(dif[AxisIdx::Z]);
                if (dxyz2 > 0.f)
                {
                    // Movement in xyz, calculate time from the xyz Euclidian distance.
                    if (is_adjustable)
                    {
                        line.adjustable_length = sqrt(dxyz2);
                        line.non_adjustable_length = 0.f;
                    }
                    else
                    {
                        line.adjustable_length = 0.f;
                        line.non_adjustable_length = sqrt(dxyz2);
                    }
                }
                else if (std::abs(dif[AxisIdx::E]) > 0.f)
                {
                    // Movement in the extruder axis.
                    if (is_adjustable)
                    {
                        line.adjustable_length = std::abs(dif[AxisIdx::E]);
                        line.non_adjustable_length = 0.f;
                    }
                    else
                    {
                        line.adjustable_length = 0.f;
                        line.non_adjustable_length = std::abs(dif[AxisIdx::E]);
                    }
                }

                line.feedrate = new_pos[AxisIdx::F];
                line.feedrate_original = new_pos[AxisIdx::F];

                assert((line.type & CoolingLine::TYPE_ADJUSTABLE) == 0 || line.feedrate > 0.f);
                if (line.length() > 0)
                {
                    assert(line.feedrate > 0);
                    if (is_adjustable)
                    {
                        line.adjustable_time = line.length() / line.feedrate;
                        line.non_adjustable_time = 0.f;
                    }
                    else
                    {
                        line.adjustable_time = 0.f;
                        line.non_adjustable_time = line.length() / line.feedrate;
                    }

                    assert(line.time() > 0);
                }

                if (is_adjustable)
                {
                    assert(adjustment->min_print_speed >= 0);
                    line.adjustable_time_max = (adjustment->min_print_speed == 0.f)
                                                   ? FLT_MAX
                                                   : std::max(line.time(), line.length() / adjustment->min_print_speed);
                }
                else
                {
                    line.adjustable_time_max = 0.f;
                }

                if (active_speed_modifier < adjustment->lines.size() &&
                    (line.type & (CoolingLine::TYPE_G1 | CoolingLine::TYPE_G2G3)))
                {
                    // Inside the ";_EXTRUDE_SET_SPEED" blocks, there must not be a G1 Fxx entry.
                    assert((line.type & CoolingLine::TYPE_HAS_F) == 0);
                    CoolingLine &sm = adjustment->lines[active_speed_modifier];

                    assert(sm.feedrate > 0.f);
                    sm.adjustable_length += line.adjustable_length;
                    sm.adjustable_time += line.adjustable_time;
                    if (sm.adjustable_time_max != FLT_MAX)
                    {
                        if (line.adjustable_time_max == FLT_MAX)
                            sm.adjustable_time_max = FLT_MAX;
                        else
                            sm.adjustable_time_max += line.adjustable_time_max;
                    }

                    const Vec4f current_pos_v = Vec4f(current_pos[AxisIdx::X], current_pos[AxisIdx::Y],
                                                      current_pos[AxisIdx::Z], current_pos[AxisIdx::E]);
                    const Vec4f new_pos_v = Vec4f(new_pos[AxisIdx::X], new_pos[AxisIdx::Y], new_pos[AxisIdx::Z],
                                                  new_pos[AxisIdx::E]);

                    if (!adjustment->capture_move_segments)
                    {
                        // Nothing splits this extruder's blocks, so the segments are never read.
                    }
                    else if (line.type & CoolingLine::TYPE_G2G3_IJ)
                    {
                        sm.move_segments.emplace_back(current_pos_v, new_pos_v, line.length(), line.line_start,
                                                      line.line_end, line.type,
                                                      Vec2f(new_pos[AxisIdx::I], new_pos[AxisIdx::J]));
                    }
                    else
                    {
                        assert(line.type & CoolingLine::TYPE_G1);
                        sm.move_segments.emplace_back(current_pos_v, new_pos_v, line.length(), line.line_start,
                                                      line.line_end, line.type);
                    }

                    // Don't store this line.
                    line.type = 0;
                }
            }

            std::copy(std::begin(new_pos), std::begin(new_pos) + 5, std::begin(current_pos));
            if (m_config.use_relative_e_distances.value)
            {
                // Reset extruder accumulator.
                current_pos[AxisIdx::E] = 0.f;
            }
        }
        else if (boost::starts_with(sline, ";_EXTRUDE_END"))
        {
            // Closing a block of non-zero length extrusion moves.
            line.type = CoolingLine::TYPE_EXTRUDE_END;
            if (active_speed_modifier != size_t(-1))
            {
                assert(active_speed_modifier < adjustment->lines.size());
                CoolingLine &sm = adjustment->lines[active_speed_modifier];
                // There should be at least some extrusion move inside the adjustment block.
                // However if the block has no extrusion (which is wrong), fix it for the cooling buffer to work.
                assert(sm.length() > 0);
                assert(sm.time() > 0);
                if (sm.time() <= 0)
                {
                    // Likely a zero length extrusion, it should not be emitted, however the zero extrusions should not confuse firmware either.
                    // Prohibit time adjustment of a block of zero length extrusions by the cooling buffer.
                    sm.type &= ~CoolingLine::TYPE_ADJUSTABLE;
                    // But the start / end comment shall be removed.
                    sm.type |= CoolingLine::TYPE_ADJUSTABLE_EMPTY;
                    DBG_COUNT("COOLING_ZERO_LENGTH_BLOCK");
                }
            }
            active_speed_modifier = size_t(-1);
        }
        else if (boost::starts_with(sline, m_toolchange_prefix))
        {
            unsigned int new_extruder = 0;
            auto res = std::from_chars(sline.data() + m_toolchange_prefix.size(), sline.data() + sline.size(),
                                       new_extruder);
            if (res.ec != std::errc::invalid_argument)
            {
                // Only change extruder in case the number is meaningful. User could provide an out-of-range index through custom gcodes - those shall be ignored.
                if (new_extruder < map_extruder_to_per_extruder_adjustment.size())
                {
                    if (new_extruder != current_extruder)
                    {
                        // Switch the tool.
                        line.type = CoolingLine::TYPE_SET_TOOL;
                        current_extruder = new_extruder;
                        adjustment =
                            &per_extruder_adjustments[map_extruder_to_per_extruder_adjustment[current_extruder]];
                    }
                }
                else
                {
                    // Only log the error in case of MM printer. Single extruder printers likely ignore any T anyway.
                    if (map_extruder_to_per_extruder_adjustment.size() > 1)
                        BOOST_LOG_TRIVIAL(error)
                            << "CoolingBuffer encountered an invalid toolchange, maybe from a custom gcode: " << sline;
                }
            }
        }
        else if (boost::starts_with(sline, ";_BRIDGE_FAN_START"))
        {
            line.type = CoolingLine::TYPE_BRIDGE_FAN_START;
            if (boost::starts_with(sline, ";_BRIDGE_FAN_START_EXT"))
                line.type |= CoolingLine::TYPE_BRIDGE_FAN_START_EXTERNAL;
        }
        else if (boost::starts_with(sline, ";_BRIDGE_FAN_END"))
        {
            line.type = CoolingLine::TYPE_BRIDGE_FAN_END;
        }
        else if (boost::starts_with(sline, "G4 "))
        {
            // Parse the wait time.
            line.type = CoolingLine::TYPE_G4;
            size_t pos_S = sline.find('S', 3);
            size_t pos_P = sline.find('P', 3);
            bool has_S = pos_S != std::string_view::npos;
            bool has_P = pos_P != std::string_view::npos;
            if (has_S || has_P)
            {
                //auto [pend, ec] =
                fast_float::from_chars(sline.data() + (has_S ? pos_S : pos_P) + 1, sline.data() + sline.size(),
                                       line.non_adjustable_time);
                if (has_P && !has_S)
                {
                    // Custom G-code dwells in milliseconds; the generator emits the S form only.
                    DBG_COUNT("COOLING_G4_P_DWELL");
                    line.non_adjustable_time *= 0.001f;
                }
            }
            else
            {
                line.non_adjustable_time = 0.f;
            }

            line.adjustable_time = 0.f;
            line.adjustable_time_max = 0.f;
        }
        // Check RESET before SET because ";_RESET_FAN_SPEED" contains ";_SET_FAN_SPEED" as a substring
        else if (boost::contains(sline, ";_RESET_FAN_SPEED"))
        {
            line.type |= CoolingLine::TYPE_RESET_FAN_SPEED;
        }
        else if (boost::contains(sline, ";_SET_FAN_SPEED"))
        {
            auto speed_start = sline.find_last_of('D');
            int speed = 0;
            for (char num : sline.substr(speed_start + 1))
            {
                speed = speed * 10 + (num - '0');
            }

            line.fan_speed = speed;
            line.type |= CoolingLine::TYPE_SET_FAN_SPEED;
        }

        if (line.type != 0)
            adjustment->lines.emplace_back(std::move(line));
    }

    return per_extruder_adjustments;
}

// Slow down an extruder range proportionally down to slowdown_below_layer_time.
// Return the total time for the complete layer.
static inline float extruder_range_slow_down_proportional(std::vector<PerExtruderAdjustments *>::iterator it_begin,
                                                          std::vector<PerExtruderAdjustments *>::iterator it_end,
                                                          // Elapsed time for the extruders already processed.
                                                          float elapsed_time_total0,
                                                          // Initial total elapsed time before slow down.
                                                          float elapsed_time_before_slowdown,
                                                          // Target time for the complete layer (all extruders applied).
                                                          float slowdown_below_layer_time)
{
    // Total layer time after the slow down has been applied.
    float total_after_slowdown = elapsed_time_before_slowdown;
    // Now decide, whether the external perimeters shall be slowed down as well.
    float max_time_nep = elapsed_time_total0;
    for (auto it = it_begin; it != it_end; ++it)
        max_time_nep += (*it)->maximum_time_after_slowdown(AdjustableFeatureType::None);
    if (max_time_nep > slowdown_below_layer_time)
    {
        // It is sufficient to slow down the non-external perimeter moves to reach the target layer time.
        // Slow down the non-external perimeters proportionally.
        float non_adjustable_time = elapsed_time_total0;
        for (auto it = it_begin; it != it_end; ++it)
            non_adjustable_time += (*it)->non_adjustable_time(AdjustableFeatureType::None);
        // The following step is a linear programming task due to the minimum movement speeds of the print moves.
        // Run maximum 5 iterations until a good enough approximation is reached.
        bool converged = false;
        for (size_t iter = 0; iter < 5; ++iter)
        {
            float factor = (slowdown_below_layer_time - non_adjustable_time) /
                           (total_after_slowdown - non_adjustable_time);
            assert(factor > 1.f);
            total_after_slowdown = elapsed_time_total0;
            for (auto it = it_begin; it != it_end; ++it)
                total_after_slowdown += (*it)->slow_down_proportional(factor, AdjustableFeatureType::None);
            if (total_after_slowdown > 0.95f * slowdown_below_layer_time)
            {
                converged = true;
                break;
            }
        }
        if (!converged)
            DBG_COUNT("COOLING_SLOWDOWN_SOLVER_BAILOUT");
    }
    else
    {
        // Slow down everything. First slow down the non-external perimeters to maximum.
        for (auto it = it_begin; it != it_end; ++it)
            (*it)->slowdown_to_minimum_feedrate(AdjustableFeatureType::None);
        // Slow down the external perimeters proportionally.
        float non_adjustable_time = elapsed_time_total0;
        for (auto it = it_begin; it != it_end; ++it)
            non_adjustable_time += (*it)->non_adjustable_time(AdjustableFeatureType::ExternalPerimeters |
                                                              AdjustableFeatureType::FirstInternalPerimeters);
        for (size_t iter = 0; iter < 5; ++iter)
        {
            float factor = (slowdown_below_layer_time - non_adjustable_time) /
                           (total_after_slowdown - non_adjustable_time);
            assert(factor > 1.f);
            total_after_slowdown = elapsed_time_total0;
            for (auto it = it_begin; it != it_end; ++it)
                total_after_slowdown += (*it)->slow_down_proportional(
                    factor, AdjustableFeatureType::ExternalPerimeters | AdjustableFeatureType::FirstInternalPerimeters);
            if (total_after_slowdown > 0.95f * slowdown_below_layer_time)
                break;
        }
    }
    return total_after_slowdown;
}

// Slow down an extruder range to slowdown_below_layer_time.
// Return the total time for the complete layer.
static inline float extruder_range_slow_down_non_proportional(std::vector<PerExtruderAdjustments *>::iterator it_begin,
                                                              std::vector<PerExtruderAdjustments *>::iterator it_end,
                                                              float time_stretch,
                                                              const AdjustableFeatureType additional_slowdown_features)
{
    // Slow down. Try to equalize the feedrates.
    std::vector<PerExtruderAdjustments *> by_min_print_speed(it_begin, it_end);
    // Find the next highest adjustable feedrate among the extruders.
    float feedrate = 0;
    for (PerExtruderAdjustments *adj : by_min_print_speed)
    {
        adj->sort_lines_by_decreasing_feedrate();
        adj->idx_line_begin = 0;
        adj->idx_line_end = 0;
        assert(adj->idx_line_begin < adj->n_lines_adjustable);
        if (adj->lines[adj->idx_line_begin].feedrate > feedrate)
            feedrate = adj->lines[adj->idx_line_begin].feedrate;
    }
    assert(feedrate > 0.f);
    // Sort by min_print_speed, maximum speed first.
    std::sort(by_min_print_speed.begin(), by_min_print_speed.end(),
              [](const PerExtruderAdjustments *p1, const PerExtruderAdjustments *p2)
              { return p1->min_print_speed > p2->min_print_speed; });
    // Slow down, fast moves first.
    for (;;)
    {
        // For each extruder, find the span of lines with a feedrate close to feedrate.
        for (PerExtruderAdjustments *adj : by_min_print_speed)
        {
            for (adj->idx_line_end = adj->idx_line_begin; adj->idx_line_end < adj->n_lines_adjustable &&
                                                          adj->lines[adj->idx_line_end].feedrate > feedrate - EPSILON;
                 ++adj->idx_line_end)
                ;
        }
        // Find the next highest adjustable feedrate among the extruders.
        float feedrate_next = 0.f;
        for (PerExtruderAdjustments *adj : by_min_print_speed)
            if (adj->idx_line_end < adj->n_lines_adjustable && adj->lines[adj->idx_line_end].feedrate > feedrate_next)
                feedrate_next = adj->lines[adj->idx_line_end].feedrate;
        // Slow down, limited by max(feedrate_next, min_print_speed).
        for (auto adj = by_min_print_speed.begin(); adj != by_min_print_speed.end();)
        {
            // Slow down at most by time_stretch.
            if ((*adj)->min_print_speed == 0.f)
            {
                // All the adjustable speeds are now lowered to the same speed,
                // and the minimum speed is set to zero.
                float time_adjustable = 0.f;
                for (auto it = adj; it != by_min_print_speed.end(); ++it)
                    time_adjustable += (*it)->adjustable_time(additional_slowdown_features);
                assert(time_adjustable > 0);
                float rate = (time_adjustable + time_stretch) / time_adjustable;
                for (auto it = adj; it != by_min_print_speed.end(); ++it)
                {
                    (*it)->slow_down_proportional(rate, additional_slowdown_features);
                }

                return 0.f;
            }
            else
            {
                float feedrate_limit = std::max(feedrate_next, (*adj)->min_print_speed);
                bool done = false;
                float time_stretch_max = 0.f;
                for (auto it = adj; it != by_min_print_speed.end(); ++it)
                {
                    time_stretch_max += (*it)->time_stretch_when_slowing_down_to_feedrate(feedrate_limit,
                                                                                          additional_slowdown_features);
                }

                if (time_stretch_max >= time_stretch)
                {
                    feedrate_limit = new_feedrate_to_reach_time_stretch(adj, by_min_print_speed.end(), feedrate_limit,
                                                                        time_stretch, additional_slowdown_features, 20);
                    done = true;
                }
                else
                {
                    time_stretch -= time_stretch_max;
                }

                for (auto it = adj; it != by_min_print_speed.end(); ++it)
                {
                    (*it)->slow_down_to_feedrate(feedrate_limit, additional_slowdown_features);
                }

                if (done)
                    return 0.;
            }
            // Skip the other extruders with nearly the same min_print_speed, as they have been processed already.
            auto next = adj;
            for (++next;
                 next != by_min_print_speed.end() && (*next)->min_print_speed > (*adj)->min_print_speed - EPSILON;
                 ++next)
                ;
            adj = next;
        }
        if (feedrate_next == 0.f)
            // There are no other extrusions available for slow down.
            break;
        for (PerExtruderAdjustments *adj : by_min_print_speed)
        {
            adj->idx_line_begin = adj->idx_line_end;
            feedrate = feedrate_next;
        }
    }

    return time_stretch;
}

// Calculate slow down for all the extruders.
float CoolingBuffer::calculate_layer_slowdown(std::vector<PerExtruderAdjustments> &per_extruder_adjustments)
{
    // Sort the extruders by an increasing slowdown_below_layer_time.
    // The layers with a lower slowdown_below_layer_time are slowed down
    // together with all the other layers with slowdown_below_layer_time above.
    std::vector<PerExtruderAdjustments *> by_slowdown_time;
    by_slowdown_time.reserve(per_extruder_adjustments.size());
    // Only insert entries, which are adjustable (have cooling enabled and non-zero stretchable time).
    // Collect total print time of non-adjustable extruders.
    float elapsed_time_total0 = 0.f;
    for (PerExtruderAdjustments &adj : per_extruder_adjustments)
    {
        const double perimeter_transition_distance = m_config.cooling_perimeter_transition_distance.get_at(
            adj.extruder_id);
        if (adj.cooling_slowdown_logic == CoolingSlowdownLogicType::ConsistentSurface &&
            perimeter_transition_distance >= 0.)
        {
            // Create non-adjustable segments for ConsistentSurface logic before sorting.
            adj.create_non_adjustable_segments(static_cast<float>(perimeter_transition_distance));
        }

        // Curren total time for this extruder.
        adj.time_total = adj.elapsed_time_total();
        // Maximum time for this extruder, when all extrusion moves are slowed down to min_extrusion_speed.
        adj.time_maximum = adj.maximum_time_after_slowdown(AdjustableFeatureType::ExternalPerimeters |
                                                           AdjustableFeatureType::FirstInternalPerimeters);
        if (adj.cooling_slow_down_enabled && adj.lines.size() > 0)
        {
            by_slowdown_time.emplace_back(&adj);
        }
        else
            elapsed_time_total0 += adj.elapsed_time_total();
    }
    std::sort(by_slowdown_time.begin(), by_slowdown_time.end(),
              [](const PerExtruderAdjustments *adj1, const PerExtruderAdjustments *adj2)
              { return adj1->slowdown_below_layer_time < adj2->slowdown_below_layer_time; });

    for (auto cur_begin = by_slowdown_time.begin(); cur_begin != by_slowdown_time.end(); ++cur_begin)
    {
        PerExtruderAdjustments &adj = *(*cur_begin);
        // Calculate the current adjusted elapsed_time_total over the non-finalized extruders.
        float total = elapsed_time_total0;
        for (auto it = cur_begin; it != by_slowdown_time.end(); ++it)
            total += (*it)->time_total;
        float slowdown_below_layer_time = adj.slowdown_below_layer_time * 1.001f;
        if (total > slowdown_below_layer_time)
        {
            // The current total time is above the minimum threshold of the rest of the extruders, don't adjust anything.
        }
        else
        {
            // Adjust this and all the following (higher m_config.slowdown_below_layer_time) extruders.
            // Sum maximum slow down time as if everything was slowed down including the external perimeters.
            float max_time = elapsed_time_total0;
            for (auto it = cur_begin; it != by_slowdown_time.end(); ++it)
                max_time += (*it)->time_maximum;
            if (max_time > slowdown_below_layer_time)
            {
                if (adj.cooling_slowdown_logic == CoolingSlowdownLogicType::Proportional)
                {
                    extruder_range_slow_down_proportional(cur_begin, by_slowdown_time.end(), elapsed_time_total0, total,
                                                          slowdown_below_layer_time);
                }
                else if (adj.cooling_slowdown_logic == CoolingSlowdownLogicType::ConsistentSurface)
                {
                    const float remaining_time_stretch = extruder_range_slow_down_non_proportional(
                        cur_begin, by_slowdown_time.end(), slowdown_below_layer_time - total,
                        AdjustableFeatureType::None);
                    if (remaining_time_stretch > 0.f)
                    {
                        // We didn't achieve the requested time for the layer, so we allow a slowdown on the external and first internal perimeter.
                        extruder_range_slow_down_non_proportional(cur_begin, by_slowdown_time.end(),
                                                                  remaining_time_stretch,
                                                                  AdjustableFeatureType::ExternalPerimeters |
                                                                      AdjustableFeatureType::FirstInternalPerimeters);
                    }
                }
                else
                {
                    extruder_range_slow_down_non_proportional(cur_begin, by_slowdown_time.end(),
                                                              slowdown_below_layer_time - total,
                                                              AdjustableFeatureType::ExternalPerimeters |
                                                                  AdjustableFeatureType::FirstInternalPerimeters);
                }
            }
            else
            {
                // Slow down to maximum possible.
                for (auto it = cur_begin; it != by_slowdown_time.end(); ++it)
                    (*it)->slowdown_to_minimum_feedrate(AdjustableFeatureType::ExternalPerimeters |
                                                        AdjustableFeatureType::FirstInternalPerimeters);
            }
        }
        elapsed_time_total0 += adj.elapsed_time_total();
    }

    return elapsed_time_total0;
}

// Line parsing for the fan ramp's move splitter and its shadow of the machine state
namespace
{

inline bool is_gcode_blank(const char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline char upper_ascii(const char c)
{
    return (c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : c;
}

// A G-code number: an optional sign, digits and at most one decimal point. Read with strtof, as the buffer
// reads coordinates elsewhere, so a value gives the same float on every path.
bool read_gcode_number(const std::string_view text, float &value)
{
    if (text.empty() || text.size() > 31)
        return false;
    size_t i = (text[0] == '-' || text[0] == '+') ? 1 : 0;
    bool digit = false;
    bool point = false;
    for (; i < text.size(); ++i)
    {
        if (text[i] >= '0' && text[i] <= '9')
            digit = true;
        else if (text[i] == '.' && !point)
            point = true;
        else
            return false;
    }
    if (!digit)
        return false;
    char buf[32];
    memcpy(buf, text.data(), text.size());
    buf[text.size()] = 0;
    value = strtof(buf, nullptr);
    return true;
}

// A G-code number's text in units of the fifth decimal, its sign kept. False unless the text is an optional
// sign, at most nine digits before the point and no digit other than 0 after the fifth decimal, so the units
// are exactly the number written.
bool read_e_units(const std::string_view text, int64_t &units)
{
    size_t i = (!text.empty() && (text[0] == '-' || text[0] == '+')) ? 1 : 0;
    const bool negative = i == 1 && text[0] == '-';
    int64_t whole = 0;
    int64_t fraction = 0;
    int whole_digits = 0;
    int decimals = 0;
    bool point = false;
    bool digit = false;
    for (; i < text.size(); ++i)
    {
        const char c = text[i];
        if (c == '.' && !point)
        {
            point = true;
            continue;
        }
        if (c < '0' || c > '9')
            return false;
        digit = true;
        if (!point)
        {
            if (++whole_digits > 9)
                return false;
            whole = whole * 10 + (c - '0');
        }
        else if (decimals < 5)
        {
            fraction = fraction * 10 + (c - '0');
            ++decimals;
        }
        else if (c != '0')
            return false;
    }
    if (!digit)
        return false;
    for (; decimals < 5; ++decimals)
        fraction *= 10;
    units = whole * 100000 + fraction;
    if (negative)
        units = -units;
    return true;
}

// An E word written from units of the fifth decimal, with no float between the units and the text
void append_e_units(std::string &out, const char axis, const int64_t units)
{
    const long long magnitude = units < 0 ? -static_cast<long long>(units) : static_cast<long long>(units);
    char buf[48];
    snprintf(buf, sizeof(buf), " %c%s%lld.%05lld", axis, units < 0 ? "-" : "", magnitude / 100000, magnitude % 100000);
    out += buf;
}

// The command of a line: its first token, the token's letter (0 on a blank or comment-only line), the number
// of a G or M command (-1 when it has none, a subcode, or a word run into it), and where its arguments start
struct GCodeLineCommand
{
    std::string_view name;
    char letter = 0;
    int number = -1;
    size_t args_begin = 0;
};

GCodeLineCommand parse_gcode_command(const std::string_view line)
{
    GCodeLineCommand cmd;
    size_t i = 0;
    while (i < line.size() && is_gcode_blank(line[i]))
        ++i;
    if (i == line.size() || line[i] == ';')
        return cmd;
    size_t token_end = i;
    while (token_end < line.size() && !is_gcode_blank(line[token_end]) && line[token_end] != ';')
        ++token_end;
    cmd.name = line.substr(i, token_end - i);
    cmd.letter = upper_ascii(line[i]);
    cmd.args_begin = token_end;
    if (cmd.name.size() > 1 && cmd.name.size() <= 6)
    {
        int number = 0;
        bool digits_only = true;
        for (size_t j = 1; j < cmd.name.size(); ++j)
        {
            if (cmd.name[j] < '0' || cmd.name[j] > '9')
            {
                digits_only = false;
                break;
            }
            number = number * 10 + (cmd.name[j] - '0');
        }
        if (digits_only)
            cmd.number = number;
    }
    return cmd;
}

// The words of a move or G92 line. Index 0 to 4: X, Y, Z, the extrusion axis, F.
struct GCodeLineWords
{
    std::array<float, 5> value{};
    std::array<bool, 5> has{};
    // An axis word given twice or without a readable number
    std::array<bool, 5> malformed{};
    std::array<std::string_view, 5> text{};
    // A malformed axis word or any other word (I, J, R, L, ...)
    bool other_word = false;
    // An L word was among them (G10 L sets coordinate offsets)
    bool has_l = false;
    // Just past the last word: the rest of the line is blanks and an optional comment
    size_t words_end = 0;
};

GCodeLineWords parse_gcode_words(const std::string_view line, const size_t args_begin, const char extrusion_axis)
{
    GCodeLineWords w;
    w.words_end = args_begin;
    const char axis = upper_ascii(extrusion_axis);
    size_t i = args_begin;
    for (;;)
    {
        while (i < line.size() && is_gcode_blank(line[i]))
            ++i;
        if (i == line.size() || line[i] == ';')
            break;
        const size_t word_begin = i;
        while (i < line.size() && !is_gcode_blank(line[i]) && line[i] != ';')
            ++i;
        w.words_end = i;
        const char letter = upper_ascii(line[word_begin]);
        const int idx = (letter == 'X')                 ? 0
                        : (letter == 'Y')               ? 1
                        : (letter == 'Z')               ? 2
                        : (axis != 0 && letter == axis) ? 3
                        : (letter == 'F')               ? 4
                                                        : -1;
        if (idx < 0)
        {
            w.other_word = true;
            if (letter == 'L')
                w.has_l = true;
            continue;
        }
        const std::string_view number = line.substr(word_begin + 1, i - word_begin - 1);
        float value = 0.f;
        if (w.has[idx] || w.malformed[idx] || !read_gcode_number(number, value))
        {
            w.has[idx] = false;
            w.malformed[idx] = true;
            w.other_word = true;
            continue;
        }
        w.has[idx] = true;
        w.value[idx] = value;
        w.text[idx] = number;
    }
    return w;
}

// Commands that are neither G, M nor T codes and move nothing: the generator's Klipper commands, the layer
// counter Klipper profiles write at every layer change, and RepRapFirmware's variable commands
bool is_motionless_extended_command(const std::string_view name)
{
    return name == "SET_PRESSURE_ADVANCE" || name == "SET_VELOCITY_LIMIT" || name == "EXCLUDE_OBJECT_DEFINE" ||
           name == "EXCLUDE_OBJECT_START" || name == "EXCLUDE_OBJECT_END" || name == "SET_PRINT_STATS_INFO" ||
           name == "set" || name == "var" || name == "global" || name == "echo";
}

enum class RampSplit
{
    Split,
    NoPosition,
    NoE,
    Unmodelled,
    ZeroLength,
    InexactE
};

// Rewrite a linear move the fan ramp lands inside as two moves that meet at split_fraction of it and together
// move every axis the original moved, to the same end: X and Y to the split point, Z linearly with them (a G0
// or G1 runs every axis linearly, so the split point lies on the original path). The first move's E is its
// share of the move's E in relative mode and interpolated from the previous E in absolute mode; the second
// move's E is the rest of the written E, so the two add up to it exactly. An F word goes on a line of its own
// before the first move, so both moves run at it; without one, the feedrate in force is restated when it
// differs from the buffer's current one. Blanks and a comment after the last word stay on the second move.
// Nothing is written unless the move can be split exactly, so a move whose E has a digit other than 0 after
// the fifth decimal or more than nine digits before the point, which two five decimal E words cannot add up
// to, is not split.
RampSplit build_ramp_split(const std::string_view line, const FanRampShadow &start, const float split_fraction,
                           const bool relative_e, const char extrusion_axis, const float modal_feedrate,
                           const int current_feedrate, std::string &feedrate_line, std::string &first_part,
                           std::string &second_part)
{
    const GCodeLineCommand cmd = parse_gcode_command(line);
    if (cmd.letter != 'G' || (cmd.number != 0 && cmd.number != 1))
        return RampSplit::Unmodelled;
    const GCodeLineWords w = parse_gcode_words(line, cmd.args_begin, extrusion_axis);
    if (w.other_word)
        return RampSplit::Unmodelled;
    if (start.relative_xyz || !start.x_known || !start.y_known || (w.has[2] && !start.z_known))
        return RampSplit::NoPosition;
    if (w.has[3] && (!start.e_mode_configured || (!relative_e && !start.e_known)))
        return RampSplit::NoE;

    const float end_x = w.has[0] ? w.value[0] : start.x;
    const float end_y = w.has[1] ? w.value[1] : start.y;
    if (std::hypot(end_x - start.x, end_y - start.y) < 0.01f)
        return RampSplit::ZeroLength;
    // The written E in units of the fifth decimal, from its own text
    int64_t whole_e = 0;
    if (w.has[3] && !read_e_units(w.text[3], whole_e))
        return RampSplit::InexactE;

    const float split_x = start.x + split_fraction * (end_x - start.x);
    const float split_y = start.y + split_fraction * (end_y - start.y);
    const char *code = (cmd.number == 0) ? "G0" : "G1";
    char buf[128];
    snprintf(buf, sizeof(buf), "%s X%.3f Y%.3f", code, split_x, split_y);
    std::string first = buf;
    snprintf(buf, sizeof(buf), "%s X%.3f Y%.3f", code, end_x, end_y);
    std::string second = buf;

    if (w.has[2])
    {
        const float end_z = w.value[2];
        snprintf(buf, sizeof(buf), " Z%.3f", start.z + split_fraction * (end_z - start.z));
        first += buf;
        snprintf(buf, sizeof(buf), " Z%.3f", end_z);
        second += buf;
    }

    if (w.has[3])
    {
        const float orig_e = w.value[3];
        float e_first;
        if (relative_e)
        {
            // Relative E: the first move's share
            e_first = orig_e * split_fraction;
        }
        else
        {
            // Absolute E: interpolate from the previous position
            const float prev_e = start.e;
            const float delta_e = orig_e - prev_e;
            e_first = prev_e + delta_e * split_fraction;
        }
        const char axis = upper_ascii(extrusion_axis);
        snprintf(buf, sizeof(buf), " %c%.5f", axis, e_first);
        // The second move ends on the written E (absolute) or carries the written E less the first move's
        // written E (relative), worked in units of the fifth decimal so no rounding stands between them
        int64_t e_second = whole_e;
        if (relative_e)
        {
            int64_t first_e = 0;
            if (!read_e_units(std::string_view(buf + 2), first_e))
                return RampSplit::InexactE;
            e_second = whole_e - first_e;
        }
        first += buf;
        append_e_units(second, axis, e_second);
    }

    first += '\n';
    second.append(line.substr(w.words_end));
    second += '\n';

    std::string feedrate;
    if (w.has[4])
    {
        feedrate = "G1 F";
        feedrate.append(w.text[4]);
        feedrate += '\n';
    }
    else if (modal_feedrate > 0.f && int(modal_feedrate) != current_feedrate)
    {
        snprintf(buf, sizeof(buf), "G1 F%.0f\n", modal_feedrate);
        feedrate = buf;
    }

    feedrate_line = std::move(feedrate);
    first_part = std::move(first);
    second_part = std::move(second);
    return RampSplit::Split;
}

} // namespace

void CoolingBuffer::advance_ramp_shadow(const std::string_view line)
{
    FanRampShadow &s = m_ramp_shadow;
    const GCodeLineCommand cmd = parse_gcode_command(line);
    if (cmd.letter == 0)
        return;
    const bool had_position = s.x_known && s.y_known;
    bool forget = false;
    if (is_gcode_blank(line.front()))
    {
        // An indented command is the body of a conditional or a loop, which may run any number of times
        forget = true;
    }
    else if (cmd.letter == 'G')
    {
        switch (cmd.number)
        {
        case 0:
        case 1:
        case 2:
        case 3:
        case 92:
        {
            const GCodeLineWords w = parse_gcode_words(line, cmd.args_begin, m_extrusion_axis);
            const bool set_position = (cmd.number == 92);
            if (set_position && !w.has[0] && !w.has[1] && !w.has[2] && !w.has[3])
            {
                // A G92 without axes zeroes every axis on some firmware and does nothing on others
                forget = true;
                break;
            }
            float *values[3] = {&s.x, &s.y, &s.z};
            bool *known[3] = {&s.x_known, &s.y_known, &s.z_known};
            for (int i = 0; i < 3; ++i)
            {
                if (w.malformed[i] || (w.has[i] && s.relative_xyz && !set_position))
                    *known[i] = false;
                else if (w.has[i])
                {
                    *values[i] = w.value[i];
                    *known[i] = true;
                }
            }
            if (w.malformed[3])
                s.e_known = false;
            else if (w.has[3])
            {
                if (set_position)
                {
                    s.e = w.value[3];
                    s.e_known = true;
                }
                else if (s.relative_xyz || !s.e_mode_configured)
                    s.e_known = false;
                else if (m_config.use_relative_e_distances.value)
                    s.e += w.value[3];
                else
                {
                    s.e = w.value[3];
                    s.e_known = true;
                }
            }
            break;
        }
        case 10:
        case 22:
        {
            // Firmware retraction leaves the G-code E position as it is. G10 with axes or L sets offsets.
            const GCodeLineWords w = parse_gcode_words(line, cmd.args_begin, m_extrusion_axis);
            if (w.has[0] || w.has[1] || w.has[2] || w.malformed[0] || w.malformed[1] || w.malformed[2] || w.has_l)
                forget = true;
            break;
        }
        // Dwell, firmware unretraction, arc plane and millimetre units
        case 4:
        case 11:
        case 23:
        case 17:
        case 18:
        case 19:
        case 21:
            break;
        case 90:
            s.relative_xyz = false;
            break;
        case 91:
            s.relative_xyz = true;
            break;
        // Homing, probing, inch units, saved positions, a subcode, anything else
        default:
            forget = true;
            break;
        }
    }
    else if (cmd.letter == 'M' && cmd.number >= 0)
    {
        switch (cmd.number)
        {
        case 82:
        case 83:
        {
            const bool configured = ((cmd.number == 83) == bool(m_config.use_relative_e_distances.value));
            if (configured != s.e_mode_configured)
            {
                s.e_mode_configured = configured;
                s.e_known = false;
            }
            break;
        }
        // Pauses and filament changes hand the machine to the firmware or the user; M98 runs a macro
        case 0:
        case 1:
        case 25:
        case 98:
        case 125:
        case 226:
        case 600:
        case 601:
        case 701:
        case 702:
            forget = true;
            break;
        default:
            break;
        }
    }
    else if (cmd.letter == 'T' && (cmd.number >= 0 || cmd.name.size() == 2))
    {
        // A tool select, or a multi-material unit's Tx, Tc, T?: tool change macros and a toolchanger's dock
        // move the head, and the new tool's E is its own
        forget = true;
    }
    else if (!is_motionless_extended_command(cmd.name))
        forget = true;

    if (forget)
    {
        s.x_known = false;
        s.y_known = false;
        s.z_known = false;
        s.e_known = false;
    }
    if (had_position && !(s.x_known && s.y_known))
        DBG_COUNT("FAN_RAMP_POSITION_LOST");
}

void CoolingBuffer::advance_ramp_shadow_over(const char *begin, const char *end)
{
    while (begin < end)
    {
        const char *eol = begin;
        while (eol < end && *eol != '\n')
            ++eol;
        this->advance_ramp_shadow(std::string_view(begin, size_t(eol - begin)));
        begin = (eol < end) ? eol + 1 : eol;
    }
}

// The fan state's reading of a fan line: M106 or M107 at column 0, upper case, not followed by a digit
static bool is_fan_command_line(std::string_view line)
{
    if (line.substr(0, 4) != "M106" && line.substr(0, 4) != "M107")
        return false;
    return !(line.size() > 4 && line[4] >= '0' && line[4] <= '9');
}

bool fan_line_names_other_fan(std::string_view line, GCodeFlavor flavor)
{
    // P is the fan speed there
    if (flavor == gcfMach3 || flavor == gcfMachinekit)
        return false;
    if (!is_fan_command_line(line))
        return false;
    // The code part: from the fifth character to the first ';'
    std::string_view code = line.substr(4);
    const size_t semicolon = code.find(';');
    if (semicolon != std::string_view::npos)
        code = code.substr(0, semicolon);
    auto is_letter = [](const char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    auto is_blank = [](const char c)
    {
        return c == ' ' || c == '\t' || c == '\r';
    };
    // An optional sign, then digits with at most one '.' and at least one digit, every digit 0
    auto is_zero = [](std::string_view value)
    {
        if (!value.empty() && (value.front() == '+' || value.front() == '-'))
            value.remove_prefix(1);
        int digits = 0;
        int dots = 0;
        for (const char c : value)
        {
            if (c == '.')
                ++dots;
            else if (c == '0')
                ++digits;
            else
                return false;
        }
        return digits >= 1 && dots <= 1;
    };
    // A P word begins at a P or p that starts the code part or follows neither a letter nor '_'; its value runs
    // to the next letter, blanks taken off both ends
    for (size_t i = 0; i < code.size();)
    {
        const char c = code[i];
        if ((c == 'P' || c == 'p') && (i == 0 || !(is_letter(code[i - 1]) || code[i - 1] == '_')))
        {
            size_t j = i + 1;
            while (j < code.size() && !is_letter(code[j]))
                ++j;
            std::string_view value = code.substr(i + 1, j - i - 1);
            while (!value.empty() && is_blank(value.front()))
                value.remove_prefix(1);
            while (!value.empty() && is_blank(value.back()))
                value.remove_suffix(1);
            if (!is_zero(value))
                return true;
            i = j;
            continue;
        }
        ++i;
    }
    return false;
}

// A part fan command restated after a line for another fan is queued as a comment line with this prefix and
// its speed in percent, and written when the layer is done, so no search or cleanup of the layer's text
// reads a command the layer would not otherwise hold
static constexpr std::string_view RESTATE_MARK = ";_PART_FAN_RESTATE:";

// The first line start at or after offset from
static size_t line_start_at_or_after(const std::string &gcode, const size_t from)
{
    if (from == 0 || from > gcode.size() || gcode[from - 1] == '\n')
        return from;
    const size_t eol = gcode.find('\n', from);
    return (eol == std::string::npos) ? gcode.size() : eol + 1;
}

// Does a line for another fan begin at or after offset from
static bool other_fan_line_from(const std::string &gcode, const size_t from, const GCodeFlavor flavor)
{
    for (size_t p = line_start_at_or_after(gcode, from); p < gcode.size();)
    {
        const size_t eol = gcode.find('\n', p);
        const size_t line_end = (eol == std::string::npos) ? gcode.size() : eol;
        if (fan_line_names_other_fan(std::string_view(gcode).substr(p, line_end - p), flavor))
            return true;
        p = line_end + 1;
    }
    return false;
}

// Erase every queued restate line at or after offset from; returns how many
static size_t drop_queued_restates(std::string &gcode, const size_t from)
{
    size_t dropped = 0;
    for (size_t p = line_start_at_or_after(gcode, from); p < gcode.size();)
    {
        const size_t eol = gcode.find('\n', p);
        const size_t next = (eol == std::string::npos) ? gcode.size() : eol + 1;
        if (std::string_view(gcode).substr(p, RESTATE_MARK.size()) == RESTATE_MARK)
        {
            gcode.erase(p, next - p);
            DBG_COUNT("FAN_RESTATE_DROPPED_BY_RAMP");
            ++dropped;
        }
        else
            p = next;
    }
    return dropped;
}

namespace
{

// The fan command lines in the spin-up ramp's window. A line is read from its start, with leading spaces and tabs
// taken off, so fan command text in a comment or after another command is never a match.
struct RampWindowFanLines
{
    // The window has an M107 line or a line that begins with M106 S0
    bool fan_off = false;
    // The last line that begins with M106 S: where the line starts and where its command starts, npos when none
    size_t set_line = std::string::npos;
    size_t set_command = std::string::npos;
};

// Reads every line whose command starts after offset after, from the end of the text back
RampWindowFanLines ramp_window_fan_lines(const std::string &gcode, const size_t after)
{
    RampWindowFanLines found;
    size_t line_end = gcode.size();
    for (;;)
    {
        const size_t eol = (line_end == 0) ? std::string::npos : gcode.rfind('\n', line_end - 1);
        const size_t line_start = (eol == std::string::npos) ? 0 : eol + 1;
        const std::string_view line(gcode.data() + line_start, line_end - line_start);
        const size_t indent = line.find_first_not_of(" \t");
        if (indent != std::string_view::npos && line_start + indent > after)
        {
            const std::string_view command = line.substr(indent);
            // Read as the fan state reads a fan line, so M107P2 counts and M1070 does not
            if (is_fan_command_line(command))
            {
                if (command.substr(0, 4) == "M107" || command.substr(0, 7) == "M106 S0")
                    found.fan_off = true;
                else if (found.set_line == std::string::npos && command.substr(0, 6) == "M106 S")
                {
                    found.set_line = line_start;
                    found.set_command = line_start + indent;
                }
            }
        }
        // Every earlier line ends before the insertion point
        if (line_start <= after)
            break;
        line_end = line_start - 1;
    }
    return found;
}

} // namespace

// Apply slow down over G-code lines stored in per_extruder_adjustments, enable fan if needed.
// Returns the adjusted G-code.
std::string CoolingBuffer::apply_layer_cooldown(
    // Source G-code for the current layer.
    const std::string &gcode,
    // ID of the current layer, used to disable fan for the first n layers.
    size_t layer_id,
    // Total time of this layer after slow down, used to control the fan.
    float layer_time,
    // Per extruder list of G-code lines and their cool down attributes.
    std::vector<PerExtruderAdjustments> &per_extruder_adjustments)
{
    // First sort the adjustment lines by of multiple extruders by their position in the source G-code.
    std::vector<const CoolingLine *> lines;
    {
        size_t n_lines = 0;
        for (const PerExtruderAdjustments &adj : per_extruder_adjustments)
            n_lines += adj.lines.size();
        lines.reserve(n_lines);
        for (const PerExtruderAdjustments &adj : per_extruder_adjustments)
            for (const CoolingLine &line : adj.lines)
                lines.emplace_back(&line);
        std::sort(lines.begin(), lines.end(),
                  [](const CoolingLine *ln1, const CoolingLine *ln2) { return ln1->line_start < ln2->line_start; });
    }

    // Second generate the adjusted G-code.
    std::string new_gcode;
    new_gcode.reserve(gcode.size() * 2);
    bool bridge_fan_control = false;
    int bridge_fan_speed = 0;

    // This allows us to skip redundant M106 commands when ramp commands have already set the speed
    int emitted_fan_speed = m_fan_speed; // Start with whatever was last emitted

    // A custom line for another fan sets emitted_fan_speed from its S word as any fan line does and leaves the
    // part fan unconfirmed. confirmed_fan_speed is the speed emitted_fan_speed would hold had no such line
    // been read: it follows every part fan command written or queued and every custom part fan line.
    bool part_fan_unconfirmed = false;
    int confirmed_fan_speed = emitted_fan_speed;
    size_t restates_queued = 0;
    const bool source_has_mark = gcode.find(RESTATE_MARK) != std::string::npos;

    // A decision whose speed equals emitted_fan_speed writes it again only where the same layer without the
    // lines for another fan writes a command
    auto restate_due = [&part_fan_unconfirmed, &confirmed_fan_speed](const int speed)
    {
        return part_fan_unconfirmed && speed != confirmed_fan_speed;
    };

    auto queue_restate =
        [&new_gcode, &part_fan_unconfirmed, &confirmed_fan_speed, &restates_queued, source_has_mark](const int speed)
    {
        // A layer whose own text holds the mark's text is written as it comes
        if (source_has_mark)
        {
            DBG_COUNT("FAN_RESTATE_SOURCE_HAS_MARK");
            return;
        }
        if (!new_gcode.empty() && new_gcode.back() != '\n')
            new_gcode += '\n';
        new_gcode += RESTATE_MARK;
        new_gcode += std::to_string(speed);
        new_gcode += '\n';
        confirmed_fan_speed = speed;
        part_fan_unconfirmed = false;
        ++restates_queued;
    };

    auto track_m106_in_content =
        [this, &emitted_fan_speed, &part_fan_unconfirmed, &confirmed_fan_speed](const char *start, const char *end)
    {
        const char *ptr = start;
        while (ptr < end)
        {
            // Find start of line
            const char *line_start = ptr;
            // Find end of line
            while (ptr < end && *ptr != '\n')
                ++ptr;
            size_t line_len = ptr - line_start;
            if (ptr < end)
                ++ptr; // skip newline

            // Check for M106
            if (line_len >= 4 && line_start[0] == 'M' && line_start[1] == '1' && line_start[2] == '0' &&
                line_start[3] == '6')
            {
                // Parse S value
                bool has_s = false;
                for (const char *p = line_start + 4; p < line_start + line_len; ++p)
                {
                    if (*p == 'S')
                    {
                        int pwm_value = atoi(p + 1);
                        emitted_fan_speed = (pwm_value * 100 + 127) / 255;
                        has_s = true;
                        break;
                    }
                }
                if (fan_line_names_other_fan(std::string_view(line_start, line_len), m_config.gcode_flavor.value))
                {
                    part_fan_unconfirmed = true;
                    DBG_COUNT("FAN_LINE_FOR_OTHER_FAN");
                    if (emitted_fan_speed == confirmed_fan_speed)
                        DBG_COUNT("FAN_OTHER_FAN_LINE_SAME_SPEED");
                }
                else if (has_s)
                {
                    confirmed_fan_speed = emitted_fan_speed;
                    part_fan_unconfirmed = false;
                }
            }
            // Check for M107
            else if (line_len >= 4 && line_start[0] == 'M' && line_start[1] == '1' && line_start[2] == '0' &&
                     line_start[3] == '7')
            {
                emitted_fan_speed = 0;
                if (fan_line_names_other_fan(std::string_view(line_start, line_len), m_config.gcode_flavor.value))
                {
                    part_fan_unconfirmed = true;
                    DBG_COUNT("FAN_LINE_FOR_OTHER_FAN");
                    if (confirmed_fan_speed == 0)
                        DBG_COUNT("FAN_OTHER_FAN_LINE_SAME_SPEED");
                }
                else
                {
                    confirmed_fan_speed = 0;
                    part_fan_unconfirmed = false;
                }
            }
        }
    };

    // The limits of a requested fan speed and the fan ramp factor of this layer for the current
    // extruder, set by every change_extruder_set_fan call
    struct FanSpeedRange
    {
        int min_speed;
        int max_speed;
    };
    FanSpeedRange requested_fan_speed_limits{0, 100};
    float fan_ramp_factor = 1.f;

    // The last step of every fan speed the buffer computes: a speed above 0 and below the extruder's
    // lowest running speed runs at that speed, and 0 stays off. The stored and compared speeds are the
    // raised ones, so a raised speed equal to the one in force is not written again. The comparisons
    // made before it (bridge_fan_control, the clamps) use the unraised speeds, whose order the rule
    // never reverses.
    auto floored_fan = [this](const int speed, const unsigned int extruder, const bool count_raised) -> int
    {
        const int lowest = m_config.fan_lowest_speed.get_at(extruder);
        if (speed <= 0 || speed >= lowest)
            return speed;
        if (count_raised)
            DBG_COUNT("FAN_LOWEST_RAISED");
        return lowest;
    };

    // The fan speed a requested speed is set to on this layer. A ;_BRIDGE_FAN_START lookahead evaluates the
    // request its region's marker makes next, so only the marker's own evaluation counts the scaling.
    auto limited_fan_speed = [this, &requested_fan_speed_limits, &fan_ramp_factor,
                              &floored_fan](const int requested_fan_speed, const bool count_scaled) -> int
    {
        const bool manual_fan_enabled = m_config.enable_manual_fan_speeds.get_at(m_current_extruder);
        if (manual_fan_enabled || !m_config.cooling.get_at(m_current_extruder))
        {
            // Manual fan controls or auto-cooling disabled: honor the requested speed directly,
            // gated by disable_fan_first_layers (max_speed is 100 from that layer on and 0 below it).
            // Keep-fan-always-on still enforces its min_fan_speed floor (carried in
            // requested_fan_speed_limits.min_speed, already ramp- and first-layer-aware) so a low
            // override such as the dynamic overhang fan's value for fully-supported extrusion cannot
            // drive the fan below the always-on minimum. Manual mode has no always-on floor: it keeps
            // the per-feature speed, raised only to the extruder's lowest running speed.
            const int floor = manual_fan_enabled ? 0 : requested_fan_speed_limits.min_speed;
            return floored_fan(std::clamp(requested_fan_speed, floor, requested_fan_speed_limits.max_speed),
                               m_current_extruder, count_scaled);
        }
        // Auto cooling with dynamic overhang speeds: inside the fan ramp the request is scaled by the ramp
        // factor as bridge_fan_speed is, then held between the layer's floor and 100
        int requested = requested_fan_speed;
        if (fan_ramp_factor < 1.f)
        {
            requested = std::clamp(int(float(requested) * fan_ramp_factor + 0.5f), 0, 100);
            if (count_scaled)
                DBG_COUNT("FAN_BAND_RAMP_SCALED");
        }
        return floored_fan(std::clamp(requested, requested_fan_speed_limits.min_speed,
                                      requested_fan_speed_limits.max_speed),
                           m_current_extruder, count_scaled);
    };

    auto change_extruder_set_fan = [this, layer_id, layer_time, &new_gcode, &bridge_fan_control, &bridge_fan_speed,
                                    &emitted_fan_speed, &requested_fan_speed_limits, &fan_ramp_factor,
                                    &limited_fan_speed, &floored_fan, &confirmed_fan_speed, &part_fan_unconfirmed,
                                    &restate_due, &queue_restate](const int requested_fan_speed = -1)
    {
#define EXTRUDER_CONFIG(OPT) m_config.OPT.get_at(m_current_extruder)
        const int min_fan_speed = EXTRUDER_CONFIG(min_fan_speed);
        // Is the fan speed ramp enabled?
        const int full_fan_speed_layer = EXTRUDER_CONFIG(full_fan_speed_layer);
        int disable_fan_first_layers = EXTRUDER_CONFIG(disable_fan_first_layers);
        int fan_speed_new = EXTRUDER_CONFIG(fan_always_on) ? min_fan_speed : 0;

        requested_fan_speed_limits = {fan_speed_new, 100};
        fan_ramp_factor = 1.f;

        if (disable_fan_first_layers <= 0 && full_fan_speed_layer > 0)
        {
            // When ramping up fan speed from disable_fan_first_layers to full_fan_speed_layer, force disable_fan_first_layers above zero,
            // so there will be a zero fan speed at least at the 1st layer.
            disable_fan_first_layers = 1;
        }
        if (int(layer_id) >= disable_fan_first_layers)
        {
            int max_fan_speed = EXTRUDER_CONFIG(max_fan_speed);
            float slowdown_below_layer_time = float(EXTRUDER_CONFIG(slowdown_below_layer_time));
            float fan_below_layer_time = float(EXTRUDER_CONFIG(fan_below_layer_time));
            if (EXTRUDER_CONFIG(cooling))
            {
                if (layer_time < slowdown_below_layer_time)
                {
                    // Layer time very short. Enable the fan to a full throttle.
                    fan_speed_new = max_fan_speed;
                    requested_fan_speed_limits.min_speed = max_fan_speed;
                }
                else if (layer_time < fan_below_layer_time)
                {
                    // Layer time quite short. Enable the fan proportionally according to the current layer time.
                    assert(layer_time >= slowdown_below_layer_time);
                    const double t = (layer_time - slowdown_below_layer_time) /
                                     (fan_below_layer_time - slowdown_below_layer_time);

                    fan_speed_new = int(floor(t * min_fan_speed + (1. - t) * max_fan_speed) + 0.5);
                    requested_fan_speed_limits.min_speed = fan_speed_new;
                }
            }

            bridge_fan_speed = EXTRUDER_CONFIG(bridge_fan_speed);
            if (int(layer_id) >= disable_fan_first_layers && int(layer_id) + 1 < full_fan_speed_layer)
            {
                // Ramp up the fan speed from disable_fan_first_layers to full_fan_speed_layer.
                const float factor = float(int(layer_id + 1) - disable_fan_first_layers) /
                                     float(full_fan_speed_layer - disable_fan_first_layers);

                fan_speed_new = std::clamp(int(float(fan_speed_new) * factor + 0.5f), 0, 100);
                bridge_fan_speed = std::clamp(int(float(bridge_fan_speed) * factor + 0.5f), 0, 100);
                // The floor is the ramped layer speed; a dynamic request is scaled by the same factor
                requested_fan_speed_limits.min_speed = std::min(requested_fan_speed_limits.min_speed, fan_speed_new);
                fan_ramp_factor = factor;
            }

#undef EXTRUDER_CONFIG
            bridge_fan_control = bridge_fan_speed > fan_speed_new;
            // A marker's call recomputes the layer's bridge fan unchanged, so only a call without a
            // request counts its raise
            bridge_fan_speed = floored_fan(bridge_fan_speed, m_current_extruder, requested_fan_speed < 0);
        }
        else
        { // fan disabled
            bridge_fan_control = false;
            bridge_fan_speed = 0;
            fan_speed_new = 0;
            requested_fan_speed_limits.max_speed = 0;
        }

        requested_fan_speed_limits.min_speed = std::min(requested_fan_speed_limits.min_speed,
                                                        requested_fan_speed_limits.max_speed);
        if (requested_fan_speed >= 0)
            fan_speed_new = limited_fan_speed(requested_fan_speed, true);
        else
            fan_speed_new = floored_fan(fan_speed_new, m_current_extruder, true);

        m_fan_speed = fan_speed_new;
        if (fan_speed_new != emitted_fan_speed)
        {
            emitted_fan_speed = fan_speed_new;
            new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_config.gcode_comments, fan_speed_new);
            confirmed_fan_speed = fan_speed_new;
            part_fan_unconfirmed = false;
        }
        else if (restate_due(fan_speed_new))
            queue_restate(fan_speed_new);
    };

    const char *pos = gcode.c_str();
    int current_feedrate = 0;

    // Compute baseline fan speed, bridge_fan_control, and bridge_fan_speed for this layer.
    // When manual fan controls are active AND past disable_fan_first_layers, suppress the
    // M106 emission - per-feature _SET_FAN_SPEED markers will set fan speed instead.
    // For first N layers, we still emit M106 S0 to ensure fan is off.
    bool manual_fan_active = m_config.enable_manual_fan_speeds.get_at(m_current_extruder);
    int disable_first = m_config.disable_fan_first_layers.get_at(m_current_extruder);
    // Mirror the bump logic inside change_extruder_set_fan so our threshold matches
    if (disable_first <= 0 && m_config.full_fan_speed_layer.get_at(m_current_extruder) > 0)
        disable_first = 1;
    size_t gcode_before = new_gcode.size();
    const int emitted_before = emitted_fan_speed;
    const int confirmed_before = confirmed_fan_speed;
    change_extruder_set_fan();
    if (manual_fan_active && int(layer_id) >= disable_first)
    {
        // Undo the M106 emission; bridge_fan_control/bridge_fan_speed are already computed.
        // The fan is still at what was last emitted, so the tracked state goes back too;
        // otherwise a following per-feature marker equal to the un-emitted value is skipped.
        new_gcode.resize(gcode_before);
        emitted_fan_speed = emitted_before;
        confirmed_fan_speed = confirmed_before;
    }

    const CoolingLine *line_waiting_for_split = nullptr;

    // Initialize mini time estimator for physics-based time calculation
    MiniTimeEstimator time_estimator(m_config, m_machine_limits, m_current_extruder);

    struct EmittedMove
    {
        size_t gcode_start;   // Position in new_gcode where this move starts
        size_t gcode_end;     // Position in new_gcode where this move ends
        float length;         // Move length in mm
        float feedrate;       // Feedrate in mm/min
        float time;           // Calculated time in seconds (with physics)
        FanRampMoveType type; // Move type for different time estimation
        // For segment splitting: the machine state before this move and the feedrate in force on it
        FanRampShadow start;
        float modal_feedrate;
    };
    std::vector<EmittedMove> emitted_moves;

    bool bridge_ramp_done = false; // Track if we've already done early ramp for current bridge region
    GCodeExtrusionRole current_feature_role = GCodeExtrusionRole::None;

    // Track current position for the move lengths of the ramp's time estimate. The split itself reads
    // m_ramp_shadow, which follows every line.
    float track_x = 0.0f, track_y = 0.0f;
    bool have_track_pos = false;

    for (size_t line_idx = 0; line_idx < lines.size(); ++line_idx)
    {
        const CoolingLine *line = lines[line_idx];
        const char *line_start = gcode.c_str() + line->line_start;
        const char *line_end = gcode.c_str() + line->line_end;

        if (line_start > pos)
        {
            if (line_waiting_for_split != nullptr &&
                line_waiting_for_split->move_segments.front().line_start == size_t(pos - gcode.c_str()) &&
                line_waiting_for_split->move_segments.back().line_end == line->line_start)
            {
                assert(!line_waiting_for_split->move_segments.empty());

                // We need to split CoolingLine into two parts with different feedrates.
                const float segments_total_length = std::accumulate(line_waiting_for_split->move_segments.begin(),
                                                                    line_waiting_for_split->move_segments.end(), 0.f,
                                                                    [](float sum, const GCodeMoveSegment &segment)
                                                                    { return sum + segment.length; });
                const float split_segments_at_length = segments_total_length -
                                                       line_waiting_for_split->non_adjustable_length;

                float accumulated_length = 0.f;
                auto segment_it = line_waiting_for_split->move_segments.cbegin();
                for (; segment_it != line_waiting_for_split->move_segments.cend() &&
                       accumulated_length + segment_it->length <= split_segments_at_length;
                     ++segment_it)
                {
                    const char *seg_start = gcode.c_str() + segment_it->line_start;
                    const char *seg_end = gcode.c_str() + segment_it->line_end;
                    new_gcode.append(seg_start, seg_end - seg_start);
                    track_m106_in_content(seg_start, seg_end);
                    accumulated_length += segment_it->length;
                }

                if (segment_it != line_waiting_for_split->move_segments.cend())
                {
                    const GCodeMoveSegment &segment = *segment_it;
                    const float split_at_length = split_segments_at_length - accumulated_length;

                    if (split_at_length >= segment.length - SEGMENT_SPLIT_EPSILON)
                    {
                        const char *seg_start = gcode.c_str() + segment_it->line_start;
                        const char *seg_end = gcode.c_str() + segment_it->line_end;
                        new_gcode.append(seg_start, seg_end - seg_start);
                        track_m106_in_content(seg_start, seg_end);
                        ++segment_it;

                        if (segment_it != line_waiting_for_split->move_segments.cend())
                        {
                            inject_feedrate(new_gcode, emit_feedrate(line_waiting_for_split->feedrate_original));
                        }
                    }
                    else if (split_at_length <= SEGMENT_SPLIT_EPSILON)
                    {
                        inject_feedrate(new_gcode, emit_feedrate(line_waiting_for_split->feedrate_original));
                        const char *seg_start = gcode.c_str() + segment_it->line_start;
                        const char *seg_end = gcode.c_str() + segment_it->line_end;
                        new_gcode.append(seg_start, seg_end - seg_start);
                        track_m106_in_content(seg_start, seg_end);
                        ++segment_it;
                    }
                    else
                    {
                        const std::pair<std::string, std::string> segment_parts =
                            segment.is_arc()
                                ? split_arc_segment(segment, split_at_length, m_config.use_relative_e_distances)
                                : split_linear_segment(segment, split_at_length, m_config.use_relative_e_distances);
                        new_gcode += segment_parts.first;

                        // Change the feedrate for the second part.
                        inject_feedrate(new_gcode, emit_feedrate(line_waiting_for_split->feedrate_original));

                        new_gcode += segment_parts.second;

                        ++segment_it;
                    }
                }

                for (; segment_it != line_waiting_for_split->move_segments.end(); ++segment_it)
                {
                    const char *seg_start = gcode.c_str() + segment_it->line_start;
                    const char *seg_end = gcode.c_str() + segment_it->line_end;
                    new_gcode.append(seg_start, seg_end - seg_start);
                    track_m106_in_content(seg_start, seg_end);
                }

                // The rewritten segments end where their source lines end
                advance_ramp_shadow_over(pos, line_start);
                line_waiting_for_split = nullptr;
            }
            else
            {
                // Simply append the gap content (fan commands are now inserted at the start of the loop)
                size_t gap_start_pos = new_gcode.size();
                new_gcode.append(pos, line_start - pos);

                // Track any M106/M107 in the appended gap content
                track_m106_in_content(pos, line_start);

                // Parse gap content for moves and markers
                const char *gap_ptr = pos;
                float last_x = track_x, last_y = track_y;
                bool have_last_pos = have_track_pos;

                while (gap_ptr < line_start)
                {
                    // Find start of line
                    const char *gap_line_start = gap_ptr;
                    // Find end of line
                    while (gap_ptr < line_start && *gap_ptr != '\n')
                        ++gap_ptr;
                    size_t line_len = gap_ptr - gap_line_start;
                    if (gap_ptr < line_start)
                        ++gap_ptr; // skip newline

                    // Check for ;TYPE: marker to track current feature type
                    if (line_len > 6 && strncmp(gap_line_start, ";TYPE:", 6) == 0)
                    {
                        // Extract feature type (everything after ";TYPE:" until newline)
                        current_feature_role = string_to_gcode_extrusion_role(
                            std::string_view(gap_line_start + 6, line_len - 6));
                    }
                    // Check for G10 (firmware retract)
                    else if (line_len >= 3 && gap_line_start[0] == 'G' && gap_line_start[1] == '1' &&
                             gap_line_start[2] == '0' &&
                             (line_len == 3 || gap_line_start[3] == ' ' || gap_line_start[3] == ';' ||
                              gap_line_start[3] == '\n'))
                    {
                        // G10 firmware retract - estimate time
                        float retract_time = time_estimator.estimate_full_retract_time();
                        if (retract_time > 0.0f)
                        {
                            size_t line_offset = gap_line_start - pos;
                            emitted_moves.push_back({gap_start_pos + line_offset, gap_start_pos + (gap_ptr - pos),
                                                     0.0f, // No XY length
                                                     0.0f, // No feedrate for retract
                                                     retract_time, FanRampMoveType::Retract, m_ramp_shadow, 0.0f});
                        }
                    }
                    // Check for G11 (firmware unretract)
                    else if (line_len >= 3 && gap_line_start[0] == 'G' && gap_line_start[1] == '1' &&
                             gap_line_start[2] == '1' &&
                             (line_len == 3 || gap_line_start[3] == ' ' || gap_line_start[3] == ';' ||
                              gap_line_start[3] == '\n'))
                    {
                        // G11 firmware unretract - estimate time
                        float unretract_time = time_estimator.estimate_full_unretract_time();
                        if (unretract_time > 0.0f)
                        {
                            size_t line_offset = gap_line_start - pos;
                            emitted_moves.push_back({gap_start_pos + line_offset, gap_start_pos + (gap_ptr - pos),
                                                     0.0f, // No XY length
                                                     0.0f, // No feedrate for unretract
                                                     unretract_time, FanRampMoveType::Unretract, m_ramp_shadow, 0.0f});
                        }
                    }
                    // Check if this is a G0 (travel) or G1 (extrude/travel) line with coordinates
                    else if (line_len > 3 && gap_line_start[0] == 'G' &&
                             (gap_line_start[1] == '0' || gap_line_start[1] == '1') && gap_line_start[2] == ' ')
                    {
                        bool is_travel = (gap_line_start[1] == '0');
                        float x = 0, y = 0;
                        bool has_x = false, has_y = false, has_e = false;
                        float line_feedrate = 0;

                        // Parse X, Y, E, F from the line
                        for (const char *p = gap_line_start + 3; p < gap_line_start + line_len; ++p)
                        {
                            if (*p == 'X')
                            {
                                x = strtof(p + 1, nullptr);
                                has_x = true;
                            }
                            else if (*p == 'Y')
                            {
                                y = strtof(p + 1, nullptr);
                                has_y = true;
                            }
                            else if (*p == 'E')
                            {
                                has_e = true;
                            }
                            else if (*p == 'F')
                            {
                                line_feedrate = strtof(p + 1, nullptr);
                                current_feedrate = int(line_feedrate);
                            }
                        }

                        // G0 is always travel, G1 without E is also travel
                        is_travel = is_travel || !has_e;

                        // If we have X or Y coordinates and previous position, calculate length
                        if ((has_x || has_y) && have_last_pos)
                        {
                            float new_x = has_x ? x : last_x;
                            float new_y = has_y ? y : last_y;
                            float dx = new_x - last_x;
                            float dy = new_y - last_y;
                            float length = sqrtf(dx * dx + dy * dy);

                            if (length > 0.01f)
                            { // Only track moves with meaningful length
                                // Use appropriate feedrate: travel speed for G0, current feedrate for G1
                                float effective_feedrate_mmmin = is_travel ? (time_estimator.travel_speed() * 60.0f)
                                                                           : float(current_feedrate);
                                if (line_feedrate > 0)
                                    effective_feedrate_mmmin = line_feedrate;

                                float feedrate_mms = effective_feedrate_mmmin / 60.0f;
                                float move_time = time_estimator.estimate_move_time(length, feedrate_mms, is_travel);

                                size_t line_offset = gap_line_start - pos;
                                emitted_moves.push_back({gap_start_pos + line_offset, gap_start_pos + (gap_ptr - pos),
                                                         length, effective_feedrate_mmmin, move_time,
                                                         is_travel ? FanRampMoveType::Travel : FanRampMoveType::Extrude,
                                                         m_ramp_shadow, float(current_feedrate)});
                            }
                            last_x = new_x;
                            last_y = new_y;
                        }
                        else if (has_x || has_y)
                        {
                            // First position - just record it
                            if (has_x)
                                last_x = x;
                            if (has_y)
                                last_y = y;
                            have_last_pos = true;
                        }
                    }
                    advance_ramp_shadow(std::string_view(gap_line_start, line_len));
                }
                // Update global position tracking
                track_x = last_x;
                track_y = last_y;
                have_track_pos = have_last_pos;
            }
        }

        if (line->type & CoolingLine::TYPE_SET_TOOL)
        {
            bool restate_after_tool = false;
            unsigned int new_extruder = 0;
            auto res = std::from_chars(line_start + m_toolchange_prefix.size(), line_end, new_extruder);
            if (res.ec != std::errc::invalid_argument && new_extruder != m_current_extruder)
            {
                m_current_extruder = new_extruder;
                // A tool change may move the head and the new tool's E is its own: nothing is known until a
                // move or a G92 restates each axis. Also covers a tool change prefix that is an M code.
                if (m_ramp_shadow.x_known && m_ramp_shadow.y_known)
                    DBG_COUNT("FAN_RAMP_POSITION_LOST");
                m_ramp_shadow.x_known = false;
                m_ramp_shadow.y_known = false;
                m_ramp_shadow.z_known = false;
                m_ramp_shadow.e_known = false;
                manual_fan_active = m_config.enable_manual_fan_speeds.get_at(m_current_extruder);
                size_t gcode_before_tool = new_gcode.size();
                const int emitted_before_tool = emitted_fan_speed;
                const bool unconfirmed_before_tool = part_fan_unconfirmed;
                const int confirmed_before_tool = confirmed_fan_speed;
                // The tool change's own command is decided on emitted_fan_speed alone
                part_fan_unconfirmed = false;
                change_extruder_set_fan();
                if (manual_fan_active)
                {
                    new_gcode.resize(gcode_before_tool);
                    emitted_fan_speed = emitted_before_tool;
                    part_fan_unconfirmed = unconfirmed_before_tool;
                    confirmed_fan_speed = confirmed_before_tool;
                }
                else if (new_gcode.size() == gcode_before_tool)
                {
                    // Nothing written: a speed due again is written after the tool selection
                    part_fan_unconfirmed = unconfirmed_before_tool;
                    confirmed_fan_speed = confirmed_before_tool;
                    restate_after_tool = restate_due(emitted_fan_speed);
                }
            }
            new_gcode.append(line_start, line_end - line_start);
            if (restate_after_tool)
                queue_restate(emitted_fan_speed);
        }
        else if (line->type & CoolingLine::TYPE_SET_FAN_SPEED)
        {
            change_extruder_set_fan(line->fan_speed);
        }
        else if (line->type & CoolingLine::TYPE_RESET_FAN_SPEED)
        {
            if (!manual_fan_active)
                change_extruder_set_fan();
        }
        else if (line->type & CoolingLine::TYPE_BRIDGE_FAN_START)
        {
            // Do early ramp-up for Bridge infill and Overhang perimeter
            // And only once per bridge region (not for every bridge marker)
            bool is_bridge_infill = (current_feature_role == GCodeExtrusionRole::BridgeInfill);
            bool is_overhang_perimeter = (current_feature_role == GCodeExtrusionRole::OverhangPerimeter);
            bool is_serpentine_overhang = (current_feature_role == GCodeExtrusionRole::SerpentineOverhang);

            // Fan ramp unsupported on firmware with non-standard fan commands (M126/M127, M106 P)
            bool fan_ramp_supported = (m_config.gcode_flavor != gcfMakerWare && m_config.gcode_flavor != gcfSailfish &&
                                       m_config.gcode_flavor != gcfMach3 && m_config.gcode_flavor != gcfMachinekit);
            bool bridge_spinup_enabled = fan_ramp_supported &&
                                         m_config.fan_spinup_bridge_infill.get_at(m_current_extruder);
            // An external overhang perimeter's region reads its own spin-up flag, an inner one's the
            // overhang perimeter flag
            const ConfigOptionBools &overhang_spinup = (line->type & CoolingLine::TYPE_BRIDGE_FAN_START_EXTERNAL)
                                                           ? m_config.fan_spinup_overhang_external_perimeter
                                                           : m_config.fan_spinup_overhang_perimeter;
            bool overhang_spinup_enabled = fan_ramp_supported && overhang_spinup.get_at(m_current_extruder);
            bool serpentine_overhang_spinup_enabled = fan_ramp_supported &&
                                                      m_config.fan_spinup_serpentine_overhang.get_at(
                                                          m_current_extruder);
            bool needs_early_ramp = (is_bridge_infill && bridge_spinup_enabled) ||
                                    (is_overhang_perimeter && overhang_spinup_enabled) ||
                                    (is_serpentine_overhang && serpentine_overhang_spinup_enabled);
            bool did_early_ramp = false;

            // The SET_FAN_SPEED marker comes after BRIDGE_FAN_START in the G-code, so the target
            // fan speed is found by looking ahead in the lines vector
            int upcoming_fan_speed = -1;
            for (size_t i = line_idx + 1; i < lines.size(); ++i)
            {
                if (lines[i]->type & CoolingLine::TYPE_SET_FAN_SPEED)
                {
                    upcoming_fan_speed = lines[i]->fan_speed;
                    break;
                }
                // Stop at end of this bridge region or start of next
                if ((lines[i]->type & CoolingLine::TYPE_BRIDGE_FAN_END) ||
                    (lines[i]->type & CoolingLine::TYPE_BRIDGE_FAN_START))
                {
                    break;
                }
            }

            // Use upcoming fan speed if found, otherwise use bridge_fan_speed from config. The generator
            // states the fan speed inside every overhang perimeter region (its dynamic band, its manual
            // speed, or the overhang perimeter fan), so an overhang region without one is a defect upstream.
            if (upcoming_fan_speed < 0 && (is_overhang_perimeter || is_serpentine_overhang))
                DBG_COUNT("FAN_BRIDGE_OVERHANG_WITHOUT_MARKER");
            // The upcoming speed is limited as its marker will limit it, so the region opens with the speed
            // the marker then keeps
            int target_fan_speed = (upcoming_fan_speed >= 0) ? limited_fan_speed(upcoming_fan_speed, false)
                                                             : bridge_fan_speed;

            // bridge_fan_control compares the bridge speed with the automatic layer speed, which
            // manual mode never emits; there the ramp is decided by the target against the fan's
            // actual state alone.
            const bool ramp_allowed = manual_fan_active || bridge_fan_control;
            // After a line for another fan the target is written again where it equals emitted_fan_speed and a
            // differing speed would be written at this marker
            if (target_fan_speed == emitted_fan_speed &&
                (needs_early_ramp ? (ramp_allowed && !bridge_ramp_done) : bridge_fan_control) &&
                restate_due(target_fan_speed))
                queue_restate(target_fan_speed);
            if (ramp_allowed && target_fan_speed != emitted_fan_speed && !bridge_ramp_done && needs_early_ramp)
            {
                // Get spinup time from estimator
                const FanRampEstimator &estimator =
                    m_fan_ramp_estimators[m_current_extruder < m_fan_ramp_estimators.size() ? m_current_extruder : 0];

                if (estimator.enabled() && !emitted_moves.empty())
                {
                    // Calculate ramp time needed using physics-based transition time
                    float ramp_time = estimator.transition_time(emitted_fan_speed, target_fan_speed);

                    if (ramp_time > 0.05f)
                    { // Only bother if ramp time is significant
                        // Walk backwards through emitted moves to find the insertion point
                        // We need to check 10% tolerance: if inserting BEFORE or AFTER a move
                        // creates >10% error, we must split the move
                        float accumulated_time = 0.f;
                        size_t split_move_idx = emitted_moves.size();
                        float time_before = 0.f; // Time if we insert before the target move
                        float time_after = 0.f;  // Time if we insert after the target move
                        bool need_segment_split = false;
                        float split_fraction = 0.f; // Fraction into the move where we should split

                        for (size_t i = emitted_moves.size(); i > 0; --i)
                        {
                            const EmittedMove &move = emitted_moves[i - 1];
                            time_before = accumulated_time;            // Time if we insert at START of this move
                            time_after = accumulated_time + move.time; // Time if we insert at END of this move

                            if (time_after >= ramp_time)
                            {
                                // The split point is within or at the boundary of this move
                                split_move_idx = i - 1;

                                // Check if boundaries are within 10% tolerance
                                float overage_threshold = ramp_time * 1.03f;  // 3% more than needed
                                float underage_threshold = ramp_time * 0.97f; // 3% less than needed

                                bool insert_before_ok = (time_before >= underage_threshold);
                                bool insert_after_ok = (time_after <= overage_threshold);

                                // Decide where to insert
                                if (insert_after_ok)
                                {
                                    // Inserting at the start of this move (after the previous move) is fine
                                    // time_after is within tolerance
                                    need_segment_split = false;
                                }
                                else if (insert_before_ok && i > 1)
                                {
                                    // Inserting before this move is fine, use the previous move's end
                                    split_move_idx = i - 1; // Stay at this move but insert at its start
                                    need_segment_split = false;
                                }
                                else if (move.length > 1.0f && move.type != FanRampMoveType::Retract &&
                                         move.type != FanRampMoveType::Unretract)
                                {
                                    // Neither boundary is acceptable - need to split
                                    // Calculate exact split point
                                    float needed_from_this_move = ramp_time - time_before;
                                    split_fraction = 1.0f - (needed_from_this_move / move.time);
                                    split_fraction = std::clamp(split_fraction, 0.05f, 0.95f);
                                    need_segment_split = true;
                                }
                                else
                                {
                                    // Can't split (retract, or too short) - use best available boundary
                                    DBG_COUNT("FAN_RAMP_PLACED_UNSPLIT");
                                    need_segment_split = false;
                                }
                                break;
                            }
                            accumulated_time += move.time;
                        }

                        if (split_move_idx < emitted_moves.size())
                        {
                            const EmittedMove &split_move = emitted_moves[split_move_idx];
                            size_t insert_pos = split_move.gcode_start;

                            // Can't rewind past a fan-off command (M107 or M106 S0)
                            float actual_ramp_time = ramp_time;
                            bool replace_m106 = false;
                            // The matched line is for another fan: it stays and the ramp's command follows it
                            bool keep_matched_line = false;
                            bool abort_ramp = false;

                            // The fan command lines between insert_pos and the current position
                            const RampWindowFanLines window_lines = ramp_window_fan_lines(new_gcode, insert_pos);

                            if (window_lines.fan_off)
                            {
                                DBG_COUNT("FAN_RAMP_ABORTED_FAN_OFF");
                                abort_ramp = true;
                                emitted_moves.clear();
                            }
                            else
                            {
                                // The ramp's command replaces the last M106 S line in the window, indent included,
                                // unless that line is for another fan
                                replace_m106 = window_lines.set_line != std::string::npos;

                                if (replace_m106)
                                {
                                    insert_pos = window_lines.set_line;
                                    actual_ramp_time = 0.f;
                                    for (const auto &move : emitted_moves)
                                    {
                                        if (move.gcode_start >= insert_pos)
                                            actual_ramp_time += move.time;
                                    }
                                    const size_t matched_line_end = new_gcode.find('\n', insert_pos);
                                    if (matched_line_end != std::string::npos &&
                                        fan_line_names_other_fan(std::string_view(new_gcode).substr(
                                                                     window_lines.set_command,
                                                                     matched_line_end - window_lines.set_command),
                                                                 m_config.gcode_flavor.value))
                                    {
                                        DBG_COUNT("FAN_RAMP_KEPT_OTHER_FAN_LINE");
                                        keep_matched_line = true;
                                        insert_pos = matched_line_end + 1;
                                    }
                                }
                            }

                            if (!abort_ramp)
                            {
                                // Generate the M106 command with timing comment
                                std::string fan_cmd = GCodeWriter::set_fan(m_config.gcode_flavor,
                                                                           m_config.gcode_comments, target_fan_speed);
                                if (!fan_cmd.empty() && fan_cmd.back() == '\n')
                                {
                                    fan_cmd.pop_back();
                                }

                                char comment_buf[128];
                                snprintf(comment_buf, sizeof(comment_buf), " ; Ramping %.3fs before %s\n",
                                         actual_ramp_time,
                                         gcode_extrusion_role_to_string(current_feature_role).c_str());
                                fan_cmd += comment_buf;
                                std::string segment_first_part;
                                std::string segment_second_part;
                                std::string feedrate_for_split;

                                // If we need to split the segment, generate the two parts. A move that cannot
                                // be split exactly is not split: the fan command goes before it, so the ramp
                                // starts early by part of the move.
                                if (!replace_m106 && need_segment_split && split_move.length > 1.0f)
                                {
                                    std::string_view orig_line(new_gcode.data() + split_move.gcode_start,
                                                               split_move.gcode_end - split_move.gcode_start);

                                    // Find line end (without trailing newline)
                                    size_t line_end_pos = orig_line.find('\n');
                                    if (line_end_pos != std::string_view::npos)
                                        orig_line = orig_line.substr(0, line_end_pos);

                                    switch (build_ramp_split(orig_line, split_move.start, split_fraction,
                                                             m_config.use_relative_e_distances.value, m_extrusion_axis,
                                                             split_move.modal_feedrate, current_feedrate,
                                                             feedrate_for_split, segment_first_part,
                                                             segment_second_part))
                                    {
                                    case RampSplit::Split:
                                        DBG_COUNT("FAN_RAMP_SPLIT");
                                        break;
                                    case RampSplit::NoPosition:
                                        DBG_COUNT("FAN_RAMP_SPLIT_SKIPPED_NO_POSITION");
                                        need_segment_split = false;
                                        break;
                                    case RampSplit::NoE:
                                        DBG_COUNT("FAN_RAMP_SPLIT_SKIPPED_NO_E");
                                        need_segment_split = false;
                                        break;
                                    case RampSplit::Unmodelled:
                                        DBG_COUNT("FAN_RAMP_SPLIT_SKIPPED_UNMODELLED");
                                        need_segment_split = false;
                                        break;
                                    case RampSplit::ZeroLength:
                                        DBG_COUNT("FAN_RAMP_SPLIT_SKIPPED_ZERO_LENGTH");
                                        need_segment_split = false;
                                        break;
                                    case RampSplit::InexactE:
                                        DBG_COUNT("FAN_RAMP_SPLIT_SKIPPED_E_INEXACT");
                                        need_segment_split = false;
                                        break;
                                    }
                                }

                                // Build modified G-code
                                std::string new_gcode_modified;
                                new_gcode_modified.reserve(new_gcode.size() + fan_cmd.size() +
                                                           segment_first_part.size() + segment_second_part.size());

                                // Copy up to insert_pos
                                new_gcode_modified.append(new_gcode, 0, insert_pos);
                                // The length of the old text that follows the ramp's command unchanged
                                size_t tail_len = 0;

                                if (replace_m106 && !keep_matched_line)
                                {
                                    // Replace existing M106 - add our command, skip old M106 line
                                    new_gcode_modified += fan_cmd;
                                    size_t line_end = new_gcode.find('\n', insert_pos);
                                    if (line_end != std::string::npos)
                                    {
                                        new_gcode_modified.append(new_gcode, line_end + 1, std::string::npos);
                                        tail_len = new_gcode.size() - (line_end + 1);
                                    }
                                }
                                else if (need_segment_split &&
                                         (!segment_first_part.empty() || !feedrate_for_split.empty()))
                                {
                                    // Split a G1 move: feedrate + first_part + M106 + second_part
                                    if (!feedrate_for_split.empty())
                                        inject_feedrate(new_gcode_modified, feedrate_for_split);
                                    new_gcode_modified += segment_first_part;
                                    new_gcode_modified += fan_cmd;
                                    new_gcode_modified += segment_second_part;

                                    // Skip the original line when copying the rest
                                    size_t orig_line_end = new_gcode.find('\n', split_move.gcode_start);
                                    if (orig_line_end != std::string::npos)
                                    {
                                        new_gcode_modified.append(new_gcode, orig_line_end + 1, std::string::npos);
                                        tail_len = new_gcode.size() - (orig_line_end + 1);
                                    }
                                }
                                else
                                {
                                    // Simple insert at the start of the move, or after a kept line for another fan
                                    new_gcode_modified += fan_cmd;
                                    new_gcode_modified.append(new_gcode, insert_pos, std::string::npos);
                                    tail_len = new_gcode.size() - insert_pos;
                                }

                                new_gcode = std::move(new_gcode_modified);
                                const GCodeFlavor flavor = m_config.gcode_flavor.value;
                                // Queued commands after the ramp's command are not written: it states the fan
                                const size_t tail_begin = new_gcode.size() - tail_len;
                                size_t dropped = restates_queued > 0 ? drop_queued_restates(new_gcode, tail_begin) : 0;
                                // A line for another fan between the ramp's command and the feature: the target
                                // is written again at the feature
                                const bool line_after_ramp = (part_fan_unconfirmed || dropped > 0) &&
                                                             other_fan_line_from(new_gcode, tail_begin, flavor);
                                restates_queued -= dropped;
                                emitted_fan_speed = target_fan_speed;
                                confirmed_fan_speed = target_fan_speed;
                                part_fan_unconfirmed = false;
                                bridge_ramp_done = true;
                                did_early_ramp = true;
                                emitted_moves.clear(); // Positions are now invalid
                                if (line_after_ramp)
                                {
                                    DBG_COUNT("FAN_RAMP_RESTATED_AT_FEATURE");
                                    queue_restate(target_fan_speed);
                                }
                            } // !abort_ramp
                        }
                    }
                }

                // If we tried early ramp but it didn't happen, fallback
                if (needs_early_ramp && !did_early_ramp && emitted_fan_speed != target_fan_speed)
                {
                    DBG_COUNT("FAN_RAMP_FALLBACK_AT_FEATURE");
                    new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_config.gcode_comments, target_fan_speed);
                    emitted_fan_speed = target_fan_speed;
                    confirmed_fan_speed = target_fan_speed;
                    part_fan_unconfirmed = false;
                    bridge_ramp_done = true;
                }
            }

            // For other bridge fan features not handled above, just set the fan normally
            if (!needs_early_ramp && bridge_fan_control && target_fan_speed != emitted_fan_speed)
            {
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_config.gcode_comments, target_fan_speed);
                emitted_fan_speed = target_fan_speed;
                confirmed_fan_speed = target_fan_speed;
                part_fan_unconfirmed = false;
            }
        }
        else if (line->type & CoolingLine::TYPE_BRIDGE_FAN_END)
        {
            bridge_ramp_done = false;

            // Manual fan: _SET_FAN_SPEED markers handle all transitions
            if (!manual_fan_active)
            {
                // Only reset fan at true bridge boundaries, not between same-feature islands, and not
                // when the next path states its own fan speed before it extrudes: that marker sets the
                // fan, so the travel between does not dip to the layer's speed and back.
                bool skip_reset = false;
                for (size_t i = line_idx + 1; i < lines.size(); ++i)
                {
                    if (lines[i]->type & (CoolingLine::TYPE_BRIDGE_FAN_START | CoolingLine::TYPE_SET_FAN_SPEED))
                    {
                        skip_reset = true;
                        break;
                    }
                    // An extrusion of a path with no marker of its own prints at the layer's speed. The
                    // block's speed line (G1 F with _EXTRUDE_SET_SPEED) carries the sum of its moves'
                    // lengths and is not itself a move, so only a move line without an F word counts.
                    const bool extrusion_move = (lines[i]->type & (CoolingLine::TYPE_G1 | CoolingLine::TYPE_G2G3)) &&
                                                !(lines[i]->type & CoolingLine::TYPE_HAS_F) &&
                                                lines[i]->adjustable_length > 0.f;
                    if ((lines[i]->type & (CoolingLine::TYPE_RESET_FAN_SPEED | CoolingLine::TYPE_EXTRUDE_END)) ||
                        extrusion_move)
                        break;
                }

                if (!skip_reset)
                    change_extruder_set_fan();
            }
        }
        else if (line->type & CoolingLine::TYPE_EXTRUDE_END)
        {
            // Just remove this comment.
        }
        else if (line->type &
                 (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_ADJUSTABLE_EMPTY |
                  CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_INTERNAL_PERIMETER |
                  CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER | CoolingLine::TYPE_WIPE | CoolingLine::TYPE_HAS_F))
        {
            size_t move_start_pos = new_gcode.size();

            // Find the start of a comment, or roll to the end of line.
            const char *end = line_start;
            for (; end < line_end && *end != ';'; ++end)
                ;
            // Find the 'F' word.
            const char *fpos = strstr(line_start + 2, " F") + 2;
            int new_feedrate = current_feedrate;
            // Modify the F word of the current G-code line.
            bool modify = false;
            // Remove the F word from the current G-code line.
            bool remove = false;
            assert(fpos != nullptr);
            if (line->slowdown)
            {
                new_feedrate = int(floor(60. * line->feedrate + 0.5));
            }
            else
            {
                std::from_chars(fpos, line_end, new_feedrate);
            }

            if (new_feedrate == current_feedrate)
            {
                // No need to change the F value.
                if ((line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_ADJUSTABLE_EMPTY |
                                   CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER |
                                   CoolingLine::TYPE_WIPE)) ||
                    line->length() == 0.)
                {
                    // Feedrate does not change and this line does not move the print head. Skip the complete G-code line including the G-code comment.
                    end = line_end;
                }
                else
                    // Remove the feedrate from the G0/G1 line. The G-code line may become empty!
                    remove = true;
            }
            else if ((line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_ADJUSTABLE_EMPTY |
                                    CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER |
                                    CoolingLine::TYPE_WIPE)) ||
                     line->length() == 0.)
            {
                // Different feedrate, standalone F-only line (no movement).
                // Use inject_feedrate to remove any prior redundant standalone F lines.
                char buf[64];
                sprintf(buf, "G1 F%d\n", new_feedrate);
                inject_feedrate(new_gcode, std::string(buf));
                current_feedrate = new_feedrate;
                end = line_end;
            }
            else if (line->slowdown)
            {
                // The F value will be overwritten.
                modify = true;
            }
            else
            {
                // The F value is different from current_feedrate, but not slowed down, thus the G-code line will not be modified.
                // Emit the line without the comment.
                new_gcode.append(line_start, end - line_start);
                current_feedrate = new_feedrate;
            }
            if (modify || remove)
            {
                if (modify)
                {
                    // Replace the feedrate.
                    new_gcode.append(line_start, fpos - line_start);
                    current_feedrate = new_feedrate;
                    char buf[64];
                    sprintf(buf, "%d", int(current_feedrate));
                    new_gcode += buf;
                }
                else
                {
                    // Remove the feedrate word.
                    const char *f = fpos;
                    // Roll the pointer before the 'F' word.
                    for (f -= 2; f > line_start && (*f == ' ' || *f == '\t'); --f)
                        ;
                    // Append up to the F word, without the trailing whitespace.
                    new_gcode.append(line_start, f - line_start + 1);
                }
                // Skip the non-whitespaces of the F parameter up the comment or end of line.
                for (; fpos != end && *fpos != ' ' && *fpos != ';' && *fpos != '\n'; ++fpos)
                    ;
                // Append the rest of the line without the comment.
                if (remove && (fpos == end || *fpos == '\n') &&
                    (new_gcode == "G1" || boost::ends_with(new_gcode, "\nG1")))
                {
                    // The G-code line only contained the F word, now it is empty. Remove it completely including the comments.
                    new_gcode.resize(new_gcode.size() - 2);
                    end = line_end;
                }
                else
                {
                    // The G-code line may not be empty yet. Emit the rest of it.
                    new_gcode.append(fpos, end - fpos);
                }
            }
            // Process the rest of the line.
            if (end < line_end)
            {
                if (line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_ADJUSTABLE_EMPTY |
                                  CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_INTERNAL_PERIMETER |
                                  CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER | CoolingLine::TYPE_WIPE))
                {
                    // Process comments, remove ";_EXTRUDE_SET_SPEED", ";_EXTERNAL_PERIMETER", ";_INTERNAL_PERIMETER", ";_WIPE"
                    std::string comment(end, line_end);
                    boost::replace_all(comment, ";_EXTRUDE_SET_SPEED", "");
                    if (line->type & CoolingLine::TYPE_EXTERNAL_PERIMETER)
                    {
                        boost::replace_all(comment, ";_EXTERNAL_PERIMETER", "");
                    }
                    else if (line->type & CoolingLine::TYPE_INTERNAL_PERIMETER ||
                             line->type & CoolingLine::TYPE_FIRST_INTERNAL_PERIMETER)
                    {
                        assert(line->perimeter_index.has_value());
                        boost::replace_all(comment, ";_INTERNAL_PERIMETER" + std::to_string(*line->perimeter_index),
                                           "");
                    }

                    if (line->type & CoolingLine::TYPE_WIPE)
                        boost::replace_all(comment, ";_WIPE", "");
                    new_gcode += comment;
                }
                else
                {
                    // Just attach the rest of the source line.
                    new_gcode.append(end, line_end - end);
                }
            }

            if (line->slowdown && !line->move_segments.empty() && line->non_adjustable_length > 0.f)
            {
                assert(line_waiting_for_split == nullptr);
                line_waiting_for_split = line;
            }

            // Only track if we actually emitted G-code for this move (new_gcode grew)
            // AND the emitted content has actual XY movement (not just a feedrate change)
            // EXTRUDE_SET_SPEED blocks have accumulated length but only emit the feedrate line
            if (line->length() > 0.f && current_feedrate > 0 && new_gcode.size() > move_start_pos)
            {
                // Check if emitted content has X or Y coordinate (not just "G1 F1234")
                std::string_view emitted(new_gcode.data() + move_start_pos, new_gcode.size() - move_start_pos);
                bool has_xy = emitted.find('X') != std::string_view::npos ||
                              emitted.find('Y') != std::string_view::npos;
                if (has_xy)
                {
                    // Parse end position from emitted content
                    float end_x = track_x, end_y = track_y;
                    size_t x_pos = emitted.find('X');
                    size_t y_pos = emitted.find('Y');
                    if (x_pos != std::string_view::npos)
                        end_x = strtof(new_gcode.data() + move_start_pos + x_pos + 1, nullptr);
                    if (y_pos != std::string_view::npos)
                        end_y = strtof(new_gcode.data() + move_start_pos + y_pos + 1, nullptr);

                    // Determine move type
                    bool is_wipe = (line->type & CoolingLine::TYPE_WIPE) != 0;
                    bool is_travel = (line->type & CoolingLine::TYPE_G0) != 0;
                    FanRampMoveType move_type = is_wipe
                                                    ? FanRampMoveType::Wipe
                                                    : (is_travel ? FanRampMoveType::Travel : FanRampMoveType::Extrude);

                    // Use physics-based time estimation
                    float feedrate_mms = float(current_feedrate) / 60.0f;
                    float move_time = time_estimator.estimate_move_time(line->length(), feedrate_mms, is_travel);

                    emitted_moves.push_back({move_start_pos, new_gcode.size(), line->length(), float(current_feedrate),
                                             move_time, move_type, m_ramp_shadow, float(current_feedrate)});

                    // Update position tracking
                    track_x = end_x;
                    track_y = end_y;
                    have_track_pos = true;
                }
            }
        }
        else
        {
            size_t move_start_pos = new_gcode.size();
            new_gcode.append(line_start, line_end - line_start);

            // Check for M106/M107 that wasn't caught by TYPE_SET_FAN_SPEED
            track_m106_in_content(line_start, line_end);

            // Track any G1/G0 move with length for fan rewind calculation
            if ((line->type & (CoolingLine::TYPE_G0 | CoolingLine::TYPE_G1)) && line->length() > 0.f &&
                current_feedrate > 0)
            {
                // Parse end position from emitted content
                std::string_view emitted(new_gcode.data() + move_start_pos, new_gcode.size() - move_start_pos);
                float end_x = track_x, end_y = track_y;
                size_t x_pos = emitted.find('X');
                size_t y_pos = emitted.find('Y');
                if (x_pos != std::string_view::npos)
                    end_x = strtof(new_gcode.data() + move_start_pos + x_pos + 1, nullptr);
                if (y_pos != std::string_view::npos)
                    end_y = strtof(new_gcode.data() + move_start_pos + y_pos + 1, nullptr);

                bool is_travel = (line->type & CoolingLine::TYPE_G0) != 0;
                FanRampMoveType move_type = is_travel ? FanRampMoveType::Travel : FanRampMoveType::Extrude;

                // Use physics-based time estimation
                float feedrate_mms = float(current_feedrate) / 60.0f;
                float move_time = time_estimator.estimate_move_time(line->length(), feedrate_mms, is_travel);

                emitted_moves.push_back({move_start_pos, new_gcode.size(), line->length(), float(current_feedrate),
                                         move_time, move_type, m_ramp_shadow, float(current_feedrate)});

                // Update position tracking
                track_x = end_x;
                track_y = end_y;
                have_track_pos = true;
            }
        }
        // The source line, not its emitted form: the buffer changes only F words and comments
        size_t source_len = size_t(line_end - line_start);
        if (source_len > 0 && line_start[source_len - 1] == '\n')
            --source_len;
        advance_ramp_shadow(std::string_view(line_start, source_len));
        pos = line_end;
    }
    const char *gcode_end = gcode.c_str() + gcode.size();
    if (pos < gcode_end)
    {
        new_gcode.append(pos, gcode_end - pos);

        track_m106_in_content(pos, gcode_end);
        advance_ramp_shadow_over(pos, gcode_end);
    }

    // Write each queued part fan command in place of its mark line
    if (restates_queued > 0)
    {
        std::string written;
        written.reserve(new_gcode.size() + restates_queued * 16);
        for (size_t p = 0; p < new_gcode.size();)
        {
            const size_t eol = new_gcode.find('\n', p);
            const size_t line_end = (eol == std::string::npos) ? new_gcode.size() : eol;
            const size_t next = (eol == std::string::npos) ? new_gcode.size() : eol + 1;
            const std::string_view line(new_gcode.data() + p, line_end - p);
            if (line.substr(0, RESTATE_MARK.size()) == RESTATE_MARK)
            {
                const std::string_view number = line.substr(RESTATE_MARK.size());
                int speed = -1;
                const auto res = std::from_chars(number.data(), number.data() + number.size(), speed);
                if (res.ec == std::errc() && res.ptr == number.data() + number.size() && speed >= 0 && speed <= 100)
                {
                    written += GCodeWriter::set_fan(m_config.gcode_flavor, m_config.gcode_comments,
                                                    static_cast<unsigned int>(speed));
                    DBG_COUNT("FAN_RESTATED_AFTER_OTHER_FAN");
                }
                else
                    DBG_COUNT("FAN_RESTATE_MARK_UNREADABLE");
            }
            else
                written.append(new_gcode, p, next - p);
            p = next;
        }
        new_gcode = std::move(written);
    }

    // There should be no empty G1 lines emitted.
    assert(new_gcode.find("G1\n") == std::string::npos);

    return new_gcode;
}

} // namespace Luminary
