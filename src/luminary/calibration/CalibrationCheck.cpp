///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/filament_overrides/HighFlowOverrides.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/gcode/writer/GCodeWriter.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

namespace
{

// The value an option has once value is written into it: a count is rounded to a whole number and a switch is 0 or 1
double held_value(const ConfigOption &option, double value)
{
    if (dynamic_cast<const ConfigOptionSingle<int> *>(&option) != nullptr ||
        dynamic_cast<const ConfigOptionVector<int> *>(&option) != nullptr)
        return double(std::lround(value));
    if (dynamic_cast<const ConfigOptionSingle<bool> *>(&option) != nullptr ||
        dynamic_cast<const ConfigOptionVector<unsigned char> *>(&option) != nullptr)
        return value != 0. ? 1. : 0.;
    return value;
}

// The value in force, as the engine reads it: a scalar as it is, or a vector at index, with its first value for an
// index past its end. Nothing for an empty vector or an option of another kind or shape.
std::optional<double> read_value(const ConfigOption &option, int index)
{
    if (index < 0)
    {
        if (const auto *single = dynamic_cast<const ConfigOptionSingle<double> *>(&option))
            return single->value;
        if (const auto *single = dynamic_cast<const ConfigOptionSingle<int> *>(&option))
            return double(single->value);
        if (const auto *single = dynamic_cast<const ConfigOptionSingle<bool> *>(&option))
            return single->value ? 1. : 0.;
        return std::nullopt;
    }
    const size_t at = size_t(index);
    if (const auto *vector = dynamic_cast<const ConfigOptionVector<double> *>(&option))
        return vector->values.empty() ? std::nullopt : std::optional<double>(vector->get_at(at));
    if (const auto *vector = dynamic_cast<const ConfigOptionVector<int> *>(&option))
        return vector->values.empty() ? std::nullopt : std::optional<double>(double(vector->get_at(at)));
    if (const auto *vector = dynamic_cast<const ConfigOptionVector<unsigned char> *>(&option))
        return vector->values.empty() ? std::nullopt : std::optional<double>(vector->get_at(at) != 0 ? 1. : 0.);
    return std::nullopt;
}

// Fills a shorter vector by repeating its first value, as the engine reads it, then writes at index
template<class T>
void write_at(ConfigOptionVector<T> &vector, size_t index, T value)
{
    if (vector.values.size() <= index)
    {
        const T first = vector.values.empty() ? T() : vector.values.front();
        vector.values.resize(index + 1, first);
    }
    vector.values[index] = value;
}

// Writes value into option: a scalar where index is -1, a vector at index otherwise. An option of another kind or
// shape is left as it is, and the check then finds the override not in force.
void write_value(ConfigOption &option, int index, double value)
{
    if (index < 0)
    {
        if (auto *single = dynamic_cast<ConfigOptionSingle<double> *>(&option))
            single->value = value;
        else if (auto *single = dynamic_cast<ConfigOptionSingle<int> *>(&option))
            single->value = int(std::lround(value));
        else if (auto *single = dynamic_cast<ConfigOptionSingle<bool> *>(&option))
            single->value = value != 0.;
        return;
    }
    const size_t at = size_t(index);
    if (auto *vector = dynamic_cast<ConfigOptionVector<double> *>(&option))
        write_at(*vector, at, value);
    else if (auto *vector = dynamic_cast<ConfigOptionVector<int> *>(&option))
        write_at(*vector, at, int(std::lround(value)));
    else if (auto *vector = dynamic_cast<ConfigOptionVector<unsigned char> *>(&option))
        write_at(*vector, at, static_cast<unsigned char>(value != 0. ? 1 : 0));
}

// The printer's key that a filament's retraction override is laid on; empty for any other key
std::string retract_key_of(const std::string &key)
{
    static const std::string filament_prefix = "filament_";
    if (key.compare(0, filament_prefix.size(), filament_prefix) != 0)
        return std::string();
    std::string printer_key = key.substr(filament_prefix.size());
    const std::vector<std::string> &retract_keys = print_config_def.extruder_retract_keys();
    return std::binary_search(retract_keys.begin(), retract_keys.end(), printer_key) ? printer_key : std::string();
}

// The option an override is compared at: its own key, or, where the configuration has no such key and the override is a
// filament's retraction override, the printer's key the override is laid on. The engine's configuration has the
// filament's overrides laid on the printer's keys and holds none of their own keys. Null where neither is held.
const ConfigOption *option_in_force(const ConfigBase &config, const std::string &key)
{
    if (const ConfigOption *option = config.option(key); option != nullptr)
        return option;
    const std::string printer_key = retract_key_of(key);
    return printer_key.empty() ? nullptr : config.option(printer_key);
}

// A filament's retraction override of numbers that the configuration does not hold, as a configuration read from a
// file that leaves the filament's overrides out, added with no value at any extruder; null for any other key
ConfigOption *added_retract_override(DynamicPrintConfig &config, const std::string &key, size_t extruders)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    if (retract_key_of(key).empty() || def == nullptr || !def->nullable || def->type != coFloats)
        return nullptr;
    config.set_key_value(key, new ConfigOptionFloatsNullable(extruders, ConfigOptionFloatsNullable::nil_value()));
    DBG_COUNT_LOAD("CAL_PRINT_OVERRIDE_KEY_ADDED");
    return config.option(key);
}

