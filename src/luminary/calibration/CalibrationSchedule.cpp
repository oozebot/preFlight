///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationSchedule.hpp"
#include "CalibrationCodes.hpp"

#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/gcode/writer/GCodeWriter.hpp"

#include <fast_float.h>

#include <cmath>
#include <cstddef>
#include <iomanip>
#include <locale>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

constexpr std::string_view NOZZLE_TEMPERATURE = "nozzle_temperature";
constexpr std::string_view PRESSURE_ADVANCE = "pressure_advance";

// ---- the reading of a line ----------------------------------------------------------------------------------------

enum class Command
{
    M104,
    M109,
    G10,
    M568,
    SetHeater,
    Point, // M104 or M109, a point and digits
    M572,
    M900,
    SetPressureAdvance,
    Recall // M501 or M502: every stored setting put back
};

// A command of a flavour and the words that may follow it
struct Head
{
    std::string_view name;
    Command command;
    std::string_view tool; // the letter or name of the tool word; empty when the command has none
    bool tool_required;
    std::string_view value; // the letter or name of the value word; empty when the command has none
    std::string_view also;  // a word allowed beside the tool and value words whose value is a plain decimal number;
                            // empty when there is none
    bool named;             // each word is a name, = and its argument; otherwise a letter and its argument
};

constexpr Head KLIPPER_HEADS[] = {
    {"M104", Command::M104, "T", false, "S", "", false},
    {"M109", Command::M109, "T", false, "S", "", false},
    {"SET_HEATER_TEMPERATURE", Command::SetHeater, "HEATER", true, "TARGET", "", true},
};

constexpr Head REPRAP_HEADS[] = {
    {"G10", Command::G10, "P", true, "S", "R", false},
    {"M568", Command::M568, "P", true, "S", "R", false},
    {"M104", Command::M104, "T", false, "S", "", false},
    {"M109", Command::M109, "T", false, "", "", false},
};

constexpr Head MARLIN_HEADS[] = {
    {"M104", Command::M104, "T", false, "S", "", false},
    {"M109", Command::M109, "T", false, "", "", false},
};

// M104 or M109 followed by a point and digits, read as a command on every flavour
constexpr Head POINT_HEAD = {"", Command::Point, "T", false, "", "", false};

// The commands that can change the pressure advance. The D word is one drive or several joined by colons, and
// EXTRUDER is a Klipper extruder.
constexpr Head KLIPPER_ADVANCE_HEADS[] = {
    {"SET_PRESSURE_ADVANCE", Command::SetPressureAdvance, "EXTRUDER", false, "ADVANCE", "SMOOTH_TIME", true},
};

constexpr Head REPRAP_ADVANCE_HEADS[] = {
    {"M572", Command::M572, "D", false, "S", "", false},
};

constexpr Head MARLIN_ADVANCE_HEADS[] = {
    {"M900", Command::M900, "T", false, "K", "", false},
    {"M501", Command::Recall, "", false, "", "", false},
    {"M502", Command::Recall, "", false, "", "", false},
};

// Legacy Marlin keeps one K for every extruder: its M900 takes no tool word
constexpr Head MARLIN_LEGACY_ADVANCE_HEADS[] = {
    {"M900", Command::M900, "", false, "K", "", false},
    {"M501", Command::Recall, "", false, "", "", false},
    {"M502", Command::Recall, "", false, "", "", false},
};

std::span<const Head> heads_of(std::string_view action, GCodeFlavor flavor)
{
    if (action == NOZZLE_TEMPERATURE)
        switch (flavor)
        {
        case gcfKlipper:
            return KLIPPER_HEADS;
        case gcfRepRapFirmware:
        case gcfRapid:
            return REPRAP_HEADS;
        case gcfMarlinFirmware:
        case gcfMarlinLegacy:
            return MARLIN_HEADS;
        default:
            return {};
        }
    if (action == PRESSURE_ADVANCE)
        switch (flavor)
        {
        case gcfKlipper:
            return KLIPPER_ADVANCE_HEADS;
        case gcfRepRapFirmware:
        case gcfRapid:
            return REPRAP_ADVANCE_HEADS;
        case gcfMarlinFirmware:
            return MARLIN_ADVANCE_HEADS;
        case gcfMarlinLegacy:
            return MARLIN_LEGACY_ADVANCE_HEADS;
        default:
            return {};
        }
    return {};
}

bool marlin(GCodeFlavor flavor)
{
    return flavor == gcfMarlinFirmware || flavor == gcfMarlinLegacy;
}

bool reprap(GCodeFlavor flavor)
{
    return flavor == gcfRepRapFirmware || flavor == gcfRapid;
}

bool blank(char c)
{
    return c == ' ' || c == '\t';
}

bool digit(char c)
{
    return c >= '0' && c <= '9';
}

bool letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

char upper(char c)
{
    return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
}

bool lower(char c)
{
    return c >= 'a' && c <= 'z';
}

bool has_lower(std::string_view text)
{
    for (const char c : text)
        if (lower(c))
            return true;
    return false;
}

// The two equal, case ignored
bool same(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (upper(a[i]) != upper(b[i]))
            return false;
    return true;
}

bool begins_with(std::string_view text, std::string_view head)
{
    return text.size() >= head.size() && same(text.substr(0, head.size()), head);
}

bool all_digits(std::string_view text)
{
    if (text.empty())
        return false;
    for (const char c : text)
        if (!digit(c))
            return false;
    return true;
}

// The next word of rest, split at blanks; rest keeps what follows it. Empty at the end.
std::string_view next_word(std::string_view &rest)
{
    size_t from = 0;
    while (from < rest.size() && blank(rest[from]))
        ++from;
    size_t to = from;
    while (to < rest.size() && !blank(rest[to]))
        ++to;
    const std::string_view word = rest.substr(from, to - from);
    rest.remove_prefix(to);
    return word;
}

// Digits, then a point and digits or nothing
bool plain_decimal(std::string_view text)
{
    const size_t point = text.find('.');
    if (point == std::string_view::npos)
        return all_digits(text);
    return all_digits(text.substr(0, point)) && all_digits(text.substr(point + 1));
}

// The value of a plain decimal word
std::optional<double> plain_number(std::string_view text)
{
    if (!plain_decimal(text))
        return std::nullopt;
    double value = 0.;
    const char *end = text.data() + text.size();
    const auto result = fast_float::from_chars(text.data(), end, value);
    if (result.ec != std::errc() || result.ptr != end || !std::isfinite(value))
        return std::nullopt;
    return value;
}

// A tool word's argument: whether it is a whole number, a minus and digits or digits, and whether it is tool
struct ToolNumber
{
    bool whole = false;
    bool is_tool = false;
};

ToolNumber tool_number(std::string_view text, int tool)
{
    const bool negative = !text.empty() && text[0] == '-';
    const std::string_view digits = negative ? text.substr(1) : text;
    if (!all_digits(digits))
        return {};
    const size_t first = digits.find_first_not_of('0');
    const std::string_view significant = first == std::string_view::npos ? std::string_view() : digits.substr(first);
    // A tool counts from 0 in an int: a number of more digits is another tool
    if (significant.size() > 9)
        return {true, false};
    int value = 0;
    for (const char c : significant)
        value = value * 10 + (c - '0');
    return {true, (negative ? -value : value) == tool};
}

// The name Klipper uses for the heater of tool
std::string heater_name(int tool)
{
    return tool == 0 ? std::string("extruder") : "extruder" + std::to_string(tool);
}

// The tool a Klipper EXTRUDER word refers to, ignoring case: "extruder" is tool 0, and "extruder" followed by digits
// that do not start with 0 is the tool of that number. whole is false when the word refers to no tool.
ToolNumber extruder_number(std::string_view text, int tool)
{
    constexpr std::string_view name = "extruder";
    if (!begins_with(text, name))
        return {};
    const std::string_view digits = text.substr(name.size());
    if (digits.empty())
        return {true, tool == 0};
    if (!all_digits(digits) || digits[0] == '0')
        return {};
    return tool_number(digits, tool);
}

// The drives of an M572 D word, whole numbers joined by colons: whole is true when every drive is a whole number,
// and is_tool when one of them is tool
ToolNumber drive_list(std::string_view text, int tool)
{
    ToolNumber out{true, false};
    size_t from = 0;
    while (true)
    {
        const size_t colon = text.find(':', from);
        const ToolNumber drive = tool_number(text.substr(from, colon - from), tool);
        out.whole = out.whole && drive.whole;
        out.is_tool = out.is_tool || drive.is_tool;
        if (colon == std::string_view::npos)
            return out;
        from = colon + 1;
    }
}

