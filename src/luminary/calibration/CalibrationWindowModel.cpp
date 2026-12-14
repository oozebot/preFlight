///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationWindowModel.hpp"

#include "CalibrationCodes.hpp"
#include "CalibrationPlate.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

using Kind = CalibrationWindowEventKind;
using ActionKind = CalibrationWindowActionKind;

// The row of that id and kind in the list; null when the list has none
const CalibrationRow *row_of(const std::vector<CalibrationRow> &rows, const std::string &id, CalibrationRowKind kind)
{
    const auto it = std::find_if(rows.begin(), rows.end(),
                                 [&id, kind](const CalibrationRow &row) { return row.kind == kind && row.id == id; });
    return it == rows.end() ? nullptr : &*it;
}

const CalibrationRow *any_row_of(const std::vector<CalibrationRow> &rows, const std::string &id)
{
    const auto it = std::find_if(rows.begin(), rows.end(), [&id](const CalibrationRow &row) { return row.id == id; });
    return it == rows.end() ? nullptr : &*it;
}

bool holds_run(const std::vector<CalibrationRow> &rows, uint64_t run)
{
    return run != 0 && std::any_of(rows.begin(), rows.end(), [run](const CalibrationRow &row)
                                   { return row.kind == CalibrationRowKind::Run && row.run == run; });
}

bool holds_heading(const std::vector<CalibrationRow> &rows, CalibrationSection section)
{
    return section != CalibrationSection::None &&
           std::any_of(rows.begin(), rows.end(), [section](const CalibrationRow &row)
                       { return row.kind == CalibrationRowKind::Heading && row.section == section; });
}

bool holds_more(const std::vector<CalibrationRow> &rows)
{
    return std::any_of(rows.begin(), rows.end(),
                       [](const CalibrationRow &row) { return row.kind == CalibrationRowKind::More; });
}

// The parameter of a Number or a Switch row, which is its id without the "param:" prefix
std::string parameter_of(const std::string &row_id)
{
    static const std::string prefix = "param:";
    return row_id.compare(0, prefix.size(), prefix) == 0 ? row_id.substr(prefix.size()) : row_id;
}

CalibrationWindowAction action_of(ActionKind kind, std::string id = std::string(), std::string text = std::string())
{
    CalibrationWindowAction action;
    action.kind = kind;
    action.id = std::move(id);
    action.text = std::move(text);
    return action;
}

bool in_edit(const CalibrationWindowState &state, const std::string &id)
{
    return state.edit && state.edit->first == id;
}

// The id of a run's field begins with this, and the run's number follows it
constexpr std::string_view RUN_FIELD_HEAD = "run:";

bool is_run_field(const std::string &id)
{
    return id.compare(0, RUN_FIELD_HEAD.size(), RUN_FIELD_HEAD) == 0;
}

