///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"
#include "luminary/core/Exception.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

// ---- the codes ------------------------------------------------------------------------------

// One constant per code of the closed list, named as the code is spelled. Its value is that
// spelling: the macro takes it from the name, so the two cannot differ. Every source and every
// unit case refers to a code by its constant.
namespace CalibrationCode
{
#define PREFLIGHT_CALIBRATION_CODE(name) inline constexpr const char *name = #name
PREFLIGHT_CALIBRATION_CODE(not_a_calibration);
PREFLIGHT_CALIBRATION_CODE(recipe_part_duplicate);
PREFLIGHT_CALIBRATION_CODE(archive_too_many_entries);
PREFLIGHT_CALIBRATION_CODE(file_too_large);
PREFLIGHT_CALIBRATION_CODE(part_too_large);
PREFLIGHT_CALIBRATION_CODE(recipe_malformed);
PREFLIGHT_CALIBRATION_CODE(unknown_field);
PREFLIGHT_CALIBRATION_CODE(unknown_name);
PREFLIGHT_CALIBRATION_CODE(schema_not_supported);
PREFLIGHT_CALIBRATION_CODE(test_not_included);
PREFLIGHT_CALIBRATION_CODE(version_not_supported);
PREFLIGHT_CALIBRATION_CODE(reserved_id);
PREFLIGHT_CALIBRATION_CODE(duplicate_id);
PREFLIGHT_CALIBRATION_CODE(too_many_params);
PREFLIGHT_CALIBRATION_CODE(expression_malformed);
PREFLIGHT_CALIBRATION_CODE(expression_unknown_name);
PREFLIGHT_CALIBRATION_CODE(object_key_not_allowed);
PREFLIGHT_CALIBRATION_CODE(object_value_not_allowed);
PREFLIGHT_CALIBRATION_CODE(extruder_key);
PREFLIGHT_CALIBRATION_CODE(print_override_not_allowed);
PREFLIGHT_CALIBRATION_CODE(print_override_value_not_allowed);
PREFLIGHT_CALIBRATION_CODE(translation_malformed);
PREFLIGHT_CALIBRATION_CODE(band_not_mesh_height);
PREFLIGHT_CALIBRATION_CODE(skip_not_base_height);
PREFLIGHT_CALIBRATION_CODE(model_unit);
PREFLIGHT_CALIBRATION_CODE(model_object_unnamed);
PREFLIGHT_CALIBRATION_CODE(model_object_duplicate);
PREFLIGHT_CALIBRATION_CODE(model_object_empty);
PREFLIGHT_CALIBRATION_CODE(model_components);
PREFLIGHT_CALIBRATION_CODE(model_triangle_index);
PREFLIGHT_CALIBRATION_CODE(model_coordinate);
PREFLIGHT_CALIBRATION_CODE(model_mesh_missing);
PREFLIGHT_CALIBRATION_CODE(model_out_of_range);
PREFLIGHT_CALIBRATION_CODE(not_in_this_build);
PREFLIGHT_CALIBRATION_CODE(value_not_a_number);
PREFLIGHT_CALIBRATION_CODE(unknown_parameter);
PREFLIGHT_CALIBRATION_CODE(value_out_of_bounds);
PREFLIGHT_CALIBRATION_CODE(result_not_finite);
PREFLIGHT_CALIBRATION_CODE(too_many_values);
PREFLIGHT_CALIBRATION_CODE(extruder_not_present);
PREFLIGHT_CALIBRATION_CODE(key_not_sweepable);
PREFLIGHT_CALIBRATION_CODE(body_does_not_fit_bed);
PREFLIGHT_CALIBRATION_CODE(body_taller_than_printer);
PREFLIGHT_CALIBRATION_CODE(font_unreadable);
PREFLIGHT_CALIBRATION_CODE(bands_above_mesh);
PREFLIGHT_CALIBRATION_CODE(flavor_not_supported);
PREFLIGHT_CALIBRATION_CODE(value_above_max_nozzle_temperature);
PREFLIGHT_CALIBRATION_CODE(pattern_not_drawable);
PREFLIGHT_CALIBRATION_CODE(fast_speed_too_low);
PREFLIGHT_CALIBRATION_CODE(print_override_not_in_force);
PREFLIGHT_CALIBRATION_CODE(foreign_object);
PREFLIGHT_CALIBRATION_CODE(objects_missing);
PREFLIGHT_CALIBRATION_CODE(raft_under_height_test);
PREFLIGHT_CALIBRATION_CODE(max_nozzle_temperature_not_set);
PREFLIGHT_CALIBRATION_CODE(more_than_one_tool);
PREFLIGHT_CALIBRATION_CODE(requirement_unmet);
PREFLIGHT_CALIBRATION_CODE(pressure_advance_not_enabled);
PREFLIGHT_CALIBRATION_CODE(drawn_not_installed);
PREFLIGHT_CALIBRATION_CODE(realised_mismatch);
PREFLIGHT_CALIBRATION_CODE(realised_unreadable);
PREFLIGHT_CALIBRATION_CODE(realised_line_unread);
PREFLIGHT_CALIBRATION_CODE(flow_above_ceiling);
PREFLIGHT_CALIBRATION_CODE(flow_below_floor);
PREFLIGHT_CALIBRATION_CODE(filament_flow_limit_unset);
PREFLIGHT_CALIBRATION_CODE(fast_speed_capped);
PREFLIGHT_CALIBRATION_CODE(fast_speed_not_reached);
PREFLIGHT_CALIBRATION_CODE(tower_smaller_than_ideal);
PREFLIGHT_CALIBRATION_CODE(wall_acceleration_limited);
PREFLIGHT_CALIBRATION_CODE(wall_speed_limited);
PREFLIGHT_CALIBRATION_CODE(acceleration_assumed);
PREFLIGHT_CALIBRATION_CODE(band_speed_above_limit);
PREFLIGHT_CALIBRATION_CODE(band_speed_not_reached);
PREFLIGHT_CALIBRATION_CODE(band_speed_not_reached_at_limit);
PREFLIGHT_CALIBRATION_CODE(band_speed_not_reached_bands_only);
PREFLIGHT_CALIBRATION_CODE(band_speed_held_briefly);
PREFLIGHT_CALIBRATION_CODE(speed_above_printer_maximum);
PREFLIGHT_CALIBRATION_CODE(flow_band_not_reached);
PREFLIGHT_CALIBRATION_CODE(calibration_as_plain_input);
PREFLIGHT_CALIBRATION_CODE(calibration_needs_action);
PREFLIGHT_CALIBRATION_CODE(option_needs_calibration);
PREFLIGHT_CALIBRATION_CODE(option_refused_with_calibration);
PREFLIGHT_CALIBRATION_CODE(target_is_calibration_file);
PREFLIGHT_CALIBRATION_CODE(calibration_not_saved);
PREFLIGHT_CALIBRATION_CODE(fixture_missing);
PREFLIGHT_CALIBRATION_CODE(build_not_in_force);
PREFLIGHT_CALIBRATION_CODE(parameter_not_in_force);
PREFLIGHT_CALIBRATION_CODE(state_out_of_bounds);
PREFLIGHT_CALIBRATION_CODE(retraction_length_not_set);
PREFLIGHT_CALIBRATION_CODE(retraction_speed_not_reached);
PREFLIGHT_CALIBRATION_CODE(retraction_speed_held_by_wipe);
#undef PREFLIGHT_CALIBRATION_CODE
} // namespace CalibrationCode