// Whether a tool word that appears once refers to a tool other than tool, read the way its command reads it
bool names_another_tool(const Head &head, std::string_view arg, int tool)
{
    ToolNumber number;
    switch (head.command)
    {
    case Command::SetHeater:
        // Any heater's name but the tool's
        return !arg.empty() && !same(arg, heater_name(tool));
    case Command::SetPressureAdvance:
        number = extruder_number(arg, tool);
        break;
    case Command::M572:
        number = drive_list(arg, tool);
        break;
    default:
        number = tool_number(arg, tool);
        break;
    }
    return number.whole && !number.is_tool;
}

// Whether a tool word that appears once, and refers to no other tool, is written the way its command expects
bool tool_word_read(const Head &head, std::string_view arg, int tool)
{
    if (head.named)
        return arg == heater_name(tool);
    if (head.command == Command::M572)
        return drive_list(arg, tool).whole;
    return tool_number(arg, tool).whole;
}

// How a line reads for the row's state on tool, and whether the line is that command alone: then leaving the line
// out leaves out nothing else.
struct LineReading
{
    CalibrationCommandReading reading;
    bool alone = false;
};

const LineReading NOTHING{};
const LineReading UNTOLD_ALONE{{CalibrationCommandRead::Untold, 0.}, true};
const LineReading UNTOLD_BESIDE{{CalibrationCommandRead::Untold, 0.}, false};

// A line whose first word is not one of the flavour's commands. Only the forms that may still set the state are
// read, each as Untold and not alone, since what else the line does is not read.
LineReading read_without_head(GCodeFlavor flavor, std::string_view first, std::string_view rest, int tool)
{
    if (flavor == gcfKlipper)
        return same(first, "TURN_OFF_HEATERS") ? UNTOLD_BESIDE : NOTHING;
    if (!reprap(flavor))
        return NOTHING;
    // A tool change: the test's tool changes nothing, another tool may heat to its own value
    if (first.size() > 1 && upper(first[0]) == 'T')
    {
        const std::string_view number = first.substr(1);
        const ToolNumber selected = tool_number(number, tool);
        if (selected.whole)
            return selected.is_tool ? NOTHING : UNTOLD_BESIDE;
        if (plain_decimal(number[0] == '-' ? number.substr(1) : number))
            return UNTOLD_BESIDE;
    }
    // A command of the flavour after another command on the line
    for (std::string_view word = next_word(rest); !word.empty(); word = next_word(rest))
        for (const Head &head : REPRAP_HEADS)
            if (begins_with(word, head.name))
                return UNTOLD_BESIDE;
    return NOTHING;
}

// A line whose first word is not a pressure advance command. On RepRapFirmware and Rapid, an M572 after another
// command on the same line reads as Untold and not alone. Nothing else is read.
LineReading advance_without_head(GCodeFlavor flavor, std::string_view rest)
{
    if (!reprap(flavor))
        return NOTHING;
    for (std::string_view word = next_word(rest); !word.empty(); word = next_word(rest))
        for (const Head &head : REPRAP_ADVANCE_HEADS)
            if (begins_with(word, head.name))
                return UNTOLD_BESIDE;
    return NOTHING;
}

// ---- the reading of a line for a row written from lines -----------------------------------------------------------

// The argument of the row named name, by its index; -1 for a name that is none of the row's arguments
int arg_index(const CalibrationCommandRow &row, std::string_view name)
{
    for (size_t i = 0; i < row.args.size(); ++i)
        if (std::string_view(row.args[i].name) == name)
            return int(i);
    return -1;
}

// A word of a template after its command: its key, and the argument whose place follows the key
struct TemplateWord
{
    std::string_view key;
    int arg = -1;        // the argument's index in the row; -1 for a flag, a key with no place
    bool quoted = false; // the place is inside quotes, as in P"{type}"
};

struct LineTemplate
{
    std::string_view command;
    std::vector<TemplateWord> words;
    bool valid = true; // every place names an argument of the row, and that argument's per_unit is above 0
};

// A row's templates as the reader takes them, and whether the row's keys are joined to their values by =
struct RowTemplates
{
    std::vector<LineTemplate> lines;
    bool named = false;
};

RowTemplates parse_templates(const CalibrationCommandRow &row)
{
    RowTemplates out;
    for (const char *text : row.lines)
    {
        LineTemplate parsed;
        std::string_view rest(text);
        parsed.command = next_word(rest);
        for (std::string_view word = next_word(rest); !word.empty(); word = next_word(rest))
        {
            TemplateWord tw;
            const size_t open = word.find('{');
            if (open == std::string_view::npos)
            {
                tw.key = word;
                parsed.words.push_back(tw);
                continue;
            }
            const size_t close = word.find('}', open);
            std::string_view key = word.substr(0, open);
            if (!key.empty() && key.back() == '"')
            {
                tw.quoted = true;
                key.remove_suffix(1);
            }
            if (!key.empty() && key.back() == '=')
            {
                out.named = true;
                key.remove_suffix(1);
            }
            tw.key = key;
            tw.arg = close == std::string_view::npos ? -1 : arg_index(row, word.substr(open + 1, close - open - 1));
            // A number is read as the word's number over per_unit, so an argument whose per_unit is not above 0 has
            // no reading
            if (tw.arg < 0 || !(row.args[size_t(tw.arg)].per_unit > 0.))
                parsed.valid = false;
            parsed.words.push_back(tw);
        }
        out.lines.push_back(std::move(parsed));
    }
    return out;
}

// The parsed templates of a row of the table, parsed once; null for a row that is not one of the table's own
const RowTemplates *table_templates(const CalibrationCommandRow &row)
{
    static const std::vector<RowTemplates> parsed = []
    {
        std::vector<RowTemplates> out;
        for (const CalibrationCommandRow &each : calibration_command_rows())
            out.push_back(parse_templates(each));
        return out;
    }();
    const std::vector<CalibrationCommandRow> &rows = calibration_command_rows();
    for (size_t i = 0; i < rows.size(); ++i)
        if (&rows[i] == &row)
            return &parsed[i];
    return nullptr;
}

// A word of a line after its command, split as the row's keys are written
struct LineWord
{
    std::string_view key, text;
};