// The run's number in the id of a run's field: one to ten digits after its head, and nothing else
std::optional<uint64_t> run_of_field(const std::string &id)
{
    if (!is_run_field(id))
        return std::nullopt;
    const std::string digits = id.substr(RUN_FIELD_HEAD.size());
    if (digits.empty() || digits.size() > CAL_RUN_FIELD_WIDTH ||
        !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return std::nullopt;
    return std::stoull(digits);
}

// The Run row whose field the id is, where that row has a field; null otherwise. An id of a run's field with no number
// is dropped here and counted.
const CalibrationRow *run_field_row(const std::vector<CalibrationRow> &rows, const std::string &id)
{
    const std::optional<uint64_t> run = run_of_field(id);
    if (!run)
    {
        // A guard: the window gives a run's field the id of its row, which always has the run's number
        DBG_COUNT_LOAD("CAL_MEASURE_ID_REFUSED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "MEASURE_ID_REFUSED id=%s", calibration_token(id).c_str());
        return nullptr;
    }
    const auto it = std::find_if(rows.begin(), rows.end(), [&run](const CalibrationRow &row)
                                 { return row.kind == CalibrationRowKind::Run && row.run == *run; });
    return it == rows.end() || it->measure_label.empty() ? nullptr : &*it;
}

// The field in edit committed or put back by the plater, and no longer in edit: its step ends with it
void end_edit(CalibrationWindowState &state, ActionKind kind, std::vector<CalibrationWindowAction> &actions)
{
    actions.push_back(action_of(kind));
    state.edit.reset();
    state.stepping.clear();
}

// A run's field in edit, its text sent to the plater, and no longer in edit
void send_measured(CalibrationWindowState &state, std::vector<CalibrationWindowAction> &actions)
{
    CalibrationWindowAction measured = action_of(ActionKind::SetMeasured, std::string(), state.edit->second);
    measured.run = run_of_field(state.edit->first).value_or(0);
    actions.push_back(std::move(measured));
    state.edit.reset();
    state.stepping.clear();
}

// The field in edit ended so that it is kept: a run's field sends its text, and a Number field is committed
void keep_edit(CalibrationWindowState &state, std::vector<CalibrationWindowAction> &actions)
{
    if (state.edit && is_run_field(state.edit->first))
        send_measured(state, actions);
    else if (state.edit)
        end_edit(state, ActionKind::CommitPending, actions);
}

// A field in edit that is not id is kept before id acts
void commit_other(CalibrationWindowState &state, const std::string &id, std::vector<CalibrationWindowAction> &actions)
{
    if (state.edit && state.edit->first != id)
        keep_edit(state, actions);
}

// A field's text in edit, the plater asked to keep it
void hold_text(CalibrationWindowState &state, const std::string &id, const std::string &text,
               std::vector<CalibrationWindowAction> &actions)
{
    state.edit = std::make_pair(id, text);
    actions.push_back(action_of(ActionKind::SetPending, parameter_of(id), text));
}

} // namespace

std::vector<CalibrationWindowAction> calibration_window_event(CalibrationWindowState &state,
                                                              const CalibrationWindowEvent &event,
                                                              const std::vector<CalibrationRow> &rows)
{
    std::vector<CalibrationWindowAction> actions;
    // A run's field is typed into, ended and dropped as a Number field is, but the plater keeps nothing of it until it
    // ends: then the text is sent for that run
    const bool text_event = event.kind == Kind::Typed || event.kind == Kind::Entered || event.kind == Kind::Left ||
                            event.kind == Kind::Escaped;
    if (text_event && is_run_field(event.id))
    {
        if (run_field_row(rows, event.id) == nullptr)
            return actions;
        if (event.kind == Kind::Typed)
        {
            commit_other(state, event.id, actions);
            state.edit = std::make_pair(event.id, event.text);
        }
        else if (in_edit(state, event.id))
        {
            if (event.kind == Kind::Escaped)
            {
                state.edit.reset();
                state.stepping.clear();
            }
            else
                send_measured(state, actions);
        }
        return actions;
    }

    switch (event.kind)
    {
    case Kind::Typed:
        if (row_of(rows, event.id, CalibrationRowKind::Number) == nullptr)
            break;
        commit_other(state, event.id, actions);
        hold_text(state, event.id, event.text, actions);
        break;

    case Kind::Entered:
    case Kind::Left:
        // Only the field in edit ends; the field whose step button is held ends when the button comes up
        if (row_of(rows, event.id, CalibrationRowKind::Number) == nullptr || !in_edit(state, event.id))
            break;
        if (event.kind == Kind::Left && state.stepping == event.id)
            break;
        end_edit(state, ActionKind::CommitPending, actions);
        break;

    case Kind::Escaped:
        if (row_of(rows, event.id, CalibrationRowKind::Number) == nullptr || !in_edit(state, event.id))
            break;
        end_edit(state, ActionKind::ClearPending, actions);
        break;

    case Kind::StepPressed:
    case Kind::StepRepeated:
    {
        // A row with no step has no step buttons
        const CalibrationRow *row = row_of(rows, event.id, CalibrationRowKind::Number);
        if (row == nullptr || !row->step || event.number == 0)
            break;
        commit_other(state, event.id, actions);
        const bool edited = in_edit(state, event.id);
        const std::string held = edited ? state.edit->second : row->value;
        const std::string stepped = calibration_stepped_text(*row, held, event.number);
        // A step that leaves the committed text as it is begins no edit: its release commits nothing, and a field
        // that shows its default goes on showing it. A refused field commits the text all the same: its number can
        // lie past a stop by less than its six decimals show, and the commit puts it on the stop
        if (!edited && stepped == held && row->status != CalibrationFieldStatus::Refused)
            break;
        hold_text(state, event.id, stepped, actions);
        state.stepping = event.id;
        break;
    }

    case Kind::StepReleased:
        // One commit however long the button was held
        if (row_of(rows, event.id, CalibrationRowKind::Number) == nullptr || state.stepping != event.id)
            break;
        end_edit(state, ActionKind::CommitPending, actions);
        break;

    case Kind::ResetClicked:
        // A box's arrow puts its default back as a number's field does
        if (row_of(rows, event.id, CalibrationRowKind::Number) == nullptr &&
            row_of(rows, event.id, CalibrationRowKind::Switch) == nullptr)
            break;
        if (in_edit(state, event.id))
            end_edit(state, ActionKind::ClearPending, actions);
        actions.push_back(action_of(ActionKind::CommitDefault, parameter_of(event.id)));
        break;

    case Kind::ChoicePicked:
    {
        const bool box = row_of(rows, event.id, CalibrationRowKind::Switch) != nullptr;
        if (!box && row_of(rows, event.id, CalibrationRowKind::Choice) == nullptr)
            break;
        keep_edit(state, actions);
        if (!box)
        {
            actions.push_back(action_of(ActionKind::CommitChoice, event.id, event.text));
            break;
        }
        // A box's value is set as pending and committed at once, the way Enter commits a typed field; the resolver
        // refuses a text that is neither 1 nor 0
        hold_text(state, event.id, event.text, actions);
        end_edit(state, ActionKind::CommitPending, actions);
        break;
    }

    case Kind::LinkClicked:
    {
        const CalibrationRow *row = any_row_of(rows, event.id);
        if (row == nullptr || event.number < 0 || size_t(event.number) >= row->links.size())
            break;
        keep_edit(state, actions);
        CalibrationWindowAction jump = action_of(ActionKind::Jump);
        jump.link = row->links[size_t(event.number)];
        actions.push_back(std::move(jump));
        break;
    }

    case Kind::HeadingClicked:
        if (!holds_heading(rows, event.section))
            break;
        // A run's field is under the heading of Runs, so its text is sent before the section closes over it
        if (event.section == CalibrationSection::Runs && state.edit && is_run_field(state.edit->first))
            send_measured(state, actions);
        if (state.folded.erase(event.section) == 0)
            state.folded.insert(event.section);
        break;

    case Kind::CollapseClicked:
        keep_edit(state, actions);
        state.collapsed = !state.collapsed;
        break;

    case Kind::MoreClicked:
        if (holds_more(rows))
            state.all_runs = true;
        break;

    case Kind::RestoreClicked:
    {
        // A pending edit is of the values Restore replaces
        if (!holds_run(rows, event.run))
            break;
        end_edit(state, ActionKind::ClearPending, actions);
        CalibrationWindowAction restore = action_of(ActionKind::Restore);
        restore.run = event.run;
        actions.push_back(std::move(restore));
        break;
    }

    case Kind::DeleteClicked:
        if (holds_run(rows, event.run))
            state.delete_asked = event.run;
        break;

    case Kind::DeleteAnswered:
        // The answer of the row that asks, and of no other
        if (!holds_run(rows, event.run) || state.delete_asked != event.run)
            break;
        if (event.yes)
        {
            CalibrationWindowAction remove = action_of(ActionKind::DeleteRun);
            remove.run = event.run;
            actions.push_back(std::move(remove));
        }
        state.delete_asked = 0;
        break;

    case Kind::TurnedInvalid:
        state.collapsed = false;
        break;

    case Kind::TestOpened:
        state = CalibrationWindowState{};
        break;

    case Kind::PendingTaken:
        // The plater keeps nothing of a run's field, so its text stays in edit
        if (state.edit && is_run_field(state.edit->first))
            break;
        state.edit.reset();
        state.stepping.clear();
        break;
    }
    return actions;
}

namespace
{

// Whether the number a field's text reads as is past the row's stops: 1 above the highest, -1 below the lowest,
// otherwise 0
int past_stop(const CalibrationRow &row, const std::string &text)
{
    const std::optional<double> read = calibration_parse_number(text);
    if (!read)
        return 0;
    if (row.highest && *read > *row.highest)
        return 1;
    if (row.lowest && *read < *row.lowest)
        return -1;
    return 0;
}

} // namespace

std::string calibration_stepped_text(const CalibrationRow &row, const std::string &text, int direction)
{
    if (!row.step)
        return text;
    std::optional<double> number = calibration_parse_number(text);
    if (!number)
        number = calibration_parse_number(row.value);
    if (!number)
        return text;
    double value = *number;
    if (direction > 0)
        value += *row.step;
    else if (direction < 0)
        value -= *row.step;
    if (row.lowest)
        value = std::max(value, *row.lowest);
    if (row.highest)
        value = std::min(value, *row.highest);

    // Six decimals can round a value across the stop it was clamped to, and the field would then commit a number the
    // stop refuses, so the text becomes the next number of six decimals on the stop's inside
    std::string stepped = calibration_number_token(value);
    const int side = past_stop(row, stepped);
    if (side == 0)
        return stepped;
    stepped = calibration_number_token(*calibration_parse_number(stepped) - double(side) * 1e-6);
    if (past_stop(row, stepped) == 0)
        return stepped;
    // There is no number of six decimals between the stops, so the step leaves the text as it is
    DBG_COUNT_LOAD("CAL_STEP_NO_NUMBER");
    dbg_log(DBG_ALL, 0., "CALLOCK", "STEP_NO_NUMBER row=%s", calibration_token(row.id).c_str());
    return text;
}

bool calibration_field_takes_percent(const CalibrationRow &row)
{
    if (row.kind != CalibrationRowKind::Number || row.whole || !row.unit.empty())
        return false;
    static const std::string prefix = "param:";
    if (row.id.compare(0, prefix.size(), prefix) != 0)
        return false;
    // The fields the application adds each have a unit, and are named here as well so that none ever takes a percent
    const std::string id = parameter_of(row.id);
    return id != "flow_limit" && id != "flow_floor" && id != "rotation";
}

namespace
{

// Keeps one axis of the window inside the scene's; on an axis where the window is at least as large as the scene, it
// starts where the scene starts
double inside_axis(double start, double size, double scene_start, double scene_size)
{
    if (size >= scene_size)
        return scene_start;
    return std::clamp(start, scene_start, scene_start + scene_size - size);
}

} // namespace

CalibrationRect calibration_window_inside(const CalibrationRect &window, const CalibrationRect &scene)
{
    CalibrationRect out = window;
    out.left = inside_axis(window.left, window.width, scene.left, scene.width);
    out.top = inside_axis(window.top, window.height, scene.top, scene.height);
    return out;
}

CalibrationRect calibration_window_opening(const CalibrationRect &scene, bool sidebar_left, double toolbar_height,
                                           double width, double height, double margin)
{
    CalibrationRect out;
    out.width = width;
    out.height = height;
    out.top = scene.top + toolbar_height + margin;
    out.left = sidebar_left ? scene.left + margin : scene.left + scene.width - width - margin;
    return out;
}

} // namespace Luminary
