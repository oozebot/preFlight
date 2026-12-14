///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <wx/string.h>

namespace Luminary
{
struct ToggleState;
} // namespace Luminary

namespace DSKY
{

// Runs the toggle pass of the three Settings tabs and of the sidebar's three panels again, so
// that each merges the field states of the open test or releases the ones it merged. The plater
// calls it when a test opens, after every update that changed the model's calibration and when
// the test ends; the Filament tab when its active extruder changes.
void refresh_calibration_fields();

// The two toggle passes that merge the fields an open calibration test controls: the Settings tabs'
// and the sidebar panels'. Each keeps its own record of the keys it merged for each preset.
enum class CalibrationFieldsPass
{
    Tab,
    Sidebar
};

// Merges the field states of the open calibration test into one toggle pass of a surface, after the
// pass has applied rule_states, the rule states it computed for preset (a SettingPreset bit). Each
// state of the preset disables its key with the state's text, followed on a line of its own by the
// rule's reason where a rule state of the pass also disables the key; a filament state only while
// the Filament tab edits the filament of the state's extruder. A key the pass merged last time and
// does not merge now is enabled again, unless a rule state of the pass has set it. toggle enables or
// disables a key as the pass applies its rule states (extruder -1: every field of the key). Nothing
// is written to a preset.
void merge_calibration_fields(
    CalibrationFieldsPass pass, unsigned preset, const std::vector<Luminary::ToggleState> &rule_states,
    const std::function<void(const std::string &key, int extruder, bool enabled, const wxString &reason)> &toggle);

// Whether the open calibration test controls key on the surfaces of preset (a SettingPreset bit) as
// they are now: what a control that enables a field outside the toggle passes asks first.
bool calibration_controls_field(unsigned preset, const std::string &key);

} // namespace DSKY
