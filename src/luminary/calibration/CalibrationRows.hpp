///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"
#include "CalibrationPlate.hpp"
#include "CalibrationRuns.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

// ---- the rows of the calibration window (CalibrationRows.cpp) ---------------------------------

enum class CalibrationRowKind
{
    Title,
    Warning,
    Notice,
    Choice,
    Number,
    Switch,
    Derived,
    Requirement,
    Generated,
    Text,
    Run,
    More,
    Heading
};

// The headings of the window that fold, in the order they appear. None is for a row above the first heading, and for
// the credit under the last.
enum class CalibrationSection
{
    None,
    BeforeYouSlice,
    SetByThisTest,
    ReadThePrint,
    Runs
};

// A setting a line refers to, and so where a click on its name lands.
struct CalibrationRowLink
{
    std::string key;                                     // a key of one preset
    CalibrationPreset preset = CalibrationPreset::Print; // whose tab shows it
    int extruder = -1;                                   // a filament or one-extruder printer key: the test's tool
    bool operator==(const CalibrationRowLink &) const = default;
};

// One piece of a row's line: plain text, or the name of a setting that is a link.
struct CalibrationRowPart
{
    std::string text;
    int link = -1; // an index into the row's links; -1: plain text
    bool operator==(const CalibrationRowPart &) const = default;
};

enum class CalibrationFieldStatus
{
    Default, // not edited: it follows the presets
    Edited,  // the user's value: it shows the arrow that puts the default back
    Refused  // the committed value is not a number or is out of bounds: the row's problem says why
};

struct CalibrationRowOption
{
    std::string id;    // what a pick commits
    std::string label; // what the list shows
    bool operator==(const CalibrationRowOption &) const = default;
};

// One row. The kind says which fields are read; every other field keeps the default it has here.
struct CalibrationRow
{
    CalibrationRowKind kind = CalibrationRowKind::Text;
    CalibrationSection section = CalibrationSection::None; // the heading it appears under; for a Heading, its own
    std::string id;                        // what the row is, never its position; no two rows of a list share one
    std::vector<CalibrationRowPart> parts; // the row's line, in order; a Number and a Choice: their label
    std::vector<CalibrationRowLink> links;

    // A Title row's summary and its line of version and author
    std::string summary, version_line;

    // Number and Choice
    std::string value;   // a Number: the committed text of the field; a Choice: the id of the option chosen;
                         // a Switch: "1" or "0"
    std::string unit;    // empty: none
    std::string hint;    // the line under the field; empty: none
    std::string tooltip; // empty: none
    std::string problem; // why the value is refused, on a line under the field; empty: none
    CalibrationFieldStatus status = CalibrationFieldStatus::Default;
    bool whole = false;                        // a Number that takes whole numbers only
    std::optional<double> step;                // a Number: what a step button adds or takes; none: no buttons
    std::optional<double> lowest, highest;     // a Number: where a step stops; none: no stop
    std::vector<CalibrationRowOption> options; // a Choice

    // Requirement
    bool unmet = false; // the active presets do not meet it, and the test cannot slice

    // Run
    uint64_t run = 0;         // the run's number
    std::string time_utc;     // as the record has it; the renderer writes it in the user's own format
    bool beyond_more = false; // a run after the More row, drawn once More has been clicked
    // A Run row of a test read by count: the label of the run's field, whose value, unit, whole, hint and problem are
    // those members of the row, as on a Number row. Empty on every other row, which has no field.
    std::string measure_label;

    // For the Runs heading, the number of runs under it; for More, the number of runs it hides until it is clicked
    size_t count = 0;

    bool operator==(const CalibrationRow &) const = default;
};

