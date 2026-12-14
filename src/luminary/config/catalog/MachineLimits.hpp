///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

// The family of machine limits a firmware has, as the Machine limits page shows them
enum class MachineLimitsFamily
{
    None,           // the firmware has no machine limits
    Marlin,         // Marlin (legacy) and Marlin 2: the keys that start with machine_max_ and machine_min_
    Klipper,        // the four values of printer.cfg: the keys that start with machine_klipper_
    RepRapFirmware, // RepRapFirmware and Rapid: the lines of config.g, the keys that start with machine_rrf_
};

// The family of a firmware's machine limits. A reader of a machine limit calls this first and reads the keys of
// that family alone. A profile made for another firmware, or an import, can leave values in the keys of another
// family, and those are not read.
constexpr MachineLimitsFamily machine_limits_family(GCodeFlavor flavor)
{
    // Every firmware is named and there is no default, so a firmware added to the enum is a compiler warning here
    switch (flavor)
    {
    case gcfMarlinLegacy:
    case gcfMarlinFirmware:
        return MachineLimitsFamily::Marlin;
    case gcfKlipper:
        return MachineLimitsFamily::Klipper;
    case gcfRepRapFirmware:
    case gcfRapid:
        return MachineLimitsFamily::RepRapFirmware;
    case gcfRepRapSprinter:
    case gcfRepetier:
    case gcfTeacup:
    case gcfMakerWare:
    case gcfSailfish:
    case gcfMach3:
    case gcfMachinekit:
    case gcfSmoothie:
    case gcfNoExtrusion:
        return MachineLimitsFamily::None;
    }
    return MachineLimitsFamily::None;
}

// True where the time estimate reads the firmware's machine limits: the firmware has a family and How to apply
// limits is Emit to G-code or Use for time estimate
constexpr bool machine_limits_in_use(GCodeFlavor flavor, MachineLimitsUsage usage)
{
    return machine_limits_family(flavor) != MachineLimitsFamily::None &&
           (usage == MachineLimitsUsage::EmitToGCode || usage == MachineLimitsUsage::TimeEstimateOnly);
}

// True where preFlight writes the machine limits to the G-code: a Marlin printer with How to apply limits at Emit
// to G-code. There the writer lowers a print acceleration command to Maximum acceleration when extruding, and on
// Marlin 2 a travel acceleration command to Maximum acceleration for travel moves. On Marlin (legacy), whose one
// acceleration command serves printing and travel, it lowers a travel acceleration command to Maximum acceleration
// when extruding, the row the header writes.
constexpr bool machine_limits_written(GCodeFlavor flavor, MachineLimitsUsage usage)
{
    return machine_limits_family(flavor) == MachineLimitsFamily::Marlin && usage == MachineLimitsUsage::EmitToGCode;
}

// The mode a profile of this firmware keeps. Emit to G-code is kept on a Marlin printer alone. On every other
// firmware it becomes Use for time estimate, because preFlight writes no machine limits there. Every other mode
// is kept as it is.
constexpr MachineLimitsUsage machine_limits_usage_for(GCodeFlavor flavor, MachineLimitsUsage usage)
{
    return usage == MachineLimitsUsage::EmitToGCode && machine_limits_family(flavor) != MachineLimitsFamily::Marlin
               ? MachineLimitsUsage::TimeEstimateOnly
               : usage;
}

} // namespace Luminary
