///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>

namespace Luminary
{

struct CalibrationCause
{
    std::string code;              // a reason code of the closed list
    std::vector<std::string> args; // in the order fixed for the code; tokens, never words
    bool operator==(const CalibrationCause &) const = default;
};

} // namespace Luminary