// How a line reads for a row written from lines. The comment, the checksum, the ending and a leading line number are
// dropped, and a command or a key is compared with its case ignored. A first word that is not the row's command reads
// as Untold beside the rest where it is one of the row's other commands that change the state, or, on RepRapFirmware
// and Rapid, where a later word begins with one of them or with the row's command; it reads as Untold where it begins
// with the row's command and goes on with anything but a digit. Otherwise a line with none of the row's keys is
// Nothing. A line whose keys are exactly one template's, each once, with plain decimal numbers, a choice one of the
// row's texts, a flag with no text and the two keys of one argument equal, is a Value; each number it reads is the
// word's number over its argument's per_unit. Anything else, and on Marlin a line its firmware does not run as
// written, is Untold: alone where every word's key is the row's or the row is a whole command, but never on
// RepRapFirmware and Rapid where a word after the command begins with G, M or T.
LineReading read_lines_row(const CalibrationCommandRow &row, std::string_view line)
{
    RowTemplates own;
    const RowTemplates *templates = table_templates(row);
    if (templates == nullptr)
    {
        own = parse_templates(row);
        templates = &own;
    }
    if (templates->lines.empty() || templates->lines.front().command.empty())
        return NOTHING;
    const std::string_view command = templates->lines.front().command;

    // A comment, a checksum and the line's ending are not read
    line = line.substr(0, line.find(';'));
    line = line.substr(0, line.find('*'));
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        line.remove_suffix(1);

    std::string_view rest = line;
    std::string_view first = next_word(rest);
    // A leading line number
    bool number_lower = false;
    if (first.size() > 1 && upper(first[0]) == 'N' && all_digits(first.substr(1)))
    {
        number_lower = lower(first[0]);
        first = next_word(rest);
    }
    if (first.empty())
        return NOTHING;
    // A tab in the blanks before the first word, including those around a line number
    const bool tab_before = line.substr(0, size_t(first.data() - line.data())).find('\t') != std::string_view::npos;
    const std::string_view after = rest; // the words after the first

    // RepRapFirmware and Rapid run every command on a line, so a line with a word that may be another command is kept
    bool other_command = false;
    if (reprap(row.flavor))
    {
        std::string_view words = after;
        for (std::string_view word = next_word(words); !word.empty(); word = next_word(words))
        {
            const char letter_of_word = upper(word[0]);
            if (letter_of_word == 'G' || letter_of_word == 'M' || letter_of_word == 'T')
                other_command = true;
        }
    }
    const auto untold = [other_command](bool alone)
    {
        return alone && !other_command ? UNTOLD_ALONE : UNTOLD_BESIDE;
    };

    if (!same(first, command))
    {
        // Another command that changes the state, such as M501, which puts every stored setting back
        for (const char *also : row.also)
            if (same(first, also))
                return UNTOLD_BESIDE;
        // The command's name going on with anything but a digit is this command, not read; with a digit it is another
        if (begins_with(first, command) && !digit(first[command.size()]))
        {
            std::string_view words = after;
            return untold(next_word(words).empty() || row.whole_command);
        }
        // On RepRapFirmware and Rapid the command, or another that changes the state, after another command
        if (reprap(row.flavor))
        {
            std::string_view words = after;
            for (std::string_view word = next_word(words); !word.empty(); word = next_word(words))
            {
                if (begins_with(word, command))
                    return UNTOLD_BESIDE;
                for (const char *also : row.also)
                    if (begins_with(word, also))
                        return UNTOLD_BESIDE;
            }
        }
        return NOTHING;
    }

    // Each word a key and its text: at the = where the row's keys have one, else after the first letter
    std::vector<LineWord> words;
    bool foreign = false;   // a word whose key is none of the row's
    size_t words_lower = 0; // words that begin with a lower-case letter
    std::string_view scan = after;
    for (std::string_view word = next_word(scan); !word.empty(); word = next_word(scan))
    {
        if (lower(word[0]))
            ++words_lower;
        LineWord split;
        if (templates->named)
        {
            const size_t equals = word.find('=');
            if (equals == std::string_view::npos || equals == 0)
            {
                foreign = true;
                continue;
            }
            split = {word.substr(0, equals), word.substr(equals + 1)};
        }
        else
            split = {word.substr(0, 1), word.substr(1)};
        bool rows_key = false;
        for (const LineTemplate &t : templates->lines)
            for (const TemplateWord &tw : t.words)
                rows_key = rows_key || same(split.key, tw.key);
        if (rows_key)
            words.push_back(split);
        else
            foreign = true;
    }
    // No key of the row: the command sets other things, or only reports
    if (words.empty())
        return NOTHING;
    const bool alone = !foreign || row.whole_command;

    // Marlin as shipped does not run a command that comes after a tab, is written in lower case or has a lower-case
    // line number, and it ignores every lower-case word
    if (marlin(row.flavor) && (tab_before || number_lower || has_lower(first) || words_lower > 0))
        return untold(alone);
    if (foreign)
        return untold(alone);

    for (const LineTemplate &t : templates->lines)
    {
        if (!t.valid || t.words.size() != words.size())
            continue;
        // Each of the template's keys once on the line; with as many words, the line's keys are then exactly these
        bool keys_match = true;
        for (const TemplateWord &tw : t.words)
        {
            size_t found = 0;
            for (const LineWord &word : words)
                found += same(word.key, tw.key) ? 1 : 0;
            keys_match = keys_match && found == 1;
        }
        if (!keys_match)
            continue;

        // The value each argument of the row is set to: a number, or a choice's token
        std::vector<std::optional<double>> numbers(row.args.size());
        std::vector<const char *> tokens(row.args.size(), nullptr);
        for (const TemplateWord &tw : t.words)
        {
            std::string_view text;
            for (const LineWord &word : words)
                if (same(word.key, tw.key))
                    text = word.text;
            if (tw.arg < 0)
            {
                // A flag has no text
                if (!text.empty())
                    return untold(alone);
                continue;
            }
            const CalibrationCommandArg &arg = row.args[size_t(tw.arg)];
            if (!arg.options.empty())
            {
                if (tw.quoted)
                {
                    if (text.size() < 2 || text.front() != '"' || text.back() != '"')
                        return untold(alone);
                    text = text.substr(1, text.size() - 2);
                }
                const char *token = nullptr;
                for (const CalibrationCommandOption &option : arg.options)
                    if (same(text, option.text))
                        token = option.token;
                if (token == nullptr)
                    return untold(alone);
                // Two keys of one argument must set it to the same value
                const char *&held = tokens[size_t(tw.arg)];
                if (held != nullptr && std::string_view(held) != token)
                    return untold(alone);
                held = token;
            }
            else
            {
                // The word's number as written; two keys of one argument are compared before it is turned into the
                // argument's unit
                const std::optional<double> number = plain_number(text);
                if (!number.has_value())
                    return untold(alone);
                std::optional<double> &held = numbers[size_t(tw.arg)];
                if (held.has_value() && *held != *number)
                    return untold(alone);
                held = number;
            }
        }

        // Each argument the line sets, by its place in the row, in the argument's unit; the value is that of the first
        // number among them
        LineReading reading{{CalibrationCommandRead::Value, 0.}, true};
        bool valued = false;
        for (size_t i = 0; i < row.args.size(); ++i)
        {
            if (tokens[i] != nullptr)
                reading.reading.args.emplace_back(int(i), tokens[i]);
            else if (numbers[i].has_value())
            {
                const double value = *numbers[i] / row.args[i].per_unit;
                reading.reading.args.emplace_back(int(i), calibration_number_token(value));
                if (!valued)
                    reading.reading.value = value;
                valued = true;
            }
        }
        return reading;
    }
    return untold(alone);
}

