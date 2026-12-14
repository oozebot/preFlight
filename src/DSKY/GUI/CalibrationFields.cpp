///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationFields.hpp"

#include "ConfigManipulation.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Sidebar.hpp"
#include "Tab.hpp"
#include "luminary/calibration/CalibrationPlate.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace DSKY
{
using namespace Luminary;

namespace
{

// A field state the surfaces of one preset show now: its key, the extruder of a printer key set at the test's tool (-1
// for a key on every extruder or on none), and its tooltip
struct ShownField
{
    std::string key;
    int extruder = -1;
    wxString text;
};

// How a field is kept in the record of a pass: its key, with "#" and its extruder where it has one
std::string merged_tag(const std::string &key, int extruder)
{
    return extruder >= 0 ? key + "#" + std::to_string(extruder) : key;
}

// The key and the extruder a tag of the record names
std::pair<std::string, int> from_merged_tag(const std::string &tag)
{
    const size_t hash = tag.rfind('#');
    if (hash == std::string::npos)
        return {tag, -1};
    return {tag.substr(0, hash), std::atoi(tag.c_str() + hash + 1)};
}

// The index of a SettingPreset bit among the three presets, -1 for any other value
int preset_index(unsigned preset)
{
    switch (preset)
    {
    case SettingPresetPrint:
        return 0;
    case SettingPresetFilament:
        return 1;
    case SettingPresetPrinter:
        return 2;
    default:
        return -1;
    }
}

unsigned preset_bit(CalibrationPreset preset)
{
    switch (preset)
    {
    case CalibrationPreset::Print:
        return SettingPresetPrint;
    case CalibrationPreset::Filament:
        return SettingPresetFilament;
    case CalibrationPreset::Printer:
        return SettingPresetPrinter;
    }
    return 0;
}

// The keys each surface merged at its last pass: one list per pass and preset
std::array<std::array<std::vector<std::string>, 3>, 2> s_merged_keys;

std::vector<std::string> &merged_keys(CalibrationFieldsPass pass, int index)
{
    return s_merged_keys[pass == CalibrationFieldsPass::Sidebar ? 1 : 0][size_t(index)];
}

// The field states of the open test that the surfaces of preset show now, in their order and none twice. A filament
// state is shown while the Filament tab edits the filament of the state's extruder; the sidebar's Filament panel shows
// that filament too. extruder_unknown, where given, is set when a filament state was passed over because the Filament
// tab is missing or its active extruder is below 0.
std::vector<ShownField> shown_fields(unsigned preset, bool *extruder_unknown = nullptr)
{
    std::vector<ShownField> fields;
    const Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return fields;
    const std::vector<CalibrationFieldState> states = plater->calibration_field_states();
    bool extruder_read = false;
    int shown_extruder = -1;
    for (const CalibrationFieldState &state : states)
    {
        if (preset_bit(state.preset) != preset)
            continue;
        if (state.preset == CalibrationPreset::Filament)
        {
            if (!extruder_read)
            {
                const auto *tab = dynamic_cast<const TabFilament *>(wxGetApp().get_tab(Preset::TYPE_FILAMENT));
                shown_extruder = tab != nullptr ? tab->get_active_extruder() : -1;
                extruder_read = true;
            }
            if (shown_extruder < 0)
            {
                if (extruder_unknown != nullptr)
                    *extruder_unknown = true;
                continue;
            }
            if (state.extruder != shown_extruder)
                continue;
        }
        // A printer key set at the test's tool is that extruder's field alone; a filament key is the shown filament's
        const int extruder = state.preset == CalibrationPreset::Printer ? state.extruder : -1;
        if (std::none_of(fields.begin(), fields.end(), [&state, extruder](const ShownField &field)
                         { return field.key == state.key && field.extruder == extruder; }))
            fields.push_back({state.key, extruder, from_u8(state.text)});
    }
    return fields;
}

bool holds_key(const std::vector<ShownField> &fields, const std::string &key)
{
    return std::any_of(fields.begin(), fields.end(), [&key](const ShownField &field) { return field.key == key; });
}

} // namespace

void merge_calibration_fields(
    CalibrationFieldsPass pass, unsigned preset, const std::vector<ToggleState> &rule_states,
    const std::function<void(const std::string &key, int extruder, bool enabled, const wxString &reason)> &toggle)
{
    const int index = preset_index(preset);
    if (index < 0)
        return;
    std::vector<std::string> &merged = merged_keys(pass, index);
    bool extruder_unknown = false;
    const std::vector<ShownField> fields = shown_fields(preset, &extruder_unknown);
    // A guard, once for the pass: no pass is expected while the Filament tab is missing or its extruder is unknown,
    // and a filament field passed over here would stay editable
    if (extruder_unknown)
        DBG_COUNT_LOAD("CAL_FIELDS_EXTRUDER_UNKNOWN");
    // No test open and nothing merged at the last pass: the pass is the rules' alone
    if (fields.empty() && merged.empty())
        return;

    // The record is written before any field is touched: a field that commits its value as it is disabled runs the
    // pass again from inside a toggle
    const std::vector<std::string> before = merged;
    merged.clear();
    for (const ShownField &field : fields)
        merged.push_back(merged_tag(field.key, field.extruder));

    for (const ShownField &field : fields)
    {
        // Addressed as each rule state of the key addresses it, so that a field the rule reaches shows both reasons:
        // the calibration's text, then the rule's reason on a line of its own
        bool ruled = false;
        for (const ToggleState &state : rule_states)
        {
            // A field of one extruder takes that extruder's rule state alone; the others keep the rule's own
            if (state.key != field.key || (field.extruder >= 0 && state.extruder != field.extruder))
                continue;
            toggle(state.key, state.extruder, false, state.enabled ? field.text : field.text + "\n" + _(state.reason));
            ruled = true;
        }
        if (!ruled)
            toggle(field.key, field.extruder, false, field.text);
    }

    // Released: a field merged at the last pass and not at this one. A rule state of this pass has already set every
    // field it names, so only a field no rule names is enabled here
    for (const std::string &tag : before)
    {
        if (std::find(merged.begin(), merged.end(), tag) != merged.end())
            continue;
        const auto [key, extruder] = from_merged_tag(tag);
        if (std::any_of(rule_states.begin(), rule_states.end(), [&key, extruder](const ToggleState &state)
                        { return state.key == key && (extruder < 0 || state.extruder == extruder); }))
            continue;
        toggle(key, extruder, true, wxString());
    }
}

bool calibration_controls_field(unsigned preset, const std::string &key)
{
    bool extruder_unknown = false;
    const std::vector<ShownField> fields = shown_fields(preset, &extruder_unknown);
    // A guard, once for the call: a filament field passed over here would be enabled by the caller
    if (extruder_unknown)
        DBG_COUNT_LOAD("CAL_FIELDS_EXTRUDER_UNKNOWN");
    return holds_key(fields, key);
}

void refresh_calibration_fields()
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return;
    // With no test open and nothing merged on any surface, no pass has anything to merge or release
    const bool merged_any = std::any_of(s_merged_keys.begin(), s_merged_keys.end(),
                                        [](const std::array<std::vector<std::string>, 3> &by_preset)
                                        {
                                            return std::any_of(by_preset.begin(), by_preset.end(),
                                                               [](const std::vector<std::string> &keys)
                                                               { return !keys.empty(); });
                                        });
    if (!merged_any && plater->calibration_field_states().empty())
        return;

    // The three Settings tabs: each pass reaches the fields of its tab's active page, and a page built later runs its
    // own pass when it is activated
    for (const Preset::Type type : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER})
        if (Tab *tab = wxGetApp().get_tab(type))
            tab->toggle_options();
    // The sidebar's three panels
    plater->sidebar().refresh_settings_toggles();
}

} // namespace DSKY