// What the builder is given beside the test and the presets.
struct CalibrationRowsContext
{
    std::vector<CalibrationNoticeLine> notice; // why the test cannot slice, as of the last update
    std::vector<CalibrationRun> runs;          // the test's list, as it is read
    std::string printer, filament;             // the active printer preset, and the filament preset at the test's tool
    // That filament preset as the sidebar's filament box names it: its alias where it has one, else its name, and
    // never with the mark of a changed preset. Empty where the printer does not have the test's tool.
    std::string filament_shown;
    std::string language;                         // as the catalog folders spell it
    std::vector<CalibrationLeftOut> not_restored; // what the last Restore left out; empty: nothing to say
    uint64_t restored_run = 0;                    // the run that Restore was of
    std::optional<CalibrationCommitted> held;     // a commit the plate has not taken yet
    std::optional<CalibrationCause> realised;     // what the check of the last export's G-code warned of; empty when
                                                  // there is nothing to say
    // what was entered into each run's field while this test is open, by the run's number
    std::vector<std::pair<uint64_t, std::string>> measured;
    // true where the first bed's print holds no object, as calibration_error_lines takes it
    bool first_bed_empty = false;
};

// The rows of the window, in their fixed order: the title; the line of the flows and the warnings of a speed sweep, the
// warnings of a drawn test's fast speed, and those of a tower that works out its own size; the warning of the last
// export's check, when there is one; the notices, less each line that only follows from another line's cause, which
// calibration_error_lines leaves out as well; the Extruder row on a printer with more than one and on any printer
// that does not have the committed tool; the Extruder type's row and the note on the acceleration, where each is
// listed; the other fields; the line of the test's values, labelled by how its bands, lines, groups or objects are laid
// out; then the headings, each with its rows, where Before you slice is left out when no row would be under it; then
// the credit. Every row is listed, whatever is folded: the renderer leaves out the rows under a folded heading. presets
// is the active presets as they are.
// A test swept by copy is known by resolved.sweep alone: its line of values, its swept setting under Set by this test
// and the place its number goes speak of objects, also while a cause stops it before it builds them.
// A nozzle temperature sweep and a test that sweeps the pressure advance, by cell or by height, each have a Requirement
// row first under Before you slice, listed only where calibration_requirements_asked is true. The pressure advance
// test's row, the hint under its first field and the place under Read the print where its value goes all use the pair
// that calibration_pressure_advance_pair returns at the test's extruder, and the row is a Warning row while the switch
// is enabled and the number the printer is sent is 0. A drawn test lists the settings it does not use in one row of Set
// by this test. A pattern the rows have no words for shows its values with no label and no place to enter them, and
// raises the counter CAL_ROW_PATTERN_UNKNOWN. The place a pressure advance test's value goes, and the place of a
// filament setting read off a test's objects, names the filament profile by filament_shown, or by filament where that
// is empty, which raises the counter CAL_ROW_FILAMENT_NAME_MISSING; with neither name that row is left out and the
// counter rises as well.
// A test whose variants the printer's Extruder type chooses has a row that says which type is set at the test's
// extruder and links that setting, while no variant is committed and the printer has that extruder. Where the engine
// set Default acceleration for the test, a note says that the printer keeps the test's acceleration, except on a
// Marlin printer whose machine limits are written to the G-code, where the next print sets it again.
// A test that sets a retraction by band lists under Before you slice what it holds and where each held value comes
// from (firmware retraction set aside for the print, a firmware value read or not, a filament override that differs),
// the length test's first band where it does not lift, and the speed test's warnings and the note on the firmware's
// maximum; the speed test's own first instruction opens the list. Under Read the print it says where the result goes,
// and, under firmware retraction, the value in the firmware's terms.
// A test whose recipe has marks opens Read the print with the sentence about the ridges. Each Run row of a test read by
// count has a field labelled Band, which shows the text entered for that run in context.measured. A number with a
// fraction is rounded as a whole number field rounds it. The field's hint says what the run printed in that band, and
// its problem says why a text that is not a number, or a number under 1 or above the run's own number of bands, is
// refused. A sweep with no sentence for that hint shows none and raises the counter CAL_READ_OUT_TEXT_MISSING.
// For an extruder the printer does not have, the rows read nothing at it and link nothing to it: a field bound to a
// setting read by extruder has no hint, there is no place to enter a value read by extruder, and the name of any
// other setting read by extruder stays in its row as plain text.
// A line of the notice whose cause is one parameter's value (value_not_a_number, and value_out_of_bounds of the kind
// param) becomes that parameter's problem instead of a Notice row; where a Requirement row is listed, the line of its
// cause becomes that row's state instead of a Notice row; every other line, and such a line of a parameter with no
// field, is a Notice row, in the order given. A Number or Switch row whose parameter is edited in the held commit shows
// the held value and Edited. No row has a test's id in its text except the Title row of a test with no title, and the
// function reads no file and no clock.
std::vector<CalibrationRow> calibration_rows(const Calibration &calibration, const DynamicPrintConfig &presets,
                                             const CalibrationRowsContext &context);

