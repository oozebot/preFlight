///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

class GCodeWriter;

// ---- the command table ------------------------------------------------------------------------

enum class CalibrationArgKind
{
    Number,
    Choice
};

// An argument of an action, the same on every firmware
struct CalibrationActionArgDef
{
    const char *name; // as a recipe writes it
    CalibrationArgKind kind;
    const char *printed; // msgid: what a run printed in a band where this argument is swept; null where no test read
                         // by count sweeps it
};

// An action a recipe may sweep or hold, declared once for every firmware
struct CalibrationActionDef
{
    const char *name;
    std::vector<CalibrationActionArgDef> args; // every argument a recipe gives, in the order of its list
    bool coded = false; // a file may sweep or hold the action; false until the test that sweeps it ships
};

// Every action a recipe may name, each once, in the order the reader lists them
const std::vector<CalibrationActionDef> &calibration_actions();

// One option of a choice argument on one firmware
struct CalibrationCommandOption
{
    const char *token;                // as a recipe's parameter gives it
    const char *text;                 // as the firmware's command takes it
    std::vector<const char *> capped; // the arguments this option keeps at or under cap; empty for none
    double cap = 0.;
};

// One argument of an action on one flavour, with the bounds that firmware's command takes. min, max, whole and decimals
// are the argument's, in the unit a recipe gives it, on every firmware.
struct CalibrationCommandArg
{
    const char *name; // as a recipe writes it
    double min, max;  // both included
    bool whole;       // the command takes a whole number: a value is tested, then rounded
    // How many decimals the argument's value is written with; where per_unit is not 1 the command carries that value
    // times per_unit. A swept value that is not a whole multiple of the last decimal's step is refused. Not read when
    // whole is set.
    int decimals = 0;
    // How many of the command's units make one of the argument's: 60 where the command takes mm/min and the value is
    // mm/s. The command then carries the value times this as a whole number, so this times the last decimal's step
    // must be whole. 1 where the command takes the argument's own unit and carries the value with its decimals.
    double per_unit = 1.;
    std::vector<CalibrationCommandOption> options; // a choice's, in the order the window lists them; empty for a number
    // msgid: the sentence a run's hint ends with. It tells the user how to enter a result for this argument in the
    // firmware. Its %1% is the sentence before it, and its %2% is stored_as with its places filled. Null where no
    // test's result goes to the firmware.
    const char *stored = nullptr;
    // What the user enters in the firmware, as a template of the kind a row's lines are: a command such as
    // M205 X{speed} Y{speed}, or a line of the firmware's configuration. Every place names this argument. Null where
    // stored is null, and only there.
    const char *stored_as = nullptr;
    // The settings of the printer's profile that a result for this argument is entered in, by key, in the order the
    // window names them. Empty where no test's result goes to the printer's profile.
    std::vector<const char *> belongs_in;
};

// How a row's command is written: by the writer's own emitter of the state, or from the row's lines
enum class CalibrationCommandWriter
{
    Temperature,
    PressureAdvance,
    Lines
};

// What a ridge prints with: the configuration's own value, or its band's
enum class CalibrationRidgeValue
{
    Configured,
    Band
};

// One row: an action on one firmware flavour. A flavour with no row has no command for the action. A line of a Lines
// row is a template: the command's word, then words of a key and a place, such as M593 P"{type}" F{frequency}; a key
// with no place is a flag.
struct CalibrationCommandRow
{
    const char *action;
    GCodeFlavor flavor;
    std::vector<CalibrationCommandArg> args; // the arguments this firmware's command takes, in the action's order
    CalibrationCommandWriter writer = CalibrationCommandWriter::Lines;
    std::vector<const char *> lines; // Lines: one template for each line the command is written as
    bool whole_command = false;      // Lines: every word of the command sets this state and nothing else
    std::vector<const char *> also;  // Lines: other commands that change this state; a line that begins with one reads
                                     // as Untold, not alone
    CalibrationRidgeValue ridge = CalibrationRidgeValue::Band;
    const char *limit = "";      // the name of the profile's limit the swept argument is counted against; empty for
                                 // none. Never written to the printer
    const char *note = nullptr;  // msgid: a note for the window of a test that sweeps the action on this firmware; null
                                 // for none
    const char *needs = nullptr; // msgid: what the firmware must have for the command to act; null for nothing
};

const std::vector<CalibrationCommandRow> &calibration_command_rows();
// The row of the action on the flavour, or null.
const CalibrationCommandRow *calibration_command_row(std::string_view action, GCodeFlavor flavor);
// True when the table has a row for the action on any flavour.
bool calibration_action_in_table(std::string_view action);

// A value of one argument: a number, or a choice's token
struct CalibrationArgValue
{
    double number = 0.;
    std::string token; // a choice's token; empty for a number
};

