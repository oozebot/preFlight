///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>
#include <cmath>
#include <cstddef>
#include <optional>

#include "luminary/layer/wipe_tower/WipeTower.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary
{

class GCodeGenerator;

namespace GCode
{

class WipeTowerIntegration
{
public:
    WipeTowerIntegration(Vec2f pos, double rotation, const PrintConfig &print_config,
                         const std::vector<WipeTower::ToolChangeResult> &priming,
                         const std::vector<std::vector<WipeTower::ToolChangeResult>> &tool_changes,
                         const WipeTower::ToolChangeResult &final_purge)
        : m_left(0.f)
        , m_right(float(print_config.wipe_tower_width.value))
        , m_wipe_tower_pos(pos)
        , m_wipe_tower_rotation(rotation)
        , m_extruder_offsets(print_config.extruder_offset.values)
        , m_priming(priming)
        , m_tool_changes(tool_changes)
        , m_final_purge(final_purge)
        , m_layer_idx(-1)
        , m_tool_change_idx(0)
        , m_last_wipe_tower_print_z(print_config.z_offset.value + print_config.bed_type_z_offset.value)
    {
    }

    std::string prime(GCodeGenerator &gcodegen);
    void next_layer()
    {
        ++m_layer_idx;
        m_tool_change_idx = 0;
    }
    std::string tool_change(GCodeGenerator &gcodegen, int extruder_id, bool finish_layer);
    std::string finalize(GCodeGenerator &gcodegen);
    std::vector<float> used_filament_length() const;
    std::optional<WipeTower::ToolChangeResult> get_toolchange(std::size_t index, bool ignore_sparse) const
    {
        // Before the first layer the index is -1, which has no tool changes either
        if (m_layer_idx < 0 || size_t(m_layer_idx) >= m_tool_changes.size())
        {
            return std::nullopt;
        }
        if (ignore_sparse && m_tool_changes.at(m_layer_idx).size() == 1 &&
            (m_tool_changes.at(m_layer_idx).front().initial_tool == m_tool_changes.at(m_layer_idx).front().new_tool) &&
            m_layer_idx != 0)
        {
            // Ignore sparse
            return std::nullopt;
        }

        return m_tool_changes.at(m_layer_idx).at(index);
    }

    Vec2f transform_wt_pt(const Vec2f &pt) const
    {
        Vec2f out = Eigen::Rotation2Df(this->get_alpha()) * pt;
        out += m_wipe_tower_pos;
        return out;
    };

private:
    // Toolchangeresult.gcode assumes the wipe tower corner is at the origin (except for priming lines)
    // We want to rotate and shift all extrusions (gcode postprocessing) and starting and ending position
    float get_alpha() const { return m_wipe_tower_rotation / 180.f * float(M_PI); }

    WipeTowerIntegration &operator=(const WipeTowerIntegration &);
    std::string append_tcr(GCodeGenerator &gcodegen, const WipeTower::ToolChangeResult &tcr, int new_extruder_id,
                           double z = -1.) const;

    // Postprocesses gcode: rotates and moves G1 extrusions and returns result
    std::string post_process_wipe_tower_moves(const WipeTower::ToolChangeResult &tcr, const Vec2f &translation,
                                              float angle) const;

    // Left / right edges of the wipe tower, for the planning of wipe moves.
    const float m_left;
    const float m_right;
    const Vec2f m_wipe_tower_pos;
    const float m_wipe_tower_rotation;
    const std::vector<Vec2d> m_extruder_offsets;

    // Reference to cached values at the Printer class.
    const std::vector<WipeTower::ToolChangeResult> &m_priming;
    const std::vector<std::vector<WipeTower::ToolChangeResult>> &m_tool_changes;
    const WipeTower::ToolChangeResult &m_final_purge;
    // Current layer index.
    int m_layer_idx;
    int m_tool_change_idx;
    double m_last_wipe_tower_print_z;
};

// Returns the acceleration to set before the wipe tower is printed, or 0 to set none. It is 0 where the project's
// Default acceleration is 0. Otherwise it is Wipe tower acceleration when that is above 0. When Wipe tower
// acceleration is 0 and a travel's acceleration is in force, it is the project's Default acceleration, so that the
// tower never prints at a travel's value. In every other case it is 0.
unsigned int acceleration_before_wipe_tower(double project_default_acceleration, double wipe_tower_acceleration,
                                            bool travel_acceleration_in_force);

} // namespace GCode
} // namespace Luminary
