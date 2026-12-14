///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"
#include "CalibrationRows.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

// ---- the window's own state and its events (CalibrationWindowModel.cpp) -----------------------

// What the window remembers between two frames, for as long as one test is open. No toolkit.
struct CalibrationWindowState
{
    bool collapsed = false; // folded to its title bar
    // Every section starts closed, and only a click on its heading opens it
    std::set<CalibrationSection> folded{CalibrationSection::BeforeYouSlice, CalibrationSection::SetByThisTest,
                                        CalibrationSection::ReadThePrint, CalibrationSection::Runs};
    bool all_runs = false;                                   // More was clicked
    std::optional<std::pair<std::string, std::string>> edit; // the field in edit: its row's id, its text as typed
    std::string stepping;                                    // the field whose step button is held; empty: none
    uint64_t delete_asked = 0;                               // the run whose row asks "Delete?"; 0: none
    bool place_reset = true;                                 // the window takes its opening place at the next frame
    bool operator==(const CalibrationWindowState &) const = default;
};

enum class CalibrationWindowEventKind
{
    Typed,          // id, text: the field's text changed
    Entered,        // id: Enter in the field
    Escaped,        // id: Escape in the field
    Left,           // id: the field lost the keyboard after an edit
    StepPressed,    // id, number: a step button went down; number is 1 or -1
    StepRepeated,   // id, number: it is held and repeats
    StepReleased,   // id: it came up
    ResetClicked,   // id: the arrow that puts the default back
    ChoicePicked,   // id, text: the option's id; on a Switch row the value to commit
    LinkClicked,    // id, number: the row and the index of its link
    HeadingClicked, // section
    CollapseClicked,
    MoreClicked,
    RestoreClicked, // run
    DeleteClicked,  // run
    DeleteAnswered, // run, yes
    TurnedInvalid,  // the test had no notice and now has one
    TestOpened,     // another test is open than before
    PendingTaken    // the plater committed or cleared the pending edit, and the window did not ask it to
};

struct CalibrationWindowEvent
{
    CalibrationWindowEventKind kind = CalibrationWindowEventKind::Typed;
    std::string id;
    std::string text;
    int number = 0;
    uint64_t run = 0;
    bool yes = false;
    CalibrationSection section = CalibrationSection::None;
};

// What the plater is asked. The id of SetPending and of CommitDefault is a parameter's id, the row's id less its
// "param:"; the id of CommitChoice is the row's id.
enum class CalibrationWindowActionKind
{
    SetPending,    // id, text: the plater keeps the field in edit and its text
    ClearPending,  // the plater forgets it
    CommitPending, // the plater commits it
    CommitDefault, // id: the field back at its default
    CommitChoice,  // id, text: the option picked
    Jump,          // link: after the frame
    Restore,       // run
    DeleteRun,     // run
    SetMeasured    // run, text: what was entered into the run's field
};

struct CalibrationWindowAction
{
    CalibrationWindowActionKind kind = CalibrationWindowActionKind::ClearPending;
    std::string id;
    std::string text;
    CalibrationRowLink link;
    uint64_t run = 0;
    bool operator==(const CalibrationWindowAction &) const = default;
};

// Handles one event of the window: the state is changed in place, and the returned list is what the plater is asked to
// do, in order. rows is the list as last built. An event that refers to a row or a link that is not in the list changes
// nothing and asks nothing. No action carries committed values: each is carried out on the values the plater has when
// its turn comes, so an edit committed by the action before it is not lost. On a field that is neither in edit nor
// refused, a step that leaves the text unchanged begins no edit, and its release commits nothing. That happens at a
// stop, where calibration_stepped_text returns the text unchanged, and when there is no number to step from. A field in
// edit, or a refused one, keeps that text through such a step and commits it when the button comes up.
// A run's field, the id run:<number> of a Run row with a measure_label, is edited as a Number field is, but the plater
// is asked nothing while it is typed. Enter and leaving it send SetMeasured with its text, and Escape drops the text.
// While it is in edit, every event that would commit a Number field in edit sends SetMeasured in its place, and so
// does a click on the heading of Runs, which closes that section; Restore drops the text, and PendingTaken leaves it in
// edit, since the plater keeps nothing of it. An id with no number after run: is dropped and raises the counter
// CAL_MEASURE_ID_REFUSED, and an event on a Run row with no measure_label changes nothing.
std::vector<CalibrationWindowAction> calibration_window_event(CalibrationWindowState &state,
                                                              const CalibrationWindowEvent &event,
                                                              const std::vector<CalibrationRow> &rows);

// Returns the text a step leaves in a field: the number in the field's text, or its committed value when the text is
// not a number, with the row's step added or subtracted, clamped to the row's lowest and highest and written as a field
// shows a number. If those six decimals would read back past a stop, it returns the next number of six decimals on the
// stop's inside instead, so that the field never commits a number past the stop the step clamps it to. If there is no
// number of six decimals between the stops, it returns the text unchanged and the counter CAL_STEP_NO_NUMBER rises. A
// row with no step also gets the text unchanged.
std::string calibration_stepped_text(const CalibrationRow &row, const std::string &text, int direction);

// True where the field lets a percent sign be typed: a Number row of a parameter of the recipe that takes decimal
// numbers and shows no unit, which is where the resolver reads a percent as hundredths (calibration_param_takes_percent).
// Max flow, Min flow and Rotation are the application's own fields and never take one, and neither does a run's field.
bool calibration_field_takes_percent(const CalibrationRow &row);

// ---- where the window is placed (CalibrationWindowModel.cpp) ----------------------------------

struct CalibrationRect
{
    double left = 0., top = 0., width = 0., height = 0.;
    bool operator==(const CalibrationRect &) const = default;
};