// Whole: every line of the command. Swept: only the lines that carry a swept argument.
enum class CalibrationWrite
{
    Whole,
    Swept
};

// The command that sets the row's state on tool, every line ended by a line break. A row written by the writer's own
// emitter is written as that emitter writes it, from the first argument's number, and swept and write are not read.
// A Lines row writes its lines with no comment: each place filled with its argument, a number with exactly the
// argument's decimals and a choice as its option's text; with Swept a line none of whose places swept marks is left
// out. Where an argument's per_unit is not 1, its place carries the value as its decimals write it, times per_unit, as
// a whole number. args must have one value per argument of the row, in the row's order, and swept, when given, one flag
// per argument; otherwise, or for a choice's token the row has no option of, or for an argument whose per_unit is not
// above 0, or whose value times per_unit is not whole where per_unit is not 1, the result is empty and
// CAL_COMMAND_TEXT_GUARD rises.
std::string calibration_command_text(const CalibrationCommandRow &row, const GCodeWriter &writer, int tool,
                                     const std::vector<CalibrationArgValue> &args, const std::vector<bool> &swept = {},
                                     CalibrationWrite write = CalibrationWrite::Whole);

// What the user enters in the firmware for a result of value: arg's stored_as with each place filled by the number
// the command carries for value, written without trailing zeros. 8 mm/s gives M205 X8 Y8, or M566 X480 Y480 where the
// command takes mm/min. Empty for an argument with no stored_as. Also empty, and CAL_STORED_TEXT_GUARD rises, where a
// place names anything but arg, where arg is a choice, or where the command has no number for value.
std::string calibration_stored_text(const CalibrationCommandArg &arg, double value);

// What a line of G-code does to the row's state on tool, as the row's firmware reads the line.
enum class CalibrationCommandRead
{
    Nothing, // no command for the state on this tool
    Value,   // sets it to value
    Untold   // a command for it whose value cannot be read from the line
};

struct CalibrationCommandReading
{
    CalibrationCommandRead read = CalibrationCommandRead::Nothing;
    // Value alone: the number of the first argument of the row the line sets that is a number, in the argument's unit
    double value = 0.;
    // Value alone: each argument the line sets, by its place in the row, with its value as a cause carries it: a
    // number as calibration_number_token writes it, a choice as its token
    std::vector<std::pair<int, std::string>> args;
    bool operator==(const CalibrationCommandReading &) const = default;
};

// How the row's firmware reads a line for the row's state: a command whose tool word refers to tool, or one with
// no tool word. A Lines row is read by one rule, the same for every row: its command with one of its lines' keys
// exactly, each once and each with a value the row can take, is a Value; its command with other words that include a
// key of the row, or another command that changes the state, is Untold. A number it reads is in the argument's unit:
// the word's number divided by the argument's per_unit. It is the only reader of such a line: the check of the finished
// G-code calls it for every line and tokenizes none itself.
CalibrationCommandReading calibration_command_value(const CalibrationCommandRow &row, std::string_view line, int tool);

// The configuration's own value of the row's state for tool, the one the print would run at without the test: the
// filament's Nozzle temperature for the layers above the first, or its pressure advance where Enable pressure advance
// is on. None where the configuration has no value there, and none for a Lines row. A ridge prints at it, and the check
// of the G-code reads a ridge's layers against it.
std::optional<double> calibration_configured_value(const CalibrationCommandRow &row, const PrintConfig &config,
                                                   int tool);

// ---- the schedule of an action swept by height or by cell -------------------------------------

enum class CalibrationEmit
{
    Nothing,
    Band,
    Reassert
};

// Where a layer of an action swept by height is: the band it is in, counted from 0 and -1 below the first band, and
// whether the layer is in that band's mark. On a test with no marks no layer is in a mark.
struct CalibrationPlace
{
    int band = -1;
    bool mark = false;
    bool operator==(const CalibrationPlace &) const = default;
};

// What the hook does on a layer. place is where the layer is. held is the place whose value the
// schedule wrote last, with band -2 before its first write. has_base says whether the sweep has a
// value below the bands. noted says whether the writer wrote a command for the swept state since the
// schedule last wrote. Returns Band when the place has a value and differs from held, so a layer
// whose band is the same as held's but which is in the mark while held is not, or the other way
// round, writes again. Returns Reassert when the place has a value, equals held and noted is true,
// and Nothing otherwise.
CalibrationEmit calibration_schedule_step(CalibrationPlace place, CalibrationPlace held, bool has_base, bool noted);

