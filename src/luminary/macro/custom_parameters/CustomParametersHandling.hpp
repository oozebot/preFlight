///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>
#include <map>
#include <optional>
#include <variant>

#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

using CustomParameterType = std::variant<std::monostate, std::string, int, double, bool>;
using CustomParameterValues = std::map<std::string, CustomParameterType>;

std::optional<CustomParameterValues> parse_custom_parameters(const std::string &input);

bool check_custom_parameters(const std::string &cp_print, const std::string &cp_printer,
                             const std::vector<std::string> &cp_filaments, std::string *error = nullptr);

DynamicConfig parse_custom_parameters_to_dynamic_config(const std::string &cp_print, const std::string &cp_printer,
                                                        const std::vector<std::string> &cp_filaments);

std::string merge_json(const std::string &bottom_json, const std::string &top_json);

// The prefix the parser puts before every key of a custom parameters option ("custom_parameters_filament" gives
// "custom_parameter_filament", so the key "my_key" is read as "custom_parameter_filament_my_key"); empty for any other
// option key
std::string custom_parameter_prefix(const std::string &opt_key);
} // namespace Luminary