// A setting's name as a line of the window writes it: its full label, else its label. Where another row of
// the row specification carries the same label, the row's group in front of it and " > " between. Default acceleration
// gets its group as well, because its label, Default, does not say what it sets. The key itself for a key with no
// definition, or one with no label, which raises the counter CAL_ROW_NAME_MISSING.
std::string calibration_setting_name(const std::string &key);

// A pressure advance setting's name in a sentence: a switch is named by the value it turns on, any other key as above
std::string pressure_advance_setting_name(const std::string &key);

// The id of the test as it was opened: the test's id, a point, "obj" and the number of the file's object in its test's
// submenu, as "preflight.pressure_advance_tower.obj2" reads. A test's Object 1 is obj1, whether the test has a submenu
// or not. A run's list, a run's record, the ;CAL test= line of the G-code and the names of the test's objects call the
// test by this id.
std::string calibration_offering_id(const CalibrationRecipe &recipe);

// The recipe's object number where a row of supported has the recipe's id and that number, and 0 otherwise: for a test
// that is not in supported and for a number no row of the test has.
int calibration_object_number(const CalibrationSupported &supported, const CalibrationRecipe &recipe);

// The test's title as the window, the menu, the title bar and the crash notice show it: the recipe's title
// in the language, and where that is empty the recipe's id. Where calibration_object_number gives 2 or more, that title
// is followed by the object's number, as "Pressure advance tower (Object 2)" reads in English: the application's
// sentence in the language, with the title and the number put in. The two argument form reads the release's table.
std::string calibration_display_title(const CalibrationRecipe &recipe, const std::string &language,
                                      const CalibrationSupported &supported = calibration_supported_tests());

// ---- the test's error notifications (CalibrationRows.cpp) -------------------------------------

// One error notification at the bottom of the 3D view, for a line that keeps the test from slicing
struct CalibrationErrorLine
{
    std::string text;                       // the notice line's own sentence
    std::string link_text;                  // the words of the link after the sentence; empty where there is no link
    std::optional<CalibrationRowLink> link; // the setting a click on the link opens; none where there is no link
    bool operator==(const CalibrationErrorLine &) const = default;
};

// The error notifications of a test, one for each issue of the notice, in the notice's order, and only the first
// three. Every line of the notice is an issue except one that only says what follows from another line's cause: the
// line of objects_missing where another line is body_does_not_fit_bed or body_taller_than_printer, and a line with no
// cause, which is the print's own sentence, where first_bed_empty is true and another line has a cause.
// first_bed_empty is true where the first bed's print holds no object. A line with no text, or with the same text as
// an earlier line, is left out and raises the counter CAL_ERROR_LINE_SKIPPED, and the two rules above are decided
// against the lines that are kept. A notice that has a line and gives no notification raises CAL_ERROR_NO_ENTRY, and
// one with more than three issues raises CAL_ERROR_CAPPED. A line has a link only where it is the state of the
// Requirement row the window lists: that row's link, with the words "Click here to set". No row is built.
std::vector<CalibrationErrorLine> calibration_error_lines(const Calibration &calibration,
                                                          const DynamicPrintConfig &presets,
                                                          const std::vector<CalibrationNoticeLine> &notice,
                                                          bool first_bed_empty);

} // namespace Luminary