// A double as a cause carries it: the C locale, at most six decimals, trailing zeros and a
// trailing point removed. 25, 0.005, 11.39823. It rounds: 100.0000001 reads 100.
std::string calibration_number_token(double value);

// A value and the limit it passes, as one cause carries the two: each as calibration_number_token
// writes it, and where that is one text for two different numbers, each as the shortest text
// that reads back as the number itself: its six decimals where they are the number, else the
// fewest significant digits that are, with an exponent below 0.0001 in size. A subnormal number
// is written with seventeen digits. 100.0000001 against 100 reads 100.0000001 and 100; 100
// against 99.9999999 reads 100 and 99.9999999. A number of 1e15 or more in size is written with
// the fewest significant digits that read back as it, whatever the other number is: 1e300 reads
// 1e+300. No text is longer than 24 bytes. A number that is not finite is written as
// calibration_number_token writes it, and a number against itself gains no digit.
std::pair<std::string, std::string> calibration_compared_tokens(double value, double bound);

// Text from outside as a cause carries it: every byte outside [A-Za-z0-9._%+-] becomes an
// underscore, and at most 64 bytes are kept, so a character of several bytes in UTF-8 becomes that
// many underscores. An empty text becomes one underscore.
std::string calibration_token(std::string_view text);

// Returns the sentence of one cause, from the application's own strings (_u8L), with its arguments put in. A setting
// key is shown by the setting's translated label. A parameter is shown by its label when recipe is given, in `language`
// when the recipe has that translation, and by its id when no recipe is given. language is spelled as the catalog
// folders spell it, and an empty language means the recipe's English. The arguments are put in with one pass
// (boost::format with its exceptions off), never by replacing %1% and then %2% in the result, because a token may
// contain a percent sign. A sentence that asks for an argument its cause does not carry leaves the place empty, raises
// the counter CAL_REASON_TEXT_ARGS and never throws. For a code it has no sentence for, it returns the code itself and
// raises the counter CAL_REASON_TEXT_MISSING.
std::string calibration_reason_text(const CalibrationCause &cause, const CalibrationRecipe *recipe = nullptr,
                                    const std::string &language = std::string());

