///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"

#include "luminary/config/catalog/MachineLimits.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"

#include <fast_float.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string_view>
#include <system_error>
#include <vector>

namespace Luminary
{

namespace
{

using Source = CalibrationRetractionSource;
using Miss = CalibrationFirmwareMiss;

// A held value's settings and its letter in M207
struct HeldKeys
{
    const char *printer;  // the printer's setting
    const char *filament; // the filament's override of it
    char letter;
    bool speed;       // the letter is in mm/min, and the value is held as a whole mm/s
    double low, high; // the letter's numbers the setting takes, both included
    bool low_taken;   // false: a number at low is out of range too
    // What the firmware does where the command leaves the letter out; none: the next source is used
    std::optional<double> left_out;
    // The state a test sets this value by, whose decimals the two places are compared at; none: compared as they are
    std::optional<CalibrationStateId> state;
};

// An S of 0 is no retraction, and a printer that uses firmware retraction has one
const HeldKeys LENGTH = {"retract_length", "filament_retract_length",           'S', false, 0., 15., false,
                         std::nullopt,     CalibrationStateId::RetractionLength};
const HeldKeys SPEED = {"retract_speed", "filament_retract_speed",           'F', true, 1., 200., true,
                        std::nullopt,    CalibrationStateId::RetractionSpeed};
// F sets the move back's speed as well, so a T left out is 0, the retraction speed
const HeldKeys DERETRACT_SPEED = {"deretract_speed", "filament_deretract_speed", 'T', true, 1., 200., true, 0.,
                                  std::nullopt};
// RepRapFirmware takes an R down to minus the length, but the writer takes no extra length under 0
const HeldKeys RESTART_EXTRA = {
    "retract_restart_extra", "filament_retract_restart_extra", 'R', false, 0., 15., true, 0., std::nullopt};
// The firmware's Z, added to the lift the profile has in force; a Z left out adds nothing
const HeldKeys LIFT = {nullptr, nullptr, 'Z', false, 0., 10., true, 0., std::nullopt};

// M207 (Retract) as far as it was read: the miss is None where every word was read
struct FirmwareCommand
{
    Miss miss = Miss::None;
    std::array<std::optional<double>, 26> letters; // by letter from A; the last of a letter written twice
};

// A letter's number as the setting takes it, or why there is none
struct LetterRead
{
    std::optional<double> value;
    Miss miss = Miss::None;
};

char upper(char c)
{
    return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
}

bool is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// A per-extruder number or switch at the extruder, read as the engine reads it (a short list repeats its first
// value); none where there is no such option or it holds nil there
std::optional<double> number_of(const ConfigOption *option, size_t index)
{
    if (const auto *numbers = dynamic_cast<const ConfigOptionVector<double> *>(option))
    {
        if (numbers->values.empty() || numbers->is_nil(index) || !std::isfinite(numbers->get_at(index)))
            return std::nullopt;
        return numbers->get_at(index);
    }
    if (const auto *switches = dynamic_cast<const ConfigOptionVector<unsigned char> *>(option))
    {
        if (switches->values.empty() || switches->is_nil(index))
            return std::nullopt;
        return switches->get_at(index) != 0 ? 1. : 0.;
    }
    return std::nullopt;
}

std::optional<double> number_at(const DynamicPrintConfig &presets, const char *key, size_t index)
{
    return number_of(presets.option(key), index);
}

// The setting's own default at the extruder, read from its definition
double setting_default(const char *key, size_t index)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    return number_of(def != nullptr ? def->default_value.get() : nullptr, index).value_or(0.);
}

// The filament's override at the extruder where it is not nil, else the printer's setting
double in_force(const DynamicPrintConfig &presets, const char *printer, const char *filament, size_t index,
                bool &from_filament)
{
    const std::optional<double> own = number_at(presets, filament, index);
    from_filament = own.has_value();
    return own ? *own : number_at(presets, printer, index).value_or(setting_default(printer, index));
}

// A speed is held as a whole mm/s, rounded half up as the extruder rounds it, so the number named is the one printed
double held_number(double value, const HeldKeys &keys)
{
    return keys.speed ? std::floor(value + 0.5) : value;
}

// Two numbers of one value alike after rounding to its state's decimals, or as they are where no state sets it
bool alike(double a, double b, const HeldKeys &keys)
{
    if (keys.state)
        for (const CalibrationStateRow &row : calibration_states())
            if (row.id == *keys.state)
            {
                const double scale = std::pow(10., row.decimals);
                return std::floor(a * scale + 0.5) == std::floor(b * scale + 0.5);
            }
    return std::abs(a - b) <= 1e-9;
}

// The field read whole: up to a semicolon, words apart by blanks, the command word in either case. A word that is not
// one letter and a finite number makes the whole command unread, since a line not read whole may be misread.
FirmwareCommand read_m207(std::string_view text, int extruder)
{
    FirmwareCommand command;
    text = text.substr(0, text.find(';'));
    std::vector<std::string_view> words;
    for (size_t at = 0; at < text.size();)
    {
        at = text.find_first_not_of(" \t", at);
        if (at == std::string_view::npos)
            break;
        const size_t end = std::min(text.size(), text.find_first_of(" \t", at));
        words.push_back(text.substr(at, end - at));
        at = end;
    }
    if (words.empty())
    {
        command.miss = Miss::FieldEmpty;
        return command;
    }
    const std::string_view name = "M207";
    if (words.front().size() != name.size() ||
        !std::equal(name.begin(), name.end(), words.front().begin(), [](char a, char b) { return a == upper(b); }))
    {
        command.miss = Miss::NotTheCommand;
        return command;
    }
    for (size_t i = 1; i < words.size(); ++i)
    {
        const std::string_view word = words[i];
        double value = 0.;
        bool read_whole = word.size() >= 2 && is_letter(word.front());
        if (read_whole)
        {
            const char *end = word.data() + word.size();
            const auto read = fast_float::from_chars(word.data() + 1, end, value);
            read_whole = read.ec == std::errc() && read.ptr == end && std::isfinite(value);
        }
        if (!read_whole)
        {
            command.miss = Miss::WordUnread;
            return command;
        }
        command.letters[size_t(upper(word.front()) - 'A')] = value;
    }
    const std::optional<double> &tool = command.letters[size_t('P' - 'A')];
    if (tool && *tool != double(extruder))
        command.miss = Miss::OtherTool;
    return command;
}

// M207 (Retract) where the printer's Machine limits page has it in use: RepRapFirmware and Rapid, with How to apply
// limits not at Ignore (the field is greyed out there, and the estimate does not read it either)
FirmwareCommand firmware_command(const DynamicPrintConfig &presets, int extruder)
{
    FirmwareCommand command;
    const ConfigOption *flavor = presets.option("gcode_flavor");
    if (flavor == nullptr || flavor->type() != coEnum ||
        machine_limits_family(GCodeFlavor(flavor->getInt())) != MachineLimitsFamily::RepRapFirmware)
    {
        command.miss = Miss::NoField;
        return command;
    }
    const ConfigOption *usage = presets.option("machine_limits_usage");
    if (usage == nullptr || usage->type() != coEnum ||
        !machine_limits_in_use(GCodeFlavor(flavor->getInt()), MachineLimitsUsage(usage->getInt())))
    {
        command.miss = Miss::LimitsIgnored;
        return command;
    }
    const auto *field = presets.option<ConfigOptionString>("machine_rrf_m207");
    return read_m207(field != nullptr ? std::string_view(field->value) : std::string_view(), extruder);
}

// A letter's number in the setting's unit where the setting takes it. A letter out of range goes to the next source.
LetterRead firmware_letter(const FirmwareCommand &command, const HeldKeys &keys)
{
    LetterRead read;
    if (command.miss != Miss::None)
    {
        read.miss = command.miss;
        return read;
    }
    const std::optional<double> &number = command.letters[size_t(keys.letter - 'A')];
    if (!number)
    {
        read.value = keys.left_out;
        read.miss = keys.left_out ? Miss::LetterDefault : Miss::LetterMissing;
        return read;
    }
    const double value = keys.speed ? *number / 60. : *number;
    if ((keys.low_taken ? value < keys.low : value <= keys.low) || value > keys.high)
    {
        read.miss = Miss::OutOfRange;
        return read;
    }
    read.value = value;
    return read;
}

// With firmware retraction off, the configuration the user's prints are sliced with, a greyed field included. With it
// on (a command, read or not), the firmware's, else the filament's override, else the setting's own default: a greyed
// field holds whatever was there before and is not what the printer does.
CalibrationHeldValue held_value(const DynamicPrintConfig &presets, size_t index, const HeldKeys &keys,
                                const std::optional<FirmwareCommand> &command)
{
    CalibrationHeldValue held;
    if (!command)
    {
        bool from_filament = false;
        held.value = held_number(in_force(presets, keys.printer, keys.filament, index, from_filament), keys);
        held.source = from_filament ? Source::Filament : Source::Printer;
        held.miss = Miss::NotAsked;
        return held;
    }
    const LetterRead letter = firmware_letter(*command, keys);
    const std::optional<double> own = number_at(presets, keys.filament, index);
    held.miss = letter.miss;
    if (letter.value)
    {
        held.value = held_number(*letter.value, keys);
        held.source = Source::Firmware;
        if (own && !alike(held_number(*own, keys), held.value, keys))
            held.filament_differs = held_number(*own, keys);
    }
    else if (own)
    {
        held.value = held_number(*own, keys);
        held.source = Source::Filament;
    }
    else
    {
        held.value = held_number(setting_default(keys.printer, index), keys);
        held.source = Source::Default;
    }
    return held;
}

// The lift is never greyed out, so the profile's own lift in force is the user's on every printer: Maximum ramping
// lift where Use ramping lift is in force, else Lift height. The firmware lifts by its Z on top of it.
CalibrationHeldValue held_lift(const DynamicPrintConfig &presets, size_t index,
                               const std::optional<FirmwareCommand> &command)
{
    bool from_filament = false;
    const bool ramping = in_force(presets, "travel_ramping_lift", "filament_travel_ramping_lift", index,
                                  from_filament) != 0.;
    const double lift = ramping ? in_force(presets, "travel_max_lift", "filament_travel_max_lift", index, from_filament)
                                : in_force(presets, "retract_lift", "filament_retract_lift", index, from_filament);
    CalibrationHeldValue held;
    held.value = lift;
    held.source = from_filament ? Source::Filament : Source::Printer;
    held.miss = Miss::NotAsked;
    if (!command)
        return held;
    const LetterRead letter = firmware_letter(*command, LIFT);
    held.miss = letter.miss;
    if (letter.value)
    {
        held.value = lift + *letter.value;
        held.source = Source::Firmware;
    }
    return held;
}

} // namespace

CalibrationRetraction calibration_retraction(const DynamicPrintConfig &presets, int extruder)
{
    const size_t index = size_t(std::max(extruder, 0));
    const ConfigOption *switch_on = presets.option("use_firmware_retraction");
    CalibrationRetraction retraction;
    retraction.firmware_retraction = switch_on != nullptr && switch_on->type() == coBool && switch_on->getBool();
    std::optional<FirmwareCommand> command;
    if (retraction.firmware_retraction)
        command = firmware_command(presets, extruder);
    retraction.length = held_value(presets, index, LENGTH, command);
    retraction.speed = held_value(presets, index, SPEED, command);
    retraction.deretract_speed = held_value(presets, index, DERETRACT_SPEED, command);
    retraction.restart_extra = held_value(presets, index, RESTART_EXTRA, command);
    retraction.lift = held_lift(presets, index, command);
    return retraction;
}

} // namespace Luminary
