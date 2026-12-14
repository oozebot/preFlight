///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

// ---- the record of a run (CalibrationRuns.cpp) ------------------------------------------------

struct CalibrationRunBand
{
    double value = 0.;              // the swept value
    std::string shown;              // the number the print shows for it
    std::optional<double> start_mm; // the print height at which the band starts; none: no layer falls in it
    bool operator==(const CalibrationRunBand &) const = default;
};

// One finished slice of a test that was exported or sent.
struct CalibrationRun
{
    std::string test_id;                       // the test as it was opened, by the id calibration_offering_id gives
    std::string test_version;                  // the version of the file that was opened
    uint64_t number = 0;                       // per list, from 1, never reused
    std::string time_utc;                      // "2026-11-23T16:40:05Z"
    std::string file_name;                     // the name the G-code was written or sent under, with no folder
    std::string printer, filament, print;      // the preset names; the filament is the one at the test's tool
    std::string swept;                         // resolved.swept
    CalibrationCommitted committed;            // as the print's calibration has them
    std::vector<CalibrationParamValue> params; // every parameter, its value in force
    std::vector<CalibrationRunBand> bands;     // or copies: one per value
    double layer_height = 0.;
    double first_layer_height = 0.;
    bool operator==(const CalibrationRun &) const = default;
};

// The record of the print's finished slice: the test's id as calibration_offering_id gives it, the version of the file
// that was opened, the committed values, every parameter's value in force and the bands are those of the calibration
// the print carries, and each band's start is computed from the print's own layers with calibration_band_starts.
// Returns nothing when the print carries no calibration or has none of the calibration's objects.
std::optional<CalibrationRun> calibration_run_record(const Print &print, uint64_t number, const std::string &time_utc,
                                                     const std::string &file_name, const std::string &printer,
                                                     const std::string &filament, const std::string &print_preset);

// One run as one line of its list, with no line break in it, and back. The line is one JSON object with these
// members, in this order, and no other: "test", "version", "run" (a number), "time", "file", "printer", "filament",
// "print", "swept", "committed" (an object: "variant", "extruder" counted from 0, "build", and "params", a
// list of {"id", "value"} or {"id", "text"}), "params" (a list of {"id", "value", "edited"}), "bands" (a list of
// {"value", "shown", "start_mm"}, start_mm null for a band no layer falls in), "layer_height" and
// "first_layer_height". A number is written as calibration_number_token writes it. A line without "swept" is not a run.
// A line that is not a run returns nothing, and so does a line longer than 64 KB, a run number of more than ten digits
// or of 0, a value that is not finite, more parameters than a recipe may have, or more bands than a sweep may have.
std::string calibration_run_line(const CalibrationRun &run);
std::optional<CalibrationRun> calibration_run_from_line(std::string_view line);

// ---- the lists (CalibrationRuns.cpp) ----------------------------------------------------------

// The lists are in one folder, one file for each test as it is opened, by the id calibration_offering_id gives:
// runs_<id>.jsonl, with one run per line, and beside it runs_<id>.mark, which contains the highest number ever taken,
// in decimal digits and a line break. Each function below that reads or writes a list locks a mutex of the process and
// takes the system's lock on runs_<id>.lock while it does, so that neither two threads nor two processes take the same
// number or tear a line. A function that fails says why in one word: folder (the folder cannot be made, the id is not
// a test's id, the lock file cannot be made or opened, or the system refuses the lock), lock (another process kept the
// lock through every attempt), read or write (a file of the list), digits (no number of ten digits is left to take) or
// record (the run's line would not read back as a run).

// The next number of the test: one above the mark and above every number in its list. The mark is written before the
// number is returned. Returns nothing when it fails, with the word in why.
std::optional<uint64_t> calibration_runs_take_number(const std::string &folder, const std::string &test_id,
                                                     std::string *why = nullptr);

// Adds the run to its test's list. Returns true when the list then contains it; a list that already has a run of that
// number is left as it is and the answer is true.
bool calibration_runs_append(const std::string &folder, const CalibrationRun &run, std::string *why = nullptr);

// The runs of the test, in the order of the list. A line that is not a run of this test is passed over and raises the
// counter CAL_RUN_LINE_SKIPPED. Empty when the test has no list. Also empty when the id is not a test's id or a list
// exists but cannot be read: then why has the word and the counter CAL_RUN_LIST_UNREAD rises. With wait false, a lock
// another process holds is tried once: then why is lock and nothing is counted, so the caller can try again later.
std::vector<CalibrationRun> calibration_runs_load(const std::string &folder, const std::string &test_id,
                                                  std::string *why = nullptr, bool wait = true);

// Counts a list that could not be read, as calibration_runs_load counts one: the counter CAL_RUN_LIST_UNREAD rises and
// the line [CALLOCK] RUN_LIST_UNREAD reason=<word> is written. For a caller that reads without waiting and finds the
// lock held for as long as a read that waits would have waited.
void calibration_runs_list_unread(const char *word);

// Removes the run of that number from its list; the mark stays. Returns true when the list no longer contains it.
bool calibration_runs_delete(const std::string &folder, const std::string &test_id, uint64_t number,
                             std::string *why = nullptr);

// The runs made with that printer and that filament, newest first.
std::vector<CalibrationRun> calibration_runs_shown(const std::vector<CalibrationRun> &runs, const std::string &printer,
                                                   const std::string &filament);