// The one reader of a line for a row of the table
LineReading read_line(const CalibrationCommandRow &row, std::string_view line, int tool)
{
    if (row.writer == CalibrationCommandWriter::Lines)
        return read_lines_row(row, line);

    const std::span<const Head> heads = heads_of(row.action, row.flavor);
    if (heads.empty())
        return NOTHING;

    // A comment, a checksum and the line's ending are not read
    line = line.substr(0, line.find(';'));
    line = line.substr(0, line.find('*'));
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        line.remove_suffix(1);

    std::string_view rest = line;
    std::string_view first = next_word(rest);
    // A leading line number
    bool number_lower = false;
    if (first.size() > 1 && upper(first[0]) == 'N' && all_digits(first.substr(1)))
    {
        number_lower = lower(first[0]);
        first = next_word(rest);
    }
    if (first.empty())
        return NOTHING;
    // A tab in the blanks before the first word, including those around a line number
    const bool tab_before = line.substr(0, size_t(first.data() - line.data())).find('\t') != std::string_view::npos;

    const Head *head = nullptr;
    for (const Head &candidate : heads)
        if (same(first, candidate.name))
            head = &candidate;
    if (head == nullptr && row.action == NOZZLE_TEMPERATURE)
        for (const std::string_view name : {std::string_view("M104"), std::string_view("M109")})
            if (begins_with(first, name) && first.size() > name.size() + 1 && first[name.size()] == '.' &&
                all_digits(first.substr(name.size() + 1)))
                head = &POINT_HEAD;
    if (head == nullptr)
    {
        // A first word that starts with a command's name and goes on: followed by a digit, it is another command;
        // followed by anything else, it is this command and is not read. M501 and M502 restore every stored
        // setting, so leaving their line out would leave out more than the state.
        for (const Head &candidate : heads)
            if (begins_with(first, candidate.name))
            {
                if (!digit(first[candidate.name.size()]))
                {
                    const bool beside = candidate.command == Command::Recall || !next_word(rest).empty();
                    return beside ? UNTOLD_BESIDE : UNTOLD_ALONE;
                }
                break;
            }
        return row.action == PRESSURE_ADVANCE ? advance_without_head(row.flavor, rest)
                                              : read_without_head(row.flavor, first, rest, tool);
    }

    size_t words = 0;       // every word after the command
    size_t words_lower = 0; // words that begin with a lower-case letter
    size_t tools = 0, values = 0, alsos = 0, others = 0, unsplit = 0;
    size_t value_or_active = 0; // words whose letter is S or A
    size_t commands = 0;        // words whose letter is G or M: another command on the line
    size_t not_psr = 0;         // words whose letter is none of P, S and R
    std::string_view tool_arg, value_arg, also_arg;
    for (std::string_view word = next_word(rest); !word.empty(); word = next_word(rest))
    {
        ++words;
        if (lower(word[0]))
            ++words_lower;
        std::string_view key, arg;
        if (head->named)
        {
            const size_t equals = word.find('=');
            if (equals == std::string_view::npos || equals == 0)
            {
                ++unsplit;
                continue;
            }
            key = word.substr(0, equals);
            arg = word.substr(equals + 1);
        }
        else
        {
            const char first_letter = upper(word[0]);
            if (first_letter != 'P' && first_letter != 'S' && first_letter != 'R')
                ++not_psr;
            if (!letter(word[0]))
            {
                ++unsplit;
                continue;
            }
            if (first_letter == 'S' || first_letter == 'A')
                ++value_or_active;
            if (first_letter == 'G' || first_letter == 'M')
                ++commands;
            key = word.substr(0, 1);
            arg = word.substr(1);
        }
        if (!head->tool.empty() && same(key, head->tool))
        {
            if (tools++ == 0)
                tool_arg = arg;
        }
        else if (!head->value.empty() && same(key, head->value))
        {
            if (values++ == 0)
                value_arg = arg;
        }
        else if (!head->also.empty() && same(key, head->also))
        {
            if (alsos++ == 0)
                also_arg = arg;
        }
        else
            ++others;
    }

    // The line is kept when another command is on it, on a G10 with a word that may set a tool offset, and on M501
    // and M502, which restore every stored setting
    const bool beside = (!head->named && commands > 0) || (head->command == Command::G10 && not_psr > 0) ||
                        head->command == Command::Recall;
    const LineReading untold = beside ? UNTOLD_BESIDE : UNTOLD_ALONE;

    // Marlin as shipped does not run a command that comes after a tab, is written in lower case or has a lower-case
    // line number, and it ignores every lower-case word
    if (marlin(row.flavor) && (tab_before || number_lower || has_lower(first) || words_lower > 0))
        return untold;
    // A single tool word that refers to another tool. Marlin 2 keeps one K for all extruders unless it is built with
    // one per extruder, so its M900 for another tool may still change the test tool's K.
    if (tools == 1 && names_another_tool(*head, tool_arg, tool))
        return (head->command == Command::M900 && row.flavor == gcfMarlinFirmware) ? untold : NOTHING;
    // A G10 or M568 that sets no active temperature: a retraction, an offset, a report or the standby alone
    if ((head->command == Command::G10 || head->command == Command::M568) && value_or_active == 0)
        return NOTHING;
    // An M572 without an S word, or an M900 with no words, only reports the current value
    if ((head->command == Command::M572 && values == 0) || (head->command == Command::M900 && words == 0))
        return NOTHING;

    if (head->value.empty())
        return untold;
    if (others > 0 || unsplit > 0 || tools > 1 || values != 1 || alsos > 1)
        return untold;
    if (tools == 0 && head->tool_required)
        return untold;
    if (tools == 1 && !tool_word_read(*head, tool_arg, tool))
        return untold;
    if (alsos == 1 && !plain_decimal(also_arg))
        return untold;
    const std::optional<double> value = plain_number(value_arg);
    if (!value.has_value())
        return untold;
    // The row's one argument, as a cause carries the number
    return {{CalibrationCommandRead::Value, *value, {{0, calibration_number_token(*value)}}}, true};
}

// ---- the schedule's note and counters -----------------------------------------------------------------------------

// Whether the writer wrote a command for the row's state since that note was last cleared
bool state_noted(const CalibrationCommandRow &row, const GCodeWriter &writer)
{
    if (row.action == NOZZLE_TEMPERATURE)
        return writer.nozzle_temperature_noted();
    if (row.action == PRESSURE_ADVANCE)
        return writer.pressure_advance_noted();
    return false;
}

void clear_state_note(const CalibrationCommandRow &row, const GCodeWriter &writer)
{
    if (row.action == NOZZLE_TEMPERATURE)
        writer.clear_nozzle_temperature_note();
    else if (row.action == PRESSURE_ADVANCE)
        writer.clear_pressure_advance_note();
}

// Counters that more than one function raises, each through its own function below
void count_reasserted()
{
    DBG_COUNT("CAL_REASSERTED");
}

void count_schedule_guard()
{
    DBG_COUNT("CAL_SCHEDULE_GUARD");
}

void count_command_text_guard()
{
    DBG_COUNT("CAL_COMMAND_TEXT_GUARD");
}

// Clears the note of a line a custom G-code kept, and counts it where no command was written since it was set
void clear_kept_line(bool &kept_line, bool answered)
{
    if (kept_line && !answered)
        DBG_COUNT("CAL_KEPT_LINE_UNANSWERED");
    kept_line = false;
}

// ---- the writing of a row's lines ---------------------------------------------------------------------------------

// A number with exactly decimals places and a full stop for its point, whatever the locale. A value that rounds to
// zero carries no sign.
std::string fixed_text(double value, int decimals)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(decimals) << value;
    std::string text = out.str();
    if (!text.empty() && text[0] == '-' && text.find_first_of("123456789") == std::string::npos)
        text.erase(0, 1);
    return text;
}

// The value of a number as fixed_text writes it, a minus allowed; none for any other text
std::optional<double> fixed_number(std::string_view text)
{
    const bool negative = !text.empty() && text[0] == '-';
    const std::optional<double> magnitude = plain_number(negative ? text.substr(1) : text);
    if (!magnitude.has_value())
        return std::nullopt;
    return negative ? -*magnitude : *magnitude;
}

// The number a line carries for value of arg. In the argument's own unit: the value with the argument's decimals.
// Otherwise: the value as its decimals write it, times per_unit, as a whole number. Empty where per_unit is not above
// 0 or the product is not whole.
std::string number_text(const CalibrationCommandArg &arg, double value)
{
    if (!(arg.per_unit > 0.))
        return std::string();
    const std::string own = fixed_text(value, arg.whole ? 0 : arg.decimals);
    if (arg.per_unit == 1.)
        return own;
    // The value as the argument's decimals write it, so that a value off the step gives the number of its step
    const std::optional<double> written = fixed_number(own);
    if (!written.has_value())
        return std::string();
    const double product = *written * arg.per_unit;
    if (!(std::abs(product - std::round(product)) <= 1e-9))
        return std::string();
    return fixed_text(product, 0);
}

// The lines of a row written from lines, each place filled and each line ended by a line break. With Swept a line
// none of whose places is a swept argument is left out. Empty, with the guard, for a place that names no argument of
// the row, a choice's token the row has no option of, or a number the command cannot carry.
std::string lines_text(const CalibrationCommandRow &row, const std::vector<CalibrationArgValue> &args,
                       const std::vector<bool> &swept, CalibrationWrite write)
{
    std::string out;
    for (const char *line : row.lines)
    {
        const std::string_view text(line);
        std::string written;
        bool carries_swept = false;
        size_t from = 0;
        while (true)
        {
            const size_t open = text.find('{', from);
            if (open == std::string_view::npos)
            {
                written.append(text.substr(from));
                break;
            }
            const size_t close = text.find('}', open);
            const int arg = close == std::string_view::npos ? -1
                                                            : arg_index(row, text.substr(open + 1, close - open - 1));
            if (arg < 0)
            {
                count_command_text_guard();
                return std::string();
            }
            written.append(text.substr(from, open - from));
            const CalibrationCommandArg &def = row.args[size_t(arg)];
            const CalibrationArgValue &value = args[size_t(arg)];
            if (!def.options.empty())
            {
                const CalibrationCommandOption *option = nullptr;
                for (const CalibrationCommandOption &candidate : def.options)
                    if (value.token == candidate.token)
                        option = &candidate;
                if (option == nullptr)
                {
                    count_command_text_guard();
                    return std::string();
                }
                written += option->text;
            }
            else
            {
                const std::string number = number_text(def, value.number);
                if (number.empty())
                {
                    count_command_text_guard();
                    return std::string();
                }
                written += number;
            }
            carries_swept = carries_swept || (size_t(arg) < swept.size() && swept[size_t(arg)]);
            from = close + 1;
        }
        if (write == CalibrationWrite::Swept && !carries_swept)
            continue;
        out += written;
        out += '\n';
    }
    return out;
}

} // namespace