bool holds_code(const std::vector<CalibrationCause> &causes, std::string_view code)
{
    return std::any_of(causes.begin(), causes.end(),
                       [code](const CalibrationCause &cause) { return cause.code == code; });
}

// ---- the pressure advance pairs

constexpr const char *ENABLE_PRESSURE_ADVANCE = "filament_enable_pressure_advance";
constexpr const char *PRESSURE_ADVANCE = "filament_pressure_advance";
constexpr const char *ENABLE_HIGH_FLOW_PRESSURE_ADVANCE = "filament_enable_pressure_advance_high_flow";
constexpr const char *HIGH_FLOW_PRESSURE_ADVANCE = "filament_pressure_advance_high_flow";

// How many values a vector key holds; 0 for a key that is missing or is not a vector
size_t values_of(const ConfigBase &config, const char *key)
{
    const auto *vector = dynamic_cast<const ConfigOptionVectorBase *>(config.option(key));
    return vector != nullptr ? vector->size() : 0;
}

// A switch or a flag at extruder as the engine reads it; off where the key is missing or has no value
bool on_at(const ConfigBase &config, const char *key, int extruder)
{
    const ConfigOption *option = config.option(key);
    return option != nullptr && read_value(*option, extruder).value_or(0.) != 0.;
}

// A number at extruder as the engine reads it; nothing where the key is missing or has no value
std::optional<double> number_at(const ConfigBase &config, const char *key, int extruder)
{
    const ConfigOption *option = config.option(key);
    return option != nullptr ? read_value(*option, extruder) : std::nullopt;
}

// The number the writer's pressure advance command carries, written as a cause writes a number, so that it has no
// trailing zero and no sign on a zero. A field that is not finite is written as it is.
std::string pressure_advance_text(double field)
{
    if (!std::isfinite(field))
        return calibration_number_token(field);
    std::istringstream in(GCodeWriter::pressure_advance_number(field));
    in.imbue(std::locale::classic());
    double carried = 0.;
    if (!(in >> carried))
        return calibration_number_token(field);
    return calibration_number_token(carried);
}

} // namespace

void apply_calibration_print_overrides(DynamicPrintConfig &config, const Calibration &calibration)
{
    const CalibrationResolved &resolved = calibration.resolved();

    // A tool past the extruder count would grow every filament vector written at it past that count
    const auto *nozzles = dynamic_cast<const ConfigOptionVectorBase *>(config.option("nozzle_diameter"));
    const size_t extruders = nozzles != nullptr ? nozzles->size() : 0;
    if (resolved.extruder < 0 || size_t(resolved.extruder) >= extruders)
        return;

    for (const CalibrationPrintOverride &entry : resolved.print_overrides)
    {
        if (entry.index >= 0 && size_t(entry.index) >= extruders)
            continue;
        ConfigOption *option = config.option(entry.key);
        // A filament's retraction override is added where the configuration leaves it out, so that Print::apply lays
        // the test's value on the printer's key at the tool as it lays any filament's override. Any other key the
        // configuration does not hold is not written.
        if (option == nullptr && entry.index >= 0)
            option = added_retract_override(config, entry.key, extruders);
        if (option == nullptr)
            continue;
        write_value(*option, entry.index, entry.value);
        // Custom G-code may refer to the legacy alias of the flow limit, so the alias is set to the same number
        if (entry.key == "filament_max_volumetric_flow")
        {
            if (ConfigOption *alias = config.option("filament_max_volumetric_speed"); alias != nullptr)
                write_value(*alias, entry.index, entry.value);
        }
    }
}