// The sentence, in the language of the catalog, that says why a function of the lists or of the run's number failed,
// from the one word it set in why: folder, lock, read, write and line each have a sentence of their own, and digits and
// record share one. Any other word is returned as calibration_token writes it, raises the counter
// CAL_RUN_CAUSE_TEXT_MISSING and writes the line [CALLOCK] RUN_CAUSE_TEXT_MISSING word=<token>.
std::string calibration_run_cause_text(std::string_view word);

// ---- the number in the G-code and in the file name (CalibrationRuns.cpp) ----------------------

// The run's line begins with this at the start of a line, and ten digits follow it.
inline constexpr std::string_view CAL_RUN_LINE_HEAD = ";CAL run=";
inline constexpr size_t CAL_RUN_FIELD_WIDTH = 10;

// The two comment lines the generator writes for a print that carries a calibration, each ended by a line
// break: the test's id as calibration_offering_id gives it and the version of the file that was opened, as
// ";CAL test=preflight.pressure_advance_tower.obj2 version=1.0.0" reads; then the run's line with ten zeros.
std::string calibration_gcode_mark(const Calibration &calibration);

// The position of the ten digits of the run's line in the G-code: the first line that is CAL_RUN_LINE_HEAD followed by
// ten digits and nothing else. Returns nothing when there is no such line.
std::optional<size_t> calibration_run_field(std::string_view text);

// The number in the run's line of the G-code; 0 for ten zeros and for G-code with no such line.
uint64_t calibration_run_in(std::string_view text);

// The number as the ten digits of the run's line, zeros in front. Empty for 0 and for a number of more digits.
std::string calibration_run_digits(uint64_t number);

// Writes the number into the run's line of a G-code file on disk, in place: ten bytes, and the file's size and
// every other byte stay. False, with one word in why (open, line, digits or write), where it wrote nothing. A
// file that cannot be opened is tried again for as long as the rename of an exported file is tried.
bool calibration_stamp_run_file(const std::string &path, uint64_t number, std::string *why = nullptr);

// The file name with the run's number before its last extension, in at least two digits: tower.gcode with 7 becomes
// tower_run07.gcode. A name with no extension gets it at its end.
std::string calibration_run_file_name(const std::string &file_name, uint64_t number);

// ---- Restore (CalibrationRuns.cpp) ------------------------------------------------------------

// What Restore leaves out of a run: one of its parameters, or its variant, its extruder or its build. A parameter
// and a word of the same spelling are two entries.
enum class CalibrationLeftOutKind
{
    Parameter,
    Variant,
    Extruder,
    Build
};

struct CalibrationLeftOut
{
    CalibrationLeftOutKind kind = CalibrationLeftOutKind::Parameter;
    std::string id; // a parameter's id as the run has it; empty for the three other kinds
    bool operator==(const CalibrationLeftOut &) const = default;
};

struct CalibrationRestored
{
    CalibrationCommitted committed;           // what Restore commits
    std::vector<CalibrationLeftOut> left_out; // the parameters in the run's order, then the variant, the extruder and
                                              // the build
    bool operator==(const CalibrationRestored &) const = default;
};

// A run's values, limited to what the file's recipe has, as one set of committed values. Every parameter of
// the run that calibration_has_parameter finds in the recipe is committed as edited, with the run's value. One the
// recipe does not have is left out; one it hides is passed over when the run's entry was not edited, and left out when
// it was. The run's variant is kept when the recipe has it or it is empty, else it is left out and the first variant is
// used. For a recipe whose variants the printer's Extruder type chooses, no variant is committed and none is listed as
// left out, whatever the run has: the run's values all come back as edits without it. Its extruder is kept when it is
// below extruder_count, else the extruder in now is kept and the run's is left out. The run's build is kept where an
// entry of the file's by_flavor has it. Then the recipe in force for presets and the result is asked, and each
// parameter of the run it does not read, and a build it does not carry, is left out. Each thing left out is listed in
// left_out, and nothing else from now is kept.
CalibrationRestored calibration_restore(const std::shared_ptr<const CalibrationRecipe> &file,
                                        const DynamicPrintConfig &presets, const CalibrationCommitted &now,
                                        const CalibrationRun &run, size_t extruder_count);

// An entry of what Restore left out as one token: a parameter's id as calibration_token writes it, else variant,
// extruder or build.
std::string calibration_left_out_token(const CalibrationLeftOut &entry);

// ---- a band read by its number (CalibrationRuns.cpp) ------------------------------------------

struct CalibrationCountRead
{
    std::string shown;
    std::string unit;
    std::optional<double> derived;
    bool last = false;
};

// What a run printed in the band of that number, counted from 1: the band's shown text and the sweep's unit, read from
// the run's own bands and from nothing else. derived is the value the recipe's read.expr works out from the band's value
// and the run's own recorded parameters, so a setting changed after the run cannot move it; it is empty where the
// recipe has no read.expr, a name it reads is missing or the result is not finite. last is true for the run's last band.
// Nothing for a count outside the run's bands.
std::optional<CalibrationCountRead> calibration_read_by_count(const CalibrationRecipe &recipe,
                                                              const CalibrationRun &run, int count);

} // namespace Luminary
