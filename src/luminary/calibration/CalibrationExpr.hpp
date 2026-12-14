///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

// ---- the evaluator --------------------------------------------------------------------------

class CalibrationExpr; // one parsed expression, immutable; defined in CalibrationExpr.cpp
using CalibrationExprPtr = std::shared_ptr<const CalibrationExpr>;

struct CalibrationExprName
{
    std::string name;
    bool indexed = false; // written as name[...]
};

struct CalibrationExprParsed
{
    CalibrationExprPtr expr;                // null when the text cannot be read
    std::string error;                      // then one keyword of the code expression_malformed
    std::vector<CalibrationExprName> names; // every name the text reads, once per name and form
};

// Parses one recipe expression. No evaluation and no configuration. Tested in this order: a
// text of more than 256 bytes is too_long; one whose round and square brackets nest deeper than
// 32 levels, counted on the text, is too_deep; then the text is parsed. Never throws.
CalibrationExprParsed parse_calibration_expr(std::string_view text);

// The value of a name, or nothing when the name has no value here. index is -1 for a name
// written without one; otherwise it is the value of the index, a whole number from 0.
using CalibrationExprLookup = std::function<std::optional<double>(std::string_view name, int index)>;

// The value, or nothing when a name has no value, an index is not a whole number from 0, or the
// result is not finite. The branch of a ? b : c that is not taken is not evaluated. Never throws.
std::optional<double> evaluate_calibration_expr(const CalibrationExpr &expr, const CalibrationExprLookup &lookup);

} // namespace Luminary
