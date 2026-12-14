///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

namespace DSKY
{
class GUI_App;
} // namespace DSKY

namespace DSKY::CalibrationTestHooks
{
// Once the main window is shown. Reads PREFLIGHT_CAL_SCRIPT=<ms>:<action>[;...], runs each
// action at its time after the window is up, in ascending time, and writes one JSON line per
// action to PREFLIGHT_CAL_TRACE=<file>: t_ms, the action, its own fields, then the fields of
// Plater::calibration_probe. Actions that share a time run in one turn of the event loop, in the
// order written. Without the first variable nothing happens.
void on_window_up(GUI_App &app);
} // namespace DSKY::CalibrationTestHooks
