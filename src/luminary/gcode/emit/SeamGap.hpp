///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2024 Lukáš Hejl @hejllukas
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cmath>
#include <string>

#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

// Where a loop's seam gap comes from
enum class SeamGapSource
{
    print,
    filament,
    object
};

// A loop's seam gap as written, mm or a percentage of the nozzle diameter, and where it comes from
struct SeamGapSetting
{
    FloatOrPercent value;
    SeamGapSource source;
};

// The seam gap setting of a loop: the external seam gap for the outer wall's loop, the internal one
// for every other loop. The object's own value wins whenever the object's own configuration holds
// the key, whatever that value equals; without it the filament's override wins when it is set, and
// the project's value stands otherwise. `object_own` is the configuration the object sets itself
// (its model object's), or nullptr for a loop of no object: skirt, brim, support, wipe tower.
inline SeamGapSetting seam_gap_setting(const PrintConfig &config, const ModelConfig *object_own,
                                       const PrintObjectConfig &project, unsigned int extruder_id, bool external)
{
    static const std::string internal_key{"seam_gap_distance"};
    static const std::string external_key{"external_seam_gap_distance"};
    if (object_own != nullptr)
    {
        const std::string &key = external ? external_key : internal_key;
        if (const auto *own = object_own->get().option<ConfigOptionFloatOrPercent>(key); own != nullptr)
            return {FloatOrPercent{own->value, own->percent}, SeamGapSource::object};
    }
    const FloatOrPercent filament_override = external ? config.filament_external_seam_gap_distance.get_at(extruder_id)
                                                      : config.filament_seam_gap_distance.get_at(extruder_id);
    if (!std::isnan(filament_override.value))
        return {filament_override, SeamGapSource::filament};
    const ConfigOptionFloatOrPercent &project_gap = external ? project.external_seam_gap_distance
                                                             : project.seam_gap_distance;
    return {FloatOrPercent{project_gap.value, project_gap.percent}, SeamGapSource::print};
}

// The seam gap of a loop, in mm. A percentage is of the nozzle diameter of the extruder.
inline double seam_gap_distance_value(const PrintConfig &config, const ModelConfig *object_own,
                                      const PrintObjectConfig &project, unsigned int extruder_id, bool external)
{
    return seam_gap_setting(config, object_own, project, extruder_id, external)
        .value.get_abs_value(config.nozzle_diameter.get_at(extruder_id));
}

} // namespace Luminary