// The window moved by the least distance that puts it inside the scene. A window wider or taller than the
// scene is put at the scene's left or top and keeps its size, and the renderer limits its height to the scene's.
CalibrationRect calibration_window_inside(const CalibrationRect &window, const CalibrationRect &scene);

// Where the window opens: at the top of the scene, under the toolbar, on the sidebar's side, a margin from
// both edges.
CalibrationRect calibration_window_opening(const CalibrationRect &scene, bool sidebar_left, double toolbar_height,
                                           double width, double height, double margin);

// ---- the menu and the way in (CalibrationMenu.cpp) --------------------------------------------

// The result of reading a test's own file in the calibration folder. It is absent when there is no regular file there,
// and the reader's answer otherwise.
struct CalibrationTestRead
{
    bool absent = false;
    CalibrationFileResult read; // nothing is set when absent
};

// Reads the file of one row of the table in folder against a table of that row alone, so that a file of another test,
// of another object's number or of another version is refused by the reader. A row with no file name, or a file that is
// missing or is not a regular file, is absent, and the reader is not asked.
CalibrationTestRead read_calibration_test(const std::string &folder, const CalibrationSupportedTest &test);

struct CalibrationMenuEntry
{
    std::string path;      // the row's file in the folder
    std::string file_name; // the row's file name, with no folder
    std::string id;        // the row's id
    std::string version;   // as the recipe states it; empty where the entry failed
    std::string label;     // the display title in the language, with the object's number for a later object; in a
                           // test's own submenu, "Object 1", "Object 2", ... in the language, by the row's object's
                           // number; for a file that failed outside a submenu, its file name cleaned as a title is,
                           // with the sign of a file that cannot be opened. Every ampersand of a title or a name is
                           // doubled
    // the family's text as the table writes it, where a family's submenu lists this entry, itself or inside the
    // submenu of its test's objects; empty for none
    std::string family;
    // that submenu's label: the text translated, every ampersand doubled; empty where family is
    std::string family_label;
    // the id of the test whose own submenu of objects lists this entry; empty for a test with one listed file
    std::string group;
    // that submenu's label: the test's display title with no object's number, every ampersand doubled; empty where
    // group is
    std::string group_label;
    // the row's object's number, which the entry opens the test's file by: 1 for a test's Object 1, which is also the
    // number of a test with one file
    int object_number = 1;
    bool failed = false;      // the file is absent or the reader refused it
    CalibrationCause refused; // the reader's cause where it refused the file; no code where the file is absent
};

// Whether the first label stands in front of the second in the menu. Both are labels as the menu shows them, with one
// ampersand where the label has one.
using CalibrationLabelOrder = std::function<bool(const std::string &, const std::string &)>;

// Returns the entries of the Calibration menu, one for each row of supported that has a file name and lists a version,
// with its file read from folder by read_calibration_test, in the order the menu draws them. No other file of the
// folder is read.
// A test is the rows of one id. With one such row whose file reads it is one entry, by its display title. With two or
// more it is a submenu of its objects, labelled by the test's title with no object's number from the first of its files
// by number that reads; its entries are labelled "Object 1", "Object 2", ... by their rows' numbers, in the order of
// those numbers, and each carries the test's id as its group and that title as its group label. A file of such a
// submenu that is absent or refused keeps its entry there under its number.
// A family is the rows with one family's text, wherever they stand in the table: a submenu labelled by the text
// translated, which lists its tests in the order its rows first name them, each as a test is listed anywhere, so a test
// of several objects is a submenu inside the family's. Every entry of a family carries its text as its family and the
// label as its family label. Nothing is sorted inside a family.
// The items of the menu itself are the tests of no family and the families, placed by their labels as the menu shows
// them, with one ampersand: by before where it is given, and byte by byte otherwise. Each item, in the order the table
// first names it, goes in front of the items already placed that it stands in front of, from the back, so a tie keeps
// the table's order, and a before that is no order still lists every entry once.
// A test none of whose files reads has no entry, and a family none of whose files reads has no submenu. Each such file,
// and the file of a test of one file that fails, is a line that cannot be opened, with no family and no group, after
// the items, in the table's order.
// Every file that is absent or refused raises the counter CAL_MENU_SHIPPED_MISSING. A folder that does not exist makes
// every such row absent.
std::vector<CalibrationMenuEntry> calibration_menu_entries(const std::string &folder,
                                                           const CalibrationSupported &supported,
                                                           const std::string &language,
                                                           const CalibrationLabelOrder &before = {});

// The labels of the submenus an entry stands in, from the Calibration menu inward: its family's, then that of its
// test's objects. None for an entry on the menu itself.
std::vector<std::string> calibration_menu_submenus(const CalibrationMenuEntry &entry);

// How many of those submenus two entries stand in together, counted from the Calibration menu: 0 where one has a
// family the other does not have; otherwise 1 for the family they share, if they have one, and 1 more where their
// group is the same and not empty.
size_t calibration_menu_shared(const CalibrationMenuEntry &a, const CalibrationMenuEntry &b);

// Where the test is in the Calibration menu, as a sentence names it: for a file whose row in supported lists it in a
// family, the family's text translated, " > " and the test's display title, as "Flow > Extrusion multiplier" reads in
// English; for any other file the display title alone. The row is the one with the recipe's id and object number.
std::string calibration_menu_path(const CalibrationRecipe &recipe, const std::string &language,
                                  const CalibrationSupported &supported = calibration_supported_tests());

enum class CalibrationArrival
{
    NotACalibration, // no file of them is a calibration file
    Open,            // one file, and it is a calibration file
    AmongSeveral     // several files, a calibration file among them
};

// What files that arrive together are, by is_calibration_3mf on each.
CalibrationArrival calibration_arrival(const std::vector<std::string> &paths);

} // namespace Luminary