// A setting a sentence names as a link: its key, and where its name stands in the sentence, in bytes
struct CalibrationNamedSetting
{
    std::string key;
    size_t at = 0;   // the first byte of the name
    size_t size = 0; // the name's length
    bool operator==(const CalibrationNamedSetting &) const = default;
};

// The sentence the three argument form returns, and in named each setting it names as a link, in the order the names
// stand in it. band_speed_above_limit names its limit, band_speed_not_reached_at_limit the limit that holds the
// acceleration, and acceleration_assumed names Default acceleration, then the label of its field where the cause has
// one. retraction_length_not_set and retraction_speed_not_reached name the Retraction length they read,
// retraction_speed_held_by_wipe names Extend wipe, and realised_line_unread on the first layer names First layer. A key with no definition is named as plain text, and every other cause leaves named empty. A translation that
// has lost the placeholder of a named setting still shows it, in both forms: its name follows the text after a space,
// and its span is there.
std::string calibration_reason_text(const CalibrationCause &cause, const CalibrationRecipe *recipe,
                                    const std::string &language, std::vector<CalibrationNamedSetting> &named);

// True for each code calibration_flow_warnings can return, which a self-test may name among the warnings it expects,
// and false for every other text
bool calibration_is_warning(std::string_view code);

// The line a speed sweep always shows: the flows its slowest and its fastest band print at, with Max flow
// beside them, and Min flow too where it is above 0. Each flow is written as the sentences of the warnings
// write it, and as its token where the rounded number would read past a limit it has not crossed. Empty for
// any other sweep and while the resolved test has no bands.
std::string calibration_flow_line(const CalibrationResolved &resolved);

// One message with every cause, one per line: what Print::validate returns. Print::validate passes the calibration's
// recipe and no language, because the core does not know the interface language.
std::string calibration_message(const std::vector<CalibrationCause> &causes, const CalibrationRecipe *recipe = nullptr,
                                const std::string &language = std::string());

// The text of a refusal of the check after slicing. For realised_mismatch and realised_unreadable
// it is the cause's sentence put into the closing sentence of that code, which says what the
// refusal means. For any other code it is the cause's sentence alone.
std::string calibration_refusal_text(const CalibrationCause &cause);

// What the export throws when the check of the printed values refuses the result. It is a SlicingError, so the
// application shows it as the slicing error notification. It carries the cause, so the console prints this refusal as
// it prints every other. The cause is kept behind a shared pointer because the application copies the exception each
// time it keeps or rethrows it by pointer, and a copy that allocates could throw instead of the refusal.
class CalibrationRefused : public SlicingError
{
public:
    CalibrationRefused(CalibrationCause cause, const std::string &text)
        : SlicingError(text), m_cause(std::make_shared<const CalibrationCause>(std::move(cause)))
    {
    }
    const CalibrationCause &cause() const { return *m_cause; }

private:
    std::shared_ptr<const CalibrationCause> m_cause;
};

} // namespace Luminary