std::vector<CalibrationCause> check_calibration(const Calibration &calibration, const ConfigBase &config,
                                                const std::vector<CalibrationCheckObject> &objects,
                                                const std::vector<unsigned int> &extruders_in_use)
{
    std::vector<CalibrationCause> causes = calibration.causes();

    // With the test's tool absent the overlay wrote nothing, so there is nothing to compare
    if (!holds_code(calibration.causes(), CalibrationCode::extruder_not_present))
        for (const CalibrationPrintOverride &entry : calibration.resolved().print_overrides)
        {
            // A key that is not in the configuration is not compared, because the overlay does not write it. A
            // filament's retraction override is compared at the printer's key where only that one is held.
            const ConfigOption *option = option_in_force(config, entry.key);
            if (option == nullptr)
                continue;
            const std::optional<double> in_force = read_value(*option, entry.index);
            if (in_force.has_value() && *in_force == held_value(*option, entry.value))
                continue;
            DBG_COUNT_LOAD("CAL_PRINT_OVERRIDE_NOT_IN_FORCE");
            causes.push_back({CalibrationCode::print_override_not_in_force, {entry.key}});
        }

    // Every move of the print is read as the test's, so no other printable object may share it
    for (const CalibrationCheckObject &object : objects)
        if (object.printable_instances > 0 && !calibration.owns(object.id))
            causes.push_back({CalibrationCode::foreign_object, {calibration_token(object.name)}});

    // An object counts once, by its id, when at least one of its instances is printable
    const std::vector<ObjectID> &expected = calibration.object_ids();
    size_t present = 0;
    for (const ObjectID &id : expected)
        if (std::any_of(objects.begin(), objects.end(), [&id](const CalibrationCheckObject &object)
                        { return object.id == id && object.printable_instances > 0; }))
            ++present;
    if (present < expected.size())
        causes.push_back(
            {CalibrationCode::objects_missing,
             {calibration_number_token(double(present)), calibration_number_token(double(expected.size()))}});

    const CalibrationResolved &resolved = calibration.resolved();
    // A raft lifts every layer above the bands a test read by height is read against, and above the ridges, which are
    // laid on the layer tops of an object with no raft
    const bool read_by_height = calibration.recipe_ptr() != nullptr &&
                                calibration.recipe().read.kind == CalibrationReadKind::Height;
    if ((read_by_height || !resolved.marks.empty()) &&
        std::any_of(objects.begin(), objects.end(), [&calibration](const CalibrationCheckObject &object)
                    { return object.printable_instances > 0 && object.raft_layers > 0 && calibration.owns(object.id); }))
        causes.push_back({CalibrationCode::raft_under_height_test, {}});

    const bool asked = calibration_requirements_asked(calibration);
    // Every band of a nozzle temperature test must be at or below the Maximum nozzle temperature of the test's
    // extruder, so that maximum has to be set
    if (asked && resolved.sweep == CalibrationSweep::Action && resolved.swept == "nozzle_temperature")
    {
        const ConfigOption *maximum = config.option("nozzle_temperature_max");
        const std::optional<double> at_tool = maximum != nullptr ? read_value(*maximum, resolved.extruder)
                                                                 : std::nullopt;
        if (!at_tool.has_value() || !(*at_tool > 0.))
        {
            DBG_COUNT_LOAD("CAL_REQUIREMENT_UNMET");
            causes.push_back({CalibrationCode::max_nozzle_temperature_not_set,
                              {calibration_number_token(double(resolved.extruder + 1))}});
        }
    }

    // A test that sweeps the pressure advance by cell or by height prints its first layer at the value the engine
    // writes, so the switch the test requires has to be on at the test's extruder. The high flow switch is read as the
    // filament has it, which the resolution never writes. config is the engine's, so the ordinary switch is the one the
    // engine prints with: the high flow pair has taken its place where that pair is in force.
    const bool sweeps_pressure_advance = (resolved.sweep == CalibrationSweep::Cells ||
                                          resolved.sweep == CalibrationSweep::Action) &&
                                         resolved.swept == "pressure_advance";
    if (asked && sweeps_pressure_advance)
    {
        const std::string required = calibration_pressure_advance_switch_to_enable(config, resolved.extruder);
        if (!on_at(config, required.c_str(), resolved.extruder))
        {
            DBG_COUNT_LOAD("CAL_REQUIREMENT_UNMET");
            causes.push_back({CalibrationCode::pressure_advance_not_enabled,
                              {calibration_number_token(double(resolved.extruder + 1)), required}});
        }
    }

    // An action sweep, a state sweep or a sweep by cell is checked against the commands of one tool, so it must print
    // with one extruder
    if ((resolved.sweep == CalibrationSweep::Action || resolved.sweep == CalibrationSweep::State ||
         resolved.sweep == CalibrationSweep::Cells) &&
        extruders_in_use.size() > 1)
        causes.push_back(
            {CalibrationCode::more_than_one_tool, {calibration_number_token(double(extruders_in_use.size()))}});

    return causes;
}