std::optional<double> calibration_configured_value(const CalibrationCommandRow &row, const PrintConfig &config,
                                                   int tool)
{
    switch (row.writer)
    {
    case CalibrationCommandWriter::Temperature:
    {
        const int degrees = config.temperature.values.empty() ? 0 : config.temperature.get_at(size_t(tool));
        if (degrees > 0)
            return double(degrees);
        return std::nullopt;
    }
    case CalibrationCommandWriter::PressureAdvance:
        // The filament's pressure advance when Enable pressure advance is on, as the engine writes it when it selects
        // the tool; 0 is then a real value
        if (!config.filament_enable_pressure_advance.values.empty() &&
            !config.filament_pressure_advance.values.empty() &&
            config.filament_enable_pressure_advance.get_at(size_t(tool)))
            return config.filament_pressure_advance.get_at(size_t(tool));
        return std::nullopt;
    case CalibrationCommandWriter::Lines:
        // The configuration holds no value of a state written from lines
        return std::nullopt;
    }
    return std::nullopt;
}

namespace
{

// The configuration's value as a mark's ;CAL set line carries it: for the pressure advance the number the writer's
// command carries, for any other state the value itself
std::string configured_token(const CalibrationCommandRow &row, double value)
{
    return row.action == PRESSURE_ADVANCE ? GCodeWriter::pressure_advance_number(value)
                                          : calibration_number_token(value);
}

// The command of one write of the schedule: each argument of the test, with value at every swept one. The schedule's
// first command is whole; once one is written, every later one is written with only the lines that carry a swept
// argument, so a line of held values is sent once.
std::string scheduled_command(const CalibrationCommandRow &row, const GCodeWriter &writer,
                              const CalibrationResolved &resolved, double value, bool &whole_written)
{
    std::vector<CalibrationArgValue> args;
    std::vector<bool> swept;
    for (const CalibrationActionArg &arg : resolved.action_args)
    {
        args.push_back(arg.swept ? CalibrationArgValue{value} : CalibrationArgValue{arg.value, arg.token});
        swept.push_back(arg.swept);
    }
    std::string text = calibration_command_text(row, writer, resolved.extruder, args, swept,
                                                whole_written ? CalibrationWrite::Swept : CalibrationWrite::Whole);
    if (!text.empty())
        whole_written = true;
    return text;
}

} // namespace

// ---- the command table --------------------------------------------------------------------------------------------

const std::vector<CalibrationActionDef> &calibration_actions()
{
    // The two input shaper actions are not coded yet: they have their rows in the table but no test that sweeps them,
    // so no file may sweep or hold one.
    static const std::vector<CalibrationActionDef> actions = {
        {.name = "nozzle_temperature",
         .args = {{.name = "degrees", .kind = CalibrationArgKind::Number, .printed = nullptr}},
         .coded = true},
        {.name = "pressure_advance",
         .args = {{.name = "value",
                   .kind = CalibrationArgKind::Number,
                   // TRN: %1% is a pressure advance value, a number such as 0.1100, which the run printed in the band
                   // the user entered.
                   .printed = L("This run printed with a pressure advance of %1% in this band.")}},
         .coded = true},
        {.name = "input_shaper",
         .args = {{.name = "type", .kind = CalibrationArgKind::Choice, .printed = nullptr},
                  {.name = "frequency", .kind = CalibrationArgKind::Number, .printed = nullptr},
                  {.name = "damping", .kind = CalibrationArgKind::Number, .printed = nullptr}},
         .coded = false},
        {.name = "input_shaper_xy",
         .args = {{.name = "type", .kind = CalibrationArgKind::Choice, .printed = nullptr},
                  {.name = "frequency_x", .kind = CalibrationArgKind::Number, .printed = nullptr},
                  {.name = "frequency_y", .kind = CalibrationArgKind::Number, .printed = nullptr},
                  {.name = "damping_x", .kind = CalibrationArgKind::Number, .printed = nullptr},
                  {.name = "damping_y", .kind = CalibrationArgKind::Number, .printed = nullptr}},
         .coded = false},
        {.name = "square_corner_velocity",
         .args = {{.name = "speed",
                   .kind = CalibrationArgKind::Number,
                   // TRN: %1% is a speed in mm/s, such as 6.0, which the run printed in the band the user entered.
                   // Square corner velocity is the setting of Klipper firmware that limits the speed through a corner.
                   .printed = L("This run printed with a square corner velocity of %1% mm/s in this band.")}},
         .coded = true},
        {.name = "junction_deviation",
         .args = {{.name = "distance",
                   .kind = CalibrationArgKind::Number,
                   // TRN: %1% is a distance in mm, such as 0.050, which the run printed in the band the user entered.
                   // Junction deviation is the setting of Marlin firmware that limits the speed through a corner.
                   .printed = L("This run printed with a junction deviation of %1% mm in this band.")}},
         .coded = true},
        {.name = "jerk",
         .args = {{.name = "speed",
                   .kind = CalibrationArgKind::Number,
                   // TRN: %1% is a speed in mm/s, such as 8.0, which the run printed in the band the user entered.
                   // Jerk is the setting of the firmware that limits the speed through a corner.
                   .printed = L("This run printed with a jerk of %1% mm/s in this band.")}},
         .coded = true},
    };
    return actions;
}

namespace
{

// The input shaper types Klipper takes. Each ei type keeps the dampings capped names at or under its cap.
std::vector<CalibrationCommandOption> klipper_shaper_types(const std::vector<const char *> &capped)
{
    return {
        {.token = "zv", .text = "zv"},
        {.token = "mzv", .text = "mzv"},
        {.token = "zvd", .text = "zvd"},
        {.token = "ei", .text = "ei", .capped = capped, .cap = 0.4},
        {.token = "ei2", .text = "2hump_ei", .capped = capped, .cap = 0.3},
        {.token = "ei3", .text = "3hump_ei", .capped = capped, .cap = 0.2},
    };
}

// The input shaper types RepRapFirmware and Rapid take. Each ei type keeps the damping at or under its cap.
std::vector<CalibrationCommandOption> reprap_shaper_types()
{
    return {
        {.token = "mzv", .text = "mzv"},
        {.token = "zvd", .text = "zvd"},
        {.token = "zvdd", .text = "zvdd"},
        {.token = "zvddd", .text = "zvddd"},
        {.token = "ei2", .text = "ei2", .capped = {"damping"}, .cap = 0.3},
        {.token = "ei3", .text = "ei3", .capped = {"damping"}, .cap = 0.2},
    };
}

} // namespace