class CalibrationSchedule
{
public:
    // The schedule of a calibration that sweeps an action by height or by cell, on this flavour; none
    // for any other calibration. It also returns none and raises CAL_SCHEDULE_GUARD for a calibration
    // swept by cell that has no recipe, and for an action sweep that validation refuses before slicing:
    // one with no row for the action on this flavour, no bands, a cause on the calibration, or arguments
    // that do not match the row's one for one, in order.
    static std::optional<CalibrationSchedule> make(CalibrationPtr calibration, GCodeFlavor flavor);

    // What is written on a layer before its first extrusion: nothing, or the ;CAL set line and the
    // command. slice_z is that of the layer's first object layer, and the writer's note is cleared.
    // On a row written from lines, a line a custom G-code kept (without_commands) counts as the writer's
    // note: the layer writes the value of the place written last again, the whole command, with
    // why=reassert. It is cleared with the writer's note and by end, and kept where nothing is written
    // for want of an object layer.
    // When there is no slice_z, because the layer has no object layer, nothing is written, the band
    // written last and the note are kept, and the counter CAL_SCHEDULE_NO_OBJECT_LAYER rises. For a
    // calibration swept by cell nothing is written at the layer change: print_z is kept for at_path,
    // the value written on the previous layer is forgotten, and the note is neither read nor cleared.
    // For the pressure advance swept by height, the first call that has a slice_z opens the schedule
    // though it writes nothing, so that without_commands leaves out the commands of the custom G-codes
    // from then on. On a test with marks, a layer above the first is either in its band's mark or
    // above it, and the ;CAL set line and the command are written at every change from one to the
    // other. On a mark's first layer, where the row's ridge is the configuration's value, the value is
    // the configuration's own for the tool, with why=mark and value= the number the writer's command
    // carries; CAL_MARK_EMITTED rises. On the band's first layer above its mark the
    // value is the band's, with why=band. A row whose ridge is its band's value writes its band's value
    // on the ridge's first layer and counts no mark. A reassert writes the value of the place written
    // last. Where the configuration has no value at a mark, nothing is written there and
    // CAL_MARK_VALUE_UNKNOWN rises.
    std::string at_layer(std::optional<double> slice_z, double print_z, const GCodeWriter &writer,
                         const PrintConfig &config);

    // What is written before a drawn path of a test swept by cell, after the travel to it: nothing, or
    // the ;CAL set line and the command. cell is the path's cell, or -1 for a path outside the cells.
    // first_layer is true on the print's first layer, which prints at the filament's own value, so
    // nothing is written there. Above it, the two lines are written when the cell's value differs from
    // the one the schedule wrote last on this layer, or when the writer's note of the swept state is
    // set or, on a row written from lines, a custom G-code kept a line since the schedule's last write;
    // the note is cleared either way. The first path of the print opens the schedule, so that
    // without_commands leaves out the commands of the custom G-codes from then on. Nothing for any
    // other test. Nothing, with the counter CAL_SCHEDULE_GUARD, for a cell number that is neither -1
    // nor one of the cells, for a path with a cell on the first layer, and for a path outside the
    // cells above it.
    std::string at_path(int cell, bool first_layer, const GCodeWriter &writer);

    // What is written before the end G-code: the ;CAL end line alone. No command is written, so the printer keeps the
    // value written last. The schedule is closed: without_commands returns every later text unchanged.
    std::string end();

    // A custom G-code's text, its placeholders put in, as it is written while the bands or the cells print.
    // Before the schedule's first write and after end: the text unchanged. Between them, each line that
    // calibration_command_value reads for the test's tool as a Value, or as Untold by the line's first word, is
    // replaced by the comment line of a command left out, its line ending kept; every other line stays byte for
    // byte. On a row written from lines, a line it keeps whose reading is not Nothing raises CAL_CUSTOM_COMMAND_KEPT
    // and is noted, so the schedule's next write answers it. A text before the first write or after end notes nothing.
    // Raises CAL_CUSTOM_COMMAND_OMITTED once per line replaced. source is the generator's name of the text.
    std::string without_commands(std::string text, std::string_view source);

private:
    CalibrationSchedule(CalibrationPtr calibration, const CalibrationCommandRow &row);

    CalibrationPtr m_calibration;
    const CalibrationCommandRow *m_row = nullptr;
    CalibrationPlace m_held{-2, false}; // the place written last; by cell, its band is the cell
    bool m_open = false;
    bool m_whole_written = false;    // a command was written: every later one of a Lines row is Swept
    bool m_kept_line = false;        // a custom G-code kept a line that may change the state, and the schedule has
                                     // not written since
    std::optional<double> m_written; // by cell: the last value written on this layer; empty until the layer's
                                     // first write
    double m_print_z = 0.;           // by cell: the layer's print height, for at_path's lines
};

} // namespace Luminary