bool calibration_requirements_asked(const Calibration &calibration)
{
    return !holds_code(calibration.causes(), CalibrationCode::flavor_not_supported) &&
           !holds_code(calibration.causes(), CalibrationCode::extruder_not_present);
}

std::string calibration_pressure_advance_switch_to_enable(const ConfigBase &config, int extruder)
{
    // A value measured on a high flow nozzle belongs in the pair only such nozzles use, whatever the two switches are.
    // Where extruders share an ordinary value the engine can give the high flow pair up, so there the test goes by
    // the ordinary switch, which enables the pressure advance in every state.
    const size_t extruders = values_of(config, "nozzle_diameter");
    const bool high_flow = on_at(config, "nozzle_high_flow", extruder) &&
                           values_of(config, ENABLE_HIGH_FLOW_PRESSURE_ADVANCE) > 0 &&
                           values_of(config, HIGH_FLOW_PRESSURE_ADVANCE) > 0 && extruders > 0 &&
                           values_of(config, ENABLE_PRESSURE_ADVANCE) >= extruders &&
                           values_of(config, PRESSURE_ADVANCE) >= extruders;
    return high_flow ? ENABLE_HIGH_FLOW_PRESSURE_ADVANCE : ENABLE_PRESSURE_ADVANCE;
}

CalibrationPressureAdvancePair calibration_pressure_advance_pair(const DynamicPrintConfig &presets, int extruder)
{
    CalibrationPressureAdvancePair pair;
    bool high_flow = calibration_pressure_advance_switch_to_enable(presets, extruder) ==
                     ENABLE_HIGH_FLOW_PRESSURE_ADVANCE;
    if (high_flow)
    {
        // The switch the test requires, as the filament has it: the resolution never writes it
        pair.enabled = on_at(presets, ENABLE_HIGH_FLOW_PRESSURE_ADVANCE, extruder);
    }
    else
    {
        // The engine's switch, from a copy resolved as Print::apply resolves the print's configuration
        DynamicPrintConfig engine = presets;
        resolve_high_flow_overrides_into(engine);
        pair.enabled = on_at(engine, ENABLE_PRESSURE_ADVANCE, extruder);
        // On a shared value the engine prints with the high flow pair where the nozzle is high flow, that pair's
        // switch is on, and the copy's switch is on with the high flow field's number. The copy is not compared with
        // the presets: with both switches on and one number in both fields, taking the high flow pair changes nothing.
        const std::optional<double> in_force = number_at(engine, PRESSURE_ADVANCE, extruder);
        const std::optional<double> high_flow_number = number_at(presets, HIGH_FLOW_PRESSURE_ADVANCE, extruder);
        high_flow = pair.enabled && on_at(presets, "nozzle_high_flow", extruder) &&
                    on_at(presets, ENABLE_HIGH_FLOW_PRESSURE_ADVANCE, extruder) && in_force && high_flow_number &&
                    (*in_force == *high_flow_number || (std::isnan(*in_force) && std::isnan(*high_flow_number)));
    }
    pair.switch_key = high_flow ? ENABLE_HIGH_FLOW_PRESSURE_ADVANCE : ENABLE_PRESSURE_ADVANCE;
    pair.value_key = high_flow ? HIGH_FLOW_PRESSURE_ADVANCE : PRESSURE_ADVANCE;

    // The field's own number in the presets: on a high flow nozzle whose high flow switch is off the engine holds the
    // ordinary number while the keys are the high flow pair's
    pair.value = pressure_advance_text(number_at(presets, pair.value_key.c_str(), extruder).value_or(0.));
    return pair;
}

} // namespace Luminary