const std::vector<CalibrationCommandRow> &calibration_command_rows()
{
    // The texts the window shows for a cornering test. Each is named once, and most are given to the rows of several
    // firmwares.

    // TRN: A note shown before a cornering test is sliced. Cornering is how fast the print head may move through a
    // corner, and each band of the test prints with its own setting.
    const char *const firmware_maximum = L("Your printer's firmware may have its own maximum for cornering. Bands "
                                           "above it will all print at that maximum.");
    // TRN: A note shown before the test is sliced on a Marlin printer. Marlin firmware is built to limit the speed
    // through a corner by junction deviation or by classic jerk.
    const char *const built_with_junction_deviation = L("This test is set for firmware built with junction deviation.");
    // TRN: A note shown before the test is sliced on a Marlin printer. Marlin firmware is built to limit the speed
    // through a corner by junction deviation or by classic jerk.
    const char *const built_with_classic_jerk = L("This test is set for firmware built with classic jerk.");
    // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a square corner
    // velocity of 6.0 mm/s in this band." Its last character is its full stop. %2% is a line of Klipper's
    // configuration such as square_corner_velocity: 6. The line and [printer] stay as they are.
    const char *const klipper_form = L("%1% In your firmware, use %2% under [printer].");
    // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a junction
    // deviation of 0.050 mm in this band." Its last character is its full stop. %2% is a command such as M205 J0.05 or
    // M205 X8 Y8. The commands stay as they are.
    const char *const marlin_form = L("%1% In your firmware, use %2% followed by M500.");
    // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a jerk of 8.0 mm/s
    // in this band." Its last character is its full stop. %2% is a command such as M566 X480 Y480, which stays as it
    // is.
    const char *const reprap_form = L("%1% In your firmware, use %2%.");

    static const std::vector<CalibrationCommandRow> rows = {
        // The nozzle temperature in whole degrees, on the flavours whose command for it is known. The writer's own
        // emitter writes it, and a ridge prints at the configuration's value.
        {.action = "nozzle_temperature",
         .flavor = gcfKlipper,
         .args = {{.name = "degrees", .min = 1., .max = 1500., .whole = true}},
         .writer = CalibrationCommandWriter::Temperature,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "nozzle_temperature",
         .flavor = gcfRepRapFirmware,
         .args = {{.name = "degrees", .min = 1., .max = 1500., .whole = true}},
         .writer = CalibrationCommandWriter::Temperature,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "nozzle_temperature",
         .flavor = gcfRapid,
         .args = {{.name = "degrees", .min = 1., .max = 1500., .whole = true}},
         .writer = CalibrationCommandWriter::Temperature,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "nozzle_temperature",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "degrees", .min = 1., .max = 1500., .whole = true}},
         .writer = CalibrationCommandWriter::Temperature,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "nozzle_temperature",
         .flavor = gcfMarlinLegacy,
         .args = {{.name = "degrees", .min = 1., .max = 1500., .whole = true}},
         .writer = CalibrationCommandWriter::Temperature,
         .ridge = CalibrationRidgeValue::Configured},
        // The pressure advance on the same flavours, to the four decimals the writer's command writes
        {.action = "pressure_advance",
         .flavor = gcfKlipper,
         .args = {{.name = "value", .min = 0., .max = 10., .whole = false, .decimals = 4}},
         .writer = CalibrationCommandWriter::PressureAdvance,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "pressure_advance",
         .flavor = gcfRepRapFirmware,
         .args = {{.name = "value", .min = 0., .max = 10., .whole = false, .decimals = 4}},
         .writer = CalibrationCommandWriter::PressureAdvance,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "pressure_advance",
         .flavor = gcfRapid,
         .args = {{.name = "value", .min = 0., .max = 10., .whole = false, .decimals = 4}},
         .writer = CalibrationCommandWriter::PressureAdvance,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "pressure_advance",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "value", .min = 0., .max = 10., .whole = false, .decimals = 4}},
         .writer = CalibrationCommandWriter::PressureAdvance,
         .ridge = CalibrationRidgeValue::Configured},
        {.action = "pressure_advance",
         .flavor = gcfMarlinLegacy,
         .args = {{.name = "value", .min = 0., .max = 10., .whole = false, .decimals = 4}},
         .writer = CalibrationCommandWriter::PressureAdvance,
         .ridge = CalibrationRidgeValue::Configured},

        // The rows below are written from their lines, and a ridge prints at its band's value. Each action's first
        // row takes every argument of the action.

        // The input shaper, the same on both axes
        {.action = "input_shaper",
         .flavor = gcfKlipper,
         .args = {{.name = "type",
                   .min = 0.,
                   .max = 0.,
                   .whole = false,
                   .decimals = 0,
                   .options = klipper_shaper_types({"damping"})},
                  {.name = "frequency", .min = 0., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "damping", .min = 0., .max = 0.99, .whole = false, .decimals = 3}},
         .lines = {"SET_INPUT_SHAPER SHAPER_TYPE={type} SHAPER_FREQ_X={frequency} SHAPER_FREQ_Y={frequency} "
                   "DAMPING_RATIO_X={damping} DAMPING_RATIO_Y={damping}"},
         .whole_command = true},
        {.action = "input_shaper",
         .flavor = gcfRepRapFirmware,
         .args =
             {{.name = "type", .min = 0., .max = 0., .whole = false, .decimals = 0, .options = reprap_shaper_types()},
              {.name = "frequency", .min = 4., .max = 400., .whole = false, .decimals = 1},
              {.name = "damping", .min = 0., .max = 0.9, .whole = false, .decimals = 3}},
         .lines = {"M593 P\"{type}\" F{frequency} S{damping}"},
         .whole_command = true},
        {.action = "input_shaper",
         .flavor = gcfRapid,
         .args =
             {{.name = "type", .min = 0., .max = 0., .whole = false, .decimals = 0, .options = reprap_shaper_types()},
              {.name = "frequency", .min = 4., .max = 400., .whole = false, .decimals = 1},
              {.name = "damping", .min = 0., .max = 0.9, .whole = false, .decimals = 3}},
         .lines = {"M593 P\"{type}\" F{frequency} S{damping}"},
         .whole_command = true},
        {.action = "input_shaper",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "frequency", .min = 1., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "damping", .min = 0., .max = 1., .whole = false, .decimals = 3}},
         .lines = {"M593 F{frequency} D{damping}"},
         .whole_command = true,
         .also = {"M501", "M502"}},

        // The input shaper with each axis on its own
        {.action = "input_shaper_xy",
         .flavor = gcfKlipper,
         .args = {{.name = "type",
                   .min = 0.,
                   .max = 0.,
                   .whole = false,
                   .decimals = 0,
                   .options = klipper_shaper_types({"damping_x", "damping_y"})},
                  {.name = "frequency_x", .min = 0., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "frequency_y", .min = 0., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "damping_x", .min = 0., .max = 0.99, .whole = false, .decimals = 3},
                  {.name = "damping_y", .min = 0., .max = 0.99, .whole = false, .decimals = 3}},
         .lines = {"SET_INPUT_SHAPER SHAPER_TYPE={type} SHAPER_FREQ_X={frequency_x} SHAPER_FREQ_Y={frequency_y} "
                   "DAMPING_RATIO_X={damping_x} DAMPING_RATIO_Y={damping_y}"},
         .whole_command = true},
        {.action = "input_shaper_xy",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "frequency_x", .min = 1., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "frequency_y", .min = 1., .max = 1000., .whole = false, .decimals = 1},
                  {.name = "damping_x", .min = 0., .max = 1., .whole = false, .decimals = 3},
                  {.name = "damping_y", .min = 0., .max = 1., .whole = false, .decimals = 3}},
         .lines = {"M593 X F{frequency_x}", "M593 Y F{frequency_y}", "M593 X D{damping_x}", "M593 Y D{damping_y}"},
         .whole_command = true,
         .also = {"M501", "M502"}},

        // The cornering limits. Their commands set other limits too, so none of these rows is a whole command. The
        // swept argument says how the user enters a result in the firmware, and in which settings of the profile.
        {.action = "square_corner_velocity",
         .flavor = gcfKlipper,
         .args = {{.name = "speed",
                   .min = 0.,
                   .max = 1000.,
                   .whole = false,
                   .decimals = 1,
                   .stored = klipper_form,
                   .stored_as = "square_corner_velocity: {speed}",
                   .belongs_in = {"machine_klipper_square_corner_velocity"}}},
         .lines = {"SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY={speed}"},
         .limit = "square_corner_velocity",
         .note = firmware_maximum},
        {.action = "junction_deviation",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "distance",
                   .min = 0.01,
                   .max = 0.3,
                   .whole = false,
                   .decimals = 3,
                   .stored = marlin_form,
                   .stored_as = "M205 J{distance}",
                   .belongs_in = {"machine_max_junction_deviation"}}},
         .lines = {"M205 J{distance}"},
         .also = {"M501", "M502"},
         .limit = "junction_deviation",
         .note = firmware_maximum,
         .needs = built_with_junction_deviation},
        {.action = "junction_deviation",
         .flavor = gcfMarlinLegacy,
         .args = {{.name = "distance",
                   .min = 0.01,
                   .max = 0.3,
                   .whole = false,
                   .decimals = 3,
                   .stored = marlin_form,
                   .stored_as = "M205 J{distance}",
                   .belongs_in = {"machine_max_junction_deviation"}}},
         .lines = {"M205 J{distance}"},
         .also = {"M501", "M502"},
         .limit = "junction_deviation",
         .note = firmware_maximum,
         .needs = built_with_junction_deviation},
        {.action = "jerk",
         .flavor = gcfMarlinFirmware,
         .args = {{.name = "speed",
                   .min = 0.1,
                   .max = 1000.,
                   .whole = false,
                   .decimals = 1,
                   .stored = marlin_form,
                   .stored_as = "M205 X{speed} Y{speed}",
                   .belongs_in = {"machine_max_jerk_x", "machine_max_jerk_y"}}},
         .lines = {"M205 X{speed} Y{speed}"},
         .also = {"M501", "M502"},
         .limit = "jerk_xy",
         .note = firmware_maximum,
         .needs = built_with_classic_jerk},
        {.action = "jerk",
         .flavor = gcfMarlinLegacy,
         .args = {{.name = "speed",
                   .min = 0.1,
                   .max = 1000.,
                   .whole = false,
                   .decimals = 1,
                   .stored = marlin_form,
                   .stored_as = "M205 X{speed} Y{speed}",
                   .belongs_in = {"machine_max_jerk_x", "machine_max_jerk_y"}}},
         .lines = {"M205 X{speed} Y{speed}"},
         .also = {"M501", "M502"},
         .limit = "jerk_xy",
         .note = firmware_maximum,
         .needs = built_with_classic_jerk},
        // M566 sets the jerk in mm/min and raises the firmware's maximum with it, so no band is held at a maximum and
        // these two rows have no note. M205 also changes the jerk in force. M501 is not among the other commands,
        // since M500 does not save the jerk.
        {.action = "jerk",
         .flavor = gcfRepRapFirmware,
         .args = {{.name = "speed",
                   .min = 0.1,
                   .max = 1000.,
                   .whole = false,
                   .decimals = 1,
                   .per_unit = CAL_M566_PER_MM_S,
                   .stored = reprap_form,
                   .stored_as = "M566 X{speed} Y{speed}",
                   .belongs_in = {"machine_rrf_m566"}}},
         .lines = {"M566 X{speed} Y{speed}"},
         .also = {"M205"},
         .limit = "jerk_xy"},
        {.action = "jerk",
         .flavor = gcfRapid,
         .args = {{.name = "speed",
                   .min = 0.1,
                   .max = 1000.,
                   .whole = false,
                   .decimals = 1,
                   .per_unit = CAL_M566_PER_MM_S,
                   .stored = reprap_form,
                   .stored_as = "M566 X{speed} Y{speed}",
                   .belongs_in = {"machine_rrf_m566"}}},
         .lines = {"M566 X{speed} Y{speed}"},
         .also = {"M205"},
         .limit = "jerk_xy"},
    };
    return rows;
}

const CalibrationCommandRow *calibration_command_row(std::string_view action, GCodeFlavor flavor)
{
    for (const CalibrationCommandRow &row : calibration_command_rows())
        if (row.action == action && row.flavor == flavor)
            return &row;
    return nullptr;
}

bool calibration_action_in_table(std::string_view action)
{
    for (const CalibrationCommandRow &row : calibration_command_rows())
        if (row.action == action)
            return true;
    return false;
}

std::string calibration_command_text(const CalibrationCommandRow &row, const GCodeWriter &writer, int tool,
                                     const std::vector<CalibrationArgValue> &args, const std::vector<bool> &swept,
                                     CalibrationWrite write)
{
    // One value for each argument of the row, and one swept flag for each where flags are given
    if (args.empty() || args.size() != row.args.size() || (!swept.empty() && swept.size() != row.args.size()))
    {
        count_command_text_guard();
        return std::string();
    }
    switch (row.writer)
    {
    case CalibrationCommandWriter::Temperature:
        return writer.set_temperature(unsigned(std::lround(args[0].number)), false, tool);
    case CalibrationCommandWriter::PressureAdvance:
        return writer.set_pressure_advance(args[0].number, unsigned(tool));
    case CalibrationCommandWriter::Lines:
        break;
    }
    return lines_text(row, args, swept, write);
}

std::string calibration_stored_text(const CalibrationCommandArg &arg, double value)
{
    if (arg.stored_as == nullptr)
        return std::string();
    // The window asks for the text while it is drawn, so the guard is counted as a load-time counter
    const auto refuse = [&arg, value]
    {
        DBG_COUNT_LOAD("CAL_STORED_TEXT_GUARD");
        dbg_log(DBG_ALL, 0., "CALLOCK", "STORED_TEXT_GUARD arg=%s value=%s",
                calibration_token(arg.name == nullptr ? "" : arg.name).c_str(),
                calibration_number_token(value).c_str());
        return std::string();
    };
    if (!arg.options.empty() || arg.name == nullptr)
        return refuse();
    // The number the command carries for value, written without trailing zeros
    const std::optional<double> number = fixed_number(number_text(arg, value));
    if (!number.has_value())
        return refuse();
    const std::string number_token = calibration_number_token(*number);

    // Each place filled with the number, and the text outside the places copied as it is
    const std::string_view text(arg.stored_as);
    std::string out;
    size_t from = 0;
    while (true)
    {
        const size_t open = text.find('{', from);
        if (open == std::string_view::npos)
        {
            out.append(text.substr(from));
            return out;
        }
        const size_t close = text.find('}', open);
        if (close == std::string_view::npos || text.substr(open + 1, close - open - 1) != arg.name)
            return refuse();
        out.append(text.substr(from, open - from));
        out += number_token;
        from = close + 1;
    }
}

CalibrationCommandReading calibration_command_value(const CalibrationCommandRow &row, std::string_view line, int tool)
{
    return read_line(row, line, tool).reading;
}

// ---- the schedule -------------------------------------------------------------------------------------------------

CalibrationEmit calibration_schedule_step(CalibrationPlace place, CalibrationPlace held, bool has_base, bool noted)
{
    // Below the first band there is a value only when the sweep has a base
    if (place.band < 0 && !has_base)
        return CalibrationEmit::Nothing;
    if (place != held)
        return CalibrationEmit::Band;
    return noted ? CalibrationEmit::Reassert : CalibrationEmit::Nothing;
}

std::optional<CalibrationSchedule> CalibrationSchedule::make(CalibrationPtr calibration, GCodeFlavor flavor)
{
    if (calibration == nullptr)
        return std::nullopt;
    const CalibrationSweep sweep = calibration->resolved().sweep;
    if (sweep == CalibrationSweep::Cells)
    {
        // The recipe says whether the cells vary an action, so a calibration swept by cell that has no recipe is
        // counted by the guard
        if (calibration->recipe_ptr() == nullptr)
        {
            count_schedule_guard();
            return std::nullopt;
        }
        if (calibration->recipe().sweep.vary.kind != CalibrationVaryKind::Action)
            return std::nullopt;
    }
    else if (sweep != CalibrationSweep::Action)
        return std::nullopt;
    const CalibrationResolved &resolved = calibration->resolved();
    const CalibrationCommandRow *row = calibration_command_row(resolved.swept, flavor);
    // The calibration's arguments must be the row's, in the row's order, so that each command gets one value per
    // argument
    bool args_match = row != nullptr && resolved.action_args.size() == row->args.size();
    for (size_t i = 0; args_match && i < row->args.size(); ++i)
        args_match = resolved.action_args[i].name == row->args[i].name;
    // The same guards by cell, where the bands are the cells
    if (!calibration->causes().empty() || row == nullptr || resolved.bands.empty() || !args_match)
    {
        count_schedule_guard();
        return std::nullopt;
    }
    return CalibrationSchedule(std::move(calibration), *row);
}

CalibrationSchedule::CalibrationSchedule(CalibrationPtr calibration, const CalibrationCommandRow &row)
    : m_calibration(std::move(calibration)), m_row(&row)
{
}

std::string CalibrationSchedule::at_layer(std::optional<double> slice_z, double print_z, const GCodeWriter &writer,
                                          const PrintConfig &config)
{
    // By cell, the commands come before the paths: keep the layer's height for their ;CAL set lines, and forget the
    // last value written so that each layer's first path writes its command again
    if (m_calibration->resolved().sweep == CalibrationSweep::Cells)
    {
        m_print_z = print_z;
        m_written.reset();
        return std::string();
    }
    if (!slice_z.has_value())
    {
        DBG_COUNT("CAL_SCHEDULE_NO_OBJECT_LAYER");
        return std::string();
    }
    const CalibrationResolved &resolved = m_calibration->resolved();
    // The pressure advance swept by height prints its first layer at the filament's own value, which the engine writes
    // when it selects the tool. The first object layer opens the schedule though nothing is written there, so the
    // custom G-codes lose their commands from that layer on.
    if (m_row->action == PRESSURE_ADVANCE)
        m_open = true;
    const int band = calibration_band_of(resolved, *slice_z);
    // A layer is in a mark only where the row's ridge prints the configuration's value. A row whose ridge prints its
    // band's value writes its band once, on the ridge's first layer.
    const bool ridge_configured = m_row->ridge == CalibrationRidgeValue::Configured;
    const CalibrationPlace place{band,
                                 ridge_configured && band >= 0 && calibration_mark_of(resolved, *slice_z) == band};
    // A line a custom G-code kept counts as the writer's note, so the place written last is written again
    const CalibrationEmit emit = calibration_schedule_step(place, m_held, resolved.base.has_value(),
                                                           state_noted(*m_row, writer) || m_kept_line);

    std::string text;
    bool answered = false; // a command was written on this layer
    if (emit != CalibrationEmit::Nothing)
    {
        const int tool = resolved.extruder;
        // A mark prints at the configuration's own value, a band at its value, and a layer under the bands at the base
        const std::optional<double> value = place.mark  ? calibration_configured_value(*m_row, config, tool)
                                            : band >= 0 ? std::optional<double>(resolved.bands[size_t(band)].value)
                                                        : resolved.base;
        const char *why = emit == CalibrationEmit::Reassert ? "reassert"
                          : place.mark                      ? "mark"
                          : band >= 0                       ? "band"
                                                            : "base";
        const std::string z_token = calibration_number_token(print_z);
        if (!value.has_value())
        {
            // A mark where the configuration has no value: the check before slicing refuses such a test, and the check
            // of the G-code refuses the mark for its missing line
            DBG_COUNT("CAL_MARK_VALUE_UNKNOWN");
            dbg_log(DBG_PERIMETERS, 0., "CALSCHED", "band=%d action=%s value=none tool=%d z=%s why=mark_unknown",
                    band + 1, m_row->action, tool, z_token.c_str());
        }
        else
        {
            // A mark's value= is the number its command carries
            const std::string value_token = place.mark ? configured_token(*m_row, *value)
                                                       : calibration_number_token(*value);
            const std::string command = scheduled_command(*m_row, writer, resolved, *value, m_whole_written);
            answered = !command.empty();
            text = ";CAL set band=" + std::to_string(band + 1) + " action=" + m_row->action + " value=" + value_token +
                   " tool=" + std::to_string(tool) + " z=" + z_token + " why=" + why + "\n" + command;
            if (emit == CalibrationEmit::Reassert)
                count_reasserted();
            else if (place.mark)
                DBG_COUNT("CAL_MARK_EMITTED");
            else
                DBG_COUNT("CAL_BAND_EMITTED");
            dbg_log(DBG_PERIMETERS, 0., "CALSCHED", "band=%d action=%s value=%s tool=%d z=%s why=%s", band + 1,
                    m_row->action, value_token.c_str(), tool, z_token.c_str(), why);
        }
        // A mark with no value is still the place written last, so its next layer tries again only after a note
        m_held = place;
        m_open = true;
    }
    // The schedule's own command sets the writer's note as an engine command does, so the note is cleared and only a
    // later engine command sets it again. A kept line's note is cleared with it.
    clear_state_note(*m_row, writer);
    clear_kept_line(m_kept_line, answered);
    return text;
}

std::string CalibrationSchedule::at_path(int cell, bool first_layer, const GCodeWriter &writer)
{
    const CalibrationResolved &resolved = m_calibration->resolved();
    if (resolved.sweep != CalibrationSweep::Cells)
        return std::string();
    if (cell < -1 || (cell >= 0 && size_t(cell) >= resolved.bands.size()))
    {
        count_schedule_guard();
        return std::string();
    }
    // The print's first path opens the schedule, so that the custom G-codes lose their commands from that path on
    m_open = true;

    // Guard: every path of the first layer is outside the cells, and every path above it has a cell
    if (first_layer != (cell < 0))
    {
        count_schedule_guard();
        dbg_log(DBG_PERIMETERS, 0., "CALSCHED", "cell=%d action=%s value=none tool=%d z=%s why=%s", cell + 1,
                m_row->action, resolved.extruder, calibration_number_token(m_print_z).c_str(),
                first_layer ? "cell_on_first_layer" : "outside_cells");
        return std::string();
    }
    // The first layer prints at the filament's own value, which the engine writes when it selects the tool. Its
    // commands there need no answer, so the note is cleared, a kept line's with it.
    if (first_layer)
    {
        clear_state_note(*m_row, writer);
        clear_kept_line(m_kept_line, false);
        return std::string();
    }

    const double wanted = resolved.bands[size_t(cell)].value;
    const bool differs = !m_written.has_value() || *m_written != wanted;
    // A line a custom G-code kept counts as the writer's note
    const bool noted = state_noted(*m_row, writer) || m_kept_line;

    std::string text;
    bool answered = false; // a command was written before this path
    if (differs || noted)
    {
        const char *why = differs ? "cell" : "reassert";
        const int tool = resolved.extruder;
        const std::string value_token = calibration_number_token(wanted);
        const std::string z_token = calibration_number_token(m_print_z);
        const std::string command = scheduled_command(*m_row, writer, resolved, wanted, m_whole_written);
        answered = !command.empty();
        text = ";CAL set cell=" + std::to_string(cell + 1) + " action=" + m_row->action + " value=" + value_token +
               " tool=" + std::to_string(tool) + " z=" + z_token + " why=" + why + "\n" + command;
        m_written = wanted;
        m_held = {cell, false};
        if (differs)
            DBG_COUNT("CAL_CELL_EMITTED");
        else
            count_reasserted();
        dbg_log(DBG_PERIMETERS, 0., "CALSCHED", "cell=%d action=%s value=%s tool=%d z=%s why=%s", cell + 1,
                m_row->action, value_token.c_str(), tool, z_token.c_str(), why);
    }
    // The schedule's own command sets the writer's note as an engine command does, so the note is cleared and only a
    // later engine command sets it again. A kept line's note is cleared with it.
    clear_state_note(*m_row, writer);
    clear_kept_line(m_kept_line, answered);
    return text;
}

std::string CalibrationSchedule::end()
{
    // The custom G-codes written from here on, the end G-code among them, keep their commands. A line kept before the
    // end is not answered, since no command is written here.
    m_open = false;
    clear_kept_line(m_kept_line, false);
    const int tool = m_calibration->resolved().extruder;
    // The band or cell written last, numbered as the ;CAL set lines number it; "none" before the first write. The end
    // has no layer and writes no value, so its z and its value are none.
    const char *held = m_calibration->resolved().sweep == CalibrationSweep::Cells ? "cell" : "band";
    const std::string band_token = m_held.band == -2 ? std::string("none") : std::to_string(m_held.band + 1);
    DBG_COUNT("CAL_END_EMITTED");
    dbg_log(DBG_PERIMETERS, 0., "CALSCHED", "%s=%s action=%s value=none tool=%d z=none why=end", held,
            band_token.c_str(), m_row->action, tool);
    return ";CAL end action=" + std::string(m_row->action) + " tool=" + std::to_string(tool) + "\n";
}

std::string CalibrationSchedule::without_commands(std::string text, std::string_view source)
{
    if (!m_open)
        return text;
    const int tool = m_calibration->resolved().extruder;
    // The source as a token, so that the ;CAL omitted line and the debug line contain nothing but their fields
    const std::string source_token = calibration_token(source);
    const std::string omitted = ";CAL omitted action=" + std::string(m_row->action) + " tool=" + std::to_string(tool) +
                                " source=" + source_token;

    std::string out;
    bool replaced = false; // true once out contains the text up to the line being read
    size_t from = 0;
    while (from < text.size())
    {
        const size_t newline = text.find('\n', from);
        const size_t next = newline == std::string::npos ? text.size() : newline + 1;
        // The line ending, including a carriage return, is kept unchanged
        size_t end = newline == std::string::npos ? text.size() : newline;
        if (end > from && text[end - 1] == '\r')
            --end;
        const LineReading reading = read_line(*m_row, std::string_view(text).substr(from, end - from), tool);
        if (reading.alone)
        {
            if (!replaced)
            {
                out.assign(text, 0, from);
                replaced = true;
            }
            out += omitted;
            out.append(text, end, next - end);
            const bool told = reading.reading.read == CalibrationCommandRead::Value;
            DBG_COUNT("CAL_CUSTOM_COMMAND_OMITTED");
            dbg_log(DBG_PERIMETERS, 0., "CALSTRIP", "action=%s tool=%d source=%s read=%s value=%s", m_row->action, tool,
                    source_token.c_str(), told ? "value" : "untold",
                    told ? calibration_number_token(reading.reading.value).c_str() : "none");
        }
        else
        {
            // On a row written from lines, a kept line that may change the state is noted, and the schedule's next
            // write answers it with the whole command, since the line may have changed any argument of the row
            if (m_row->writer == CalibrationCommandWriter::Lines &&
                reading.reading.read != CalibrationCommandRead::Nothing)
            {
                m_kept_line = true;
                m_whole_written = false;
                DBG_COUNT("CAL_CUSTOM_COMMAND_KEPT");
                dbg_log(DBG_PERIMETERS, 0., "CALKEPT", "action=%s tool=%d source=%s", m_row->action, tool,
                        source_token.c_str());
            }
            if (replaced)
                out.append(text, from, next - from);
        }
        from = next;
    }
    return replaced ? out : text;
}

} // namespace Luminary
