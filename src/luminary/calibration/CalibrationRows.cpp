///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationRows.hpp"

#include "CalibrationCodes.hpp"
#include "CalibrationSchedule.hpp"
#include "luminary/config/catalog/MachineLimits.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"

#include <boost/format.hpp>
#include <fast_float.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

// The bounds of the two flow fields a speed sweep generates, in mm3/s, the same as those the resolver uses
constexpr double MAX_FLOW_LOWEST = 0.1;
constexpr double MAX_FLOW_HIGHEST = 1000.;
constexpr double MIN_FLOW_LOWEST = 0.;
constexpr double MIN_FLOW_HIGHEST = 1000.;
// What a step button of either flow field adds or takes, in mm3/s
constexpr double FLOW_FIELD_STEP = 1.;
// The id of the Rotation field, which every test has and no recipe declares
constexpr const char *ROTATION_ID = "rotation";

// A list of the bands' values longer than this is written by its first and its last value
constexpr size_t LISTED_VALUES_CAP = 12;
// Two steps or two band heights this close, relative to their size, are one
constexpr double EVEN_TOLERANCE = 1e-9;
// The number of newest runs shown before the More row
constexpr size_t RUNS_BEFORE_MORE = 2;

// The five keys every test turns off, in the order their row lists them
constexpr const char *OFF_KEYS[] = {"spiral_vase", "wipe_tower", "ooze_prevention", "complete_objects", "raft_layers"};

// The nine speeds the engine sets to a speed of the test's own when the profile leaves them automatic
constexpr const char *AUTOMATIC_SPEEDS[] = {
    "perimeter_speed", "external_perimeter_speed", "small_perimeter_speed",
    "infill_speed",    "solid_infill_speed",       "top_solid_infill_speed",
    "bridge_speed",    "support_material_speed",   "support_material_interface_speed"};

// The three settings a flow test sets from each band's flow, in the order Set by this test lists them
constexpr const char *FLOW_BAND_KEYS[] = {"layer_height", "external_perimeter_extrusion_width", "perimeter_speed"};
// The wall settings the engine sets to 100% on a flow test's objects, which the recipe may not name
constexpr const char *FLOW_FULL_KEYS[] = {"print_flow_ratio", "external_perimeter_speed", "small_perimeter_speed"};

// The filament's flow limit and its high-flow twin, which a test sets to the same value. Only the first gets a row,
// because it is the key the filament's page shows
constexpr std::string_view FLOW_LIMIT_KEY = "filament_max_volumetric_flow";
constexpr std::string_view FLOW_LIMIT_TWIN = "filament_max_volumetric_flow_high_flow";

// Marks where the names that are links go while a sentence is filled. No recipe string, setting name or value contains
// a control character.
constexpr char LINK_MARK = '\x1f';

// The action of a nozzle temperature sweep, and the printer key such a test needs set at its tool
constexpr std::string_view NOZZLE_TEMPERATURE_ACTION = "nozzle_temperature";
constexpr const char *MAX_TEMPERATURE_KEY = "nozzle_temperature_max";

// The action of a sweep by cell that sets the pressure advance. Its Requirement row keeps the ordinary switch's id
// whichever of the two switches it asks for, and the field bound to the ordinary value shows the pair's value as its
// hint
constexpr std::string_view PRESSURE_ADVANCE_ACTION = "pressure_advance";
constexpr const char *PRESSURE_ADVANCE_REQUIREMENT = "req:filament_enable_pressure_advance";
constexpr std::string_view PRESSURE_ADVANCE_KEY = "filament_pressure_advance";
constexpr std::string_view HIGH_FLOW_PRESSURE_ADVANCE_KEY = "filament_pressure_advance_high_flow";
// The switches of the two values, each named in a sentence by the value it turns on
constexpr std::string_view PRESSURE_ADVANCE_SWITCH_KEY = "filament_enable_pressure_advance";
constexpr std::string_view HIGH_FLOW_PRESSURE_ADVANCE_SWITCH_KEY = "filament_enable_pressure_advance_high_flow";

// The printer setting that chooses the variant of a recipe whose variants are direct and bowden, read at the test's
// extruder
constexpr const char *EXTRUDER_TYPE_KEY = "extruder_type";

// The setting the engine writes for the test's objects where the recipe sets a wall acceleration and the profile has
// no Default acceleration
constexpr const char *DEFAULT_ACCELERATION_KEY = "default_acceleration";

// The perimeter speed, whose label Perimeters is also the label of the perimeter count. Where a result goes into it,
// the sentence names it in its own words, so that the label alone is not read as the count.
constexpr const char *PERIMETER_SPEED_KEY = "perimeter_speed";

// A retraction test's settings: the switch it does not use, the field where RepRapFirmware's M207 command is entered,
// and the filament's two overrides its results go in
constexpr const char *FIRMWARE_RETRACTION_KEY = "use_firmware_retraction";
constexpr const char *M207_KEY = "machine_rrf_m207";
constexpr const char *FILAMENT_LENGTH_KEY = "filament_retract_length";
constexpr const char *FILAMENT_SPEED_KEY = "filament_retract_speed";

// Keys whose label says nothing on its own, so that their name has their group in front of it although no other row
// carries the label
constexpr const char *GROUPED_KEYS[] = {"default_acceleration"};

// Joins a group to a label in a setting's name, the way a menu path is written. It is not translated: menu paths keep
// it in every language
constexpr const char *PATH_SEPARATOR = " > ";

// The most error notifications a test shows at once, for the first issues of its notice
constexpr size_t ERROR_LINES_SHOWN = 3;

template<size_t N>
bool listed_in(const char *const (&list)[N], std::string_view key)
{
    return std::any_of(std::begin(list), std::end(list), [key](const char *entry) { return key == entry; });
}

// The arguments put into the sentence in one pass, so that a placeholder inside an argument is never read. Never
// throws: a placeholder no argument fills stays empty.
std::string put_in(const std::string &sentence, const std::vector<std::string> &args)
{
    boost::format message;
    message.exceptions(boost::io::no_error_bits);
    message.parse(sentence);
    for (const std::string &arg : args)
        message % arg;
    return message.str();
}

// The texts as one list on a line, the way the interface language writes a list ("a, b, c" in English). It is made
// with the translated list of two, whose first place takes one text and whose second takes one text or the rest.
std::string list_of(const std::vector<std::string> &texts)
{
    std::string list;
    for (size_t i = texts.size(); i > 0; --i)
        list = i == texts.size() ? texts[i - 1] : put_in(_u8L("%1%, %2%"), {texts[i - 1], list});
    return list;
}

CalibrationRow make_row(CalibrationRowKind kind, CalibrationSection section, std::string id)
{
    CalibrationRow row;
    row.kind = kind;
    row.section = section;
    row.id = std::move(id);
    return row;
}

void add_text(CalibrationRow &row, std::string text)
{
    if (!text.empty())
        row.parts.push_back({std::move(text), -1});
}

CalibrationRow text_row(CalibrationRowKind kind, CalibrationSection section, std::string id, std::string text)
{
    CalibrationRow row = make_row(kind, section, std::move(id));
    add_text(row, std::move(text));
    return row;
}

// ---- the settings a line refers to

// The untranslated name of a definition's key: its full label, or its label when it has no full label
const std::string &definition_name(const ConfigOptionDef &def)
{
    return def.full_label.empty() ? def.label : def.full_label;
}

// How many keys of the row specification carry each name, each key counted once
const std::map<std::string, size_t> &keys_per_name()
{
    static const std::map<std::string, size_t> counts = []
    {
        std::map<std::string, size_t> out;
        std::set<std::string> seen;
        for (const SettingRow &row : setting_rows())
        {
            if (row.key == nullptr || !seen.insert(row.key).second)
                continue;
            if (const ConfigOptionDef *def = print_config_def.get(row.key))
                ++out[definition_name(*def)];
        }
        return out;
    }();
    return counts;
}

// The preset whose tab shows the key: the one in the row specification, else the one the list of print keys has for it,
// else the print preset
CalibrationPreset preset_of(const std::string &key)
{
    if (const SettingRow *row = find_setting_row(key))
    {
        if ((row->presets & SettingPresetPrint) != 0)
            return CalibrationPreset::Print;
        if ((row->presets & SettingPresetFilament) != 0)
            return CalibrationPreset::Filament;
        if ((row->presets & SettingPresetPrinter) != 0)
            return CalibrationPreset::Printer;
    }
    for (const CalibrationPrintKey &entry : calibration_print_keys())
        if (key == entry.key)
            return entry.preset;
    return CalibrationPreset::Print;
}

// True for a printer key with one value for each extruder. A machine limit's two columns, Normal and Stealth, are two
// values of one setting and not one value for each extruder.
bool printer_key_by_extruder(const std::string &key)
{
    const std::vector<std::string> &keys = print_config_def.extruder_option_keys();
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// True for a key with one value per extruder: a filament key, or a printer key of each extruder
bool read_by_extruder(const std::string &key)
{
    const CalibrationPreset preset = preset_of(key);
    if (preset == CalibrationPreset::Filament)
        return true;
    return preset == CalibrationPreset::Printer && printer_key_by_extruder(key);
}

// True where a line may link the setting: nothing is linked at an extruder the printer does not have
bool linked_at(const CalibrationRowLink &link, bool extruder_present)
{
    return extruder_present || !read_by_extruder(link.key);
}

// A link to the key's field: a filament key and a printer key of one extruder at the test's tool
CalibrationRowLink link_to(const std::string &key, int tool)
{
    CalibrationRowLink link;
    link.key = key;
    link.preset = preset_of(key);
    link.extruder = read_by_extruder(key) ? tool : -1;
    return link;
}

std::string tab_name(CalibrationPreset preset)
{
    switch (preset)
    {
    case CalibrationPreset::Filament:
        return _u8L("Filament Settings");
    case CalibrationPreset::Printer:
        return _u8L("Printer Settings");
    case CalibrationPreset::Print:
        break;
    }
    return _u8L("Print Settings");
}

using NamedLink = std::pair<std::string, CalibrationRowLink>;

// Builds the row's line from a sentence in which %1%, %2% and so on each mark the place of one setting, shown as a part
// that links to it. With plain texts, those fill the first placeholders, in order, and the settings the ones after
// them. A translation that lost a placeholder still shows that setting, after its text.
void put_each_link(CalibrationRow &row, const std::string &sentence, const std::vector<NamedLink> &named,
                   const std::vector<std::string> &plain = {})
{
    const size_t first = row.links.size();
    std::vector<std::string> args = plain;
    for (size_t i = 0; i < named.size(); ++i)
    {
        row.links.push_back(named[i].second);
        // The mark and the setting's place in the list
        args.push_back(std::string{LINK_MARK, char('0' + i)});
    }
    const std::string text = put_in(sentence, args);
    std::vector<bool> placed(named.size(), false);
    size_t from = 0;
    for (size_t mark = text.find(LINK_MARK); mark != std::string::npos; mark = text.find(LINK_MARK, from))
    {
        add_text(row, text.substr(from, mark - from));
        from = std::min(mark + 2, text.size());
        const size_t i = mark + 1 < text.size() ? size_t(text[mark + 1] - '0') : named.size();
        if (i >= named.size())
            continue;
        row.parts.push_back({named[i].first, int(first + i)});
        placed[i] = true;
    }
    add_text(row, text.substr(from));
    for (size_t i = 0; i < named.size(); ++i)
        if (!placed[i])
        {
            add_text(row, " ");
            row.parts.push_back({named[i].first, int(first + i)});
        }
}

// Builds the row's line from a sentence whose placeholder number place, counted from 1, is replaced by the named
// settings. Each name is a link to its setting, and the names are joined the way the interface language writes a
// list. The other placeholders are replaced by the plain texts, in order. If a translation has lost that placeholder,
// the settings are still named after its text.
void put_links_at(CalibrationRow &row, const std::string &sentence, size_t place, const std::vector<NamedLink> &named,
                  const std::vector<std::string> &plain)
{
    std::vector<std::string> args = plain;
    args.insert(args.begin() + std::ptrdiff_t(std::min(std::max(place, size_t(1)) - 1, args.size())),
                std::string(1, LINK_MARK));
    const std::string text = put_in(sentence, args);
    const size_t mark = text.find(LINK_MARK);
    add_text(row, text.substr(0, mark));
    if (mark == std::string::npos && !named.empty())
        add_text(row, " ");
    // The list as a sentence of the names' placeholders, so that each name is a link where the list puts it
    std::vector<std::string> places;
    for (size_t i = 1; i <= named.size(); ++i)
        places.push_back("%" + std::to_string(i) + "%");
    put_each_link(row, list_of(places), named);
    if (mark != std::string::npos)
    {
        std::string rest = text.substr(mark + 1);
        rest.erase(std::remove(rest.begin(), rest.end(), LINK_MARK), rest.end());
        add_text(row, std::move(rest));
    }
}

// The same with the names at %1%
void put_links(CalibrationRow &row, const std::string &sentence, const std::vector<NamedLink> &named,
               const std::vector<std::string> &plain = {})
{
    put_links_at(row, sentence, 1, named, plain);
}

// Builds the row's line from a sentence whose placeholder number place, counted from 1, names one setting, which is a
// link wherever that placeholder stands, and whose other placeholders take the plain texts, in order. A translation
// that lost the placeholder still shows the setting, after its text.
void put_link_each_place(CalibrationRow &row, const std::string &sentence, size_t place, const NamedLink &named,
                         const std::vector<std::string> &plain)
{
    std::vector<std::string> args = plain;
    args.insert(args.begin() + std::ptrdiff_t(std::min(std::max(place, size_t(1)) - 1, args.size())),
                std::string(1, LINK_MARK));
    const std::string text = put_in(sentence, args);
    row.links.push_back(named.second);
    const int index = int(row.links.size()) - 1;
    bool placed = false;
    size_t from = 0;
    for (size_t mark = text.find(LINK_MARK); mark != std::string::npos; mark = text.find(LINK_MARK, from))
    {
        add_text(row, text.substr(from, mark - from));
        row.parts.push_back({named.first, index});
        placed = true;
        from = mark + 1;
    }
    add_text(row, text.substr(from));
    if (!placed)
    {
        add_text(row, " ");
        row.parts.push_back({named.first, index});
    }
}

// A setting's value in the presets as the configuration writes it, at the test's tool for a key with one value per
// extruder; empty when the presets do not have it
std::optional<std::string> preset_value_at(const DynamicPrintConfig &presets, const std::string &key, int tool)
{
    const ConfigOption *option = presets.option(key);
    if (option == nullptr || option->is_nil())
        return std::nullopt;
    if (const auto *vector = dynamic_cast<const ConfigOptionVectorBase *>(option))
    {
        // A vector shorter than the number of extruders uses its first value for the others
        const std::vector<std::string> values = vector->vserialize();
        if (values.empty())
            return std::nullopt;
        return tool >= 0 && size_t(tool) < values.size() ? values[size_t(tool)] : values.front();
    }
    return option->serialize();
}

// A setting's value in the presets as its field shows it, at the test's tool for a key with one value per extruder,
// with its unit unless the value ends in a percent sign; empty when the presets do not have it
std::string preset_value_text(const DynamicPrintConfig &presets, const std::string &key, int tool)
{
    const std::optional<std::string> at_tool = preset_value_at(presets, key, tool);
    if (!at_tool)
        return std::string();
    std::string value = *at_tool;
    const ConfigOptionDef *def = print_config_def.get(key);
    if (def != nullptr && !def->sidetext.empty() && (value.empty() || value.back() != '%'))
        value += " " + I18N::translate(def->sidetext);
    return value;
}

// Puts the sentence into the row with the setting's name in it as a link to that setting. The name is the setting's
// label as the sentences of the causes write it. A translation that lost the name still shows it, after its text.
void put_named_link(CalibrationRow &row, const std::string &text, const CalibrationRowLink &link)
{
    const ConfigOptionDef *def = print_config_def.get(link.key);
    const std::string name = def == nullptr || definition_name(*def).empty() ? link.key
                                                                             : I18N::translate(definition_name(*def));
    row.links.push_back(link);
    const int index = int(row.links.size()) - 1;
    const size_t at = text.find(name);
    if (at == std::string::npos)
    {
        add_text(row, text);
        add_text(row, " ");
        row.parts.push_back({name, index});
        return;
    }
    add_text(row, text.substr(0, at));
    row.parts.push_back({name, index});
    add_text(row, text.substr(at + name.size()));
}

// Puts the sentence into the row cut at the spans of the settings it names, which calibration_reason_text gives in the
// order the names stand: each span is a link to its setting at the test's tool, and the text between them is plain
void put_named_spans(CalibrationRow &row, const std::string &text, const std::vector<CalibrationNamedSetting> &named,
                     int tool)
{
    size_t from = 0;
    for (const CalibrationNamedSetting &span : named)
    {
        add_text(row, text.substr(from, span.at - from));
        row.links.push_back(link_to(span.key, tool));
        row.parts.push_back({text.substr(span.at, span.size), int(row.links.size()) - 1});
        from = span.at + span.size;
    }
    add_text(row, text.substr(from));
}

// The setting a cause refers to, when it refers to one that has a definition
std::optional<std::string> named_setting(const CalibrationCause &cause)
{
    namespace C = CalibrationCode;
    const std::string &code = cause.code;
    std::string key;
    if ((code == C::object_key_not_allowed || code == C::object_value_not_allowed || code == C::extruder_key ||
         code == C::print_override_not_allowed || code == C::print_override_value_not_allowed ||
         code == C::key_not_sweepable || code == C::print_override_not_in_force) &&
        !cause.args.empty())
        key = cause.args[0];
    else if (code == C::value_out_of_bounds && cause.args.size() >= 2 &&
             (cause.args[0] == "override" || cause.args[0] == "setting"))
        key = cause.args[1];
    // A band above the printer's maximum speed carries the limit's key third
    else if (code == C::speed_above_printer_maximum && cause.args.size() >= 3)
        key = cause.args[2];
    // A retraction length of 0 carries the key it was read from second, so the line links that field
    else if (code == C::retraction_length_not_set && cause.args.size() >= 2)
        key = cause.args[1];
    if (key.empty() || print_config_def.get(key) == nullptr)
        return std::nullopt;
    return key;
}

// The parameter whose value a cause refuses; none for a cause of anything else
std::optional<std::string> refused_parameter(const CalibrationCause &cause)
{
    if (cause.code == CalibrationCode::value_not_a_number && !cause.args.empty())
        return cause.args[0];
    if (cause.code == CalibrationCode::value_out_of_bounds && cause.args.size() >= 2 && cause.args[0] == "param")
        return cause.args[1];
    return std::nullopt;
}

// ---- the values of the bands

// The step between every two neighbouring values, where each value is one step above the one before it
std::optional<double> even_step(const std::vector<CalibrationBand> &bands)
{
    if (bands.size() < 2)
        return std::nullopt;
    const double step = bands[1].value - bands[0].value;
    if (!std::isfinite(step) || !(step > 0.))
        return std::nullopt;
    for (size_t k = 1; k < bands.size(); ++k)
        if (std::abs(bands[k].value - bands[k - 1].value - step) > EVEN_TOLERANCE * std::max(1., step))
            return std::nullopt;
    return step;
}

// The step between every two neighbouring numbers the bands show, each read back as a number in the C locale, where
// each is one step above the one before it. A shown text that is not a number gives no step.
std::optional<double> shown_step(const std::vector<CalibrationBand> &bands)
{
    if (bands.size() < 2)
        return std::nullopt;
    std::vector<double> shown;
    shown.reserve(bands.size());
    for (const CalibrationBand &band : bands)
    {
        double number = 0.;
        const char *end = band.shown.data() + band.shown.size();
        const auto read = fast_float::from_chars(band.shown.data(), end, number);
        if (band.shown.empty() || read.ec != std::errc() || read.ptr != end || !std::isfinite(number))
            return std::nullopt;
        shown.push_back(number);
    }
    const double step = shown[1] - shown[0];
    if (!std::isfinite(step) || !(step > 0.))
        return std::nullopt;
    for (size_t k = 1; k < shown.size(); ++k)
        if (std::abs(shown[k] - shown[k - 1] - step) > EVEN_TOLERANCE * std::max(1., step))
            return std::nullopt;
    return step;
}

// The step the line of values writes: from the numbers shown where the recipe works them out with an expression, and
// otherwise from the values themselves
std::optional<double> values_step(const std::vector<CalibrationBand> &bands, bool shown_by_expression)
{
    return shown_by_expression ? shown_step(bands) : even_step(bands);
}

// The height of each band but the last, where the values rise by one step and the bands are of one height
std::optional<double> even_height(const std::vector<CalibrationBand> &bands)
{
    if (bands.size() < 2 || !even_step(bands))
        return std::nullopt;
    const double height = bands[0].upper_mm - bands[0].lower_mm;
    if (!std::isfinite(height) || !(height > 0.))
        return std::nullopt;
    for (size_t k = 0; k + 1 < bands.size(); ++k)
        if (std::abs(bands[k].upper_mm - bands[k].lower_mm - height) > EVEN_TOLERANCE * std::max(1., height))
            return std::nullopt;
    return height;
}

// The values each as the print shows it, up to the cap; above it the first and the last with their count, and between
// them the step where one is given, and the band's height where that is given as well
std::string values_text(const std::vector<std::string> &shown, std::optional<double> step, std::optional<double> height)
{
    if (shown.size() <= LISTED_VALUES_CAP)
    {
        std::string text;
        for (const std::string &value : shown)
            text += (text.empty() ? "" : " ") + value;
        return text;
    }
    const std::string count = std::to_string(shown.size());
    if (step && height)
        // TRN: The values of a tower's bands. %1% is the first value, %2% the last, %3% how much each band adds, %4%
        // the height of one band in mm and %5% how many bands there are.
        return put_in(_u8L("%1% to %2% in steps of %3% every %4% mm (%5% in all)"),
                      {shown.front(), shown.back(), calibration_number_token(*step), calibration_number_token(*height),
                       count});
    if (step)
        // TRN: The values of a test's lines, groups or objects. %1% is the first value, %2% the last, %3% how much each
        // line, group or object adds and %4% how many there are.
        return put_in(_u8L("%1% to %2% in steps of %3% (%4% in all)"),
                      {shown.front(), shown.back(), calibration_number_token(*step), count});
    return put_in(_u8L("%1% to %2% (%3% in all)"), {shown.front(), shown.back(), count});
}

// The values of a tower's bands, which take the long form with the band's height. A band that is a number of layers
// has the height band_height gives where the values rise by one step, since a top the slicer moved onto a whole
// millimeter makes its bounds differ a little; every other tower's band height is read from its bounds.
std::string bands_text(const std::vector<CalibrationBand> &bands, double band_height, bool shown_by_expression)
{
    std::vector<std::string> shown;
    for (const CalibrationBand &band : bands)
        shown.push_back(band.shown);
    const std::optional<double> step = values_step(bands, shown_by_expression);
    const std::optional<double> height = band_height > 0. && step ? std::optional<double>(band_height)
                                                                  : even_height(bands);
    return values_text(shown, height ? step : std::nullopt, height);
}

// The values of a test's lines, groups or objects, which have no height: their long form goes by the values alone
std::string cells_text(const std::vector<CalibrationBand> &bands, bool shown_by_expression)
{
    std::vector<std::string> shown;
    for (const CalibrationBand &band : bands)
        shown.push_back(band.shown);
    return values_text(shown, values_step(bands, shown_by_expression), std::nullopt);
}

std::string run_bands_text(const std::vector<CalibrationRunBand> &bands)
{
    std::vector<std::string> shown;
    for (const CalibrationRunBand &band : bands)
        shown.push_back(band.shown);
    return values_text(shown, std::nullopt, std::nullopt);
}

// A run's number as a line writes it, in at least two digits
std::string run_number_text(uint64_t number)
{
    std::string digits = std::to_string(number);
    if (digits.size() < 2)
        digits.insert(0, 2 - digits.size(), '0');
    return digits;
}

// Reads a test's version as the reader does: three whole numbers joined by points, each of one to nine digits. Returns
// nothing for any other text.
std::optional<std::array<long long, 3>> three_numbers(const std::string &text)
{
    std::array<long long, 3> numbers{0, 0, 0};
    size_t part = 0;
    size_t digits = 0;
    for (const char c : text)
    {
        if (c == '.')
        {
            if (digits == 0 || ++part > 2)
                return std::nullopt;
            digits = 0;
        }
        else if (c >= '0' && c <= '9')
        {
            if (++digits > 9)
                return std::nullopt;
            numbers[part] = numbers[part] * 10 + (c - '0');
        }
        else
            return std::nullopt;
    }
    if (part != 2 || digits == 0)
        return std::nullopt;
    return numbers;
}

// ---- the rows

CalibrationRow title_row(const CalibrationRecipe &recipe, const CalibrationRowsContext &context)
{
    CalibrationRow row = text_row(CalibrationRowKind::Title, CalibrationSection::None, "title",
                                  calibration_display_title(recipe, context.language));
    row.summary = recipe.translated(recipe.summary, context.language);
    row.version_line = recipe.author.empty() ? put_in(_u8L("Version %1%"), {recipe.version})
                                             : put_in(_u8L("Version %1% by %2%"), {recipe.version, recipe.author});
    return row;
}

// How a test's values are laid out, which gives the words of the line of its values and of the place its value goes
enum class ValuesLayout
{
    Bands,   // a tower's bands, from the bottom up
    Lines,   // a drawn test's lines, from the front back
    Groups,  // a drawn test's groups, from the left to the right
    Objects, // a test's objects, one for each value, in no order on the bed
    Unknown  // a drawn pattern the rows have no words for
};

// A sweep by copy has objects. It is known by the sweep alone, so a test stopped before it built its objects keeps
// their words. The layout of a sweep by cell goes by the kind of its pattern, or, where the resolve stopped before it
// drew the pattern, by the pattern the recipe uses. Every other sweep has bands.
ValuesLayout layout_of(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    if (resolved.sweep == CalibrationSweep::SettingByCopy)
        return ValuesLayout::Objects;
    if (resolved.sweep != CalibrationSweep::Cells)
        return ValuesLayout::Bands;
    int pattern = -1;
    if (resolved.drawn)
    {
        switch (resolved.drawn->kind)
        {
        case DrawnPatternKind::Lines:
            return ValuesLayout::Lines;
        case DrawnPatternKind::Corners:
            return ValuesLayout::Groups;
        }
        pattern = int(resolved.drawn->kind);
    }
    else if (recipe.body.pattern == "pa_lines")
        return ValuesLayout::Lines;
    else if (recipe.body.pattern == "pa_pattern")
        return ValuesLayout::Groups;
    // A guard: every pattern the generator draws has words in the rows. pattern is -1 for a recipe's pattern name that
    // is not one of them
    DBG_COUNT_LOAD("CAL_ROW_PATTERN_UNKNOWN");
    dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_PATTERN_UNKNOWN pattern=%d", pattern);
    return ValuesLayout::Unknown;
}

// The two warnings of a retraction speed test, which stand under Before you slice and not under the title
bool is_retraction_warning(const std::string &code)
{
    return code == CalibrationCode::retraction_speed_not_reached ||
           code == CalibrationCode::retraction_speed_held_by_wipe;
}

// The line of the flows a speed sweep always shows, then a row for each warning of a speed sweep, of a drawn test or of
// a tower that works out its own size, in their order
void warning_rows(std::vector<CalibrationRow> &rows, const Calibration &calibration, const std::string &language)
{
    const CalibrationResolved &resolved = calibration.resolved();
    if (resolved.bands.empty())
        return;
    const std::string line = resolved.speed_sweep ? calibration_flow_line(resolved) : std::string();
    if (!line.empty())
        rows.push_back(text_row(CalibrationRowKind::Warning, CalibrationSection::None, "flow_line", line));
    for (const CalibrationCause &warning : calibration_flow_warnings(resolved))
    {
        if (is_retraction_warning(warning.code))
            continue;
        CalibrationRow row = make_row(CalibrationRowKind::Warning, CalibrationSection::None, warning.code);
        std::vector<CalibrationNamedSetting> named;
        const std::string text = calibration_reason_text(warning, &calibration.recipe(), language, named);
        if (warning.code == CalibrationCode::filament_flow_limit_unset)
        {
            // The note is of the filament's flow limit at the test's tool: its line links that field
            row.links.push_back(link_to(std::string(FLOW_LIMIT_KEY), resolved.extruder));
            row.parts.push_back({text, 0});
        }
        else if ((warning.code == CalibrationCode::wall_acceleration_limited ||
                  warning.code == CalibrationCode::wall_speed_limited) &&
                 !warning.args.empty() && print_config_def.get(warning.args.front()) != nullptr)
            // The limit of the printer's firmware that holds the walls back, by its label, links that setting
            put_named_link(row, text, link_to(warning.args.front(), resolved.extruder));
        else if (!named.empty())
            // A warning of a speed test links each setting it names where its name stands
            put_named_spans(row, text, named, resolved.extruder);
        else
            add_text(row, text);
        rows.push_back(std::move(row));
    }
}

// True for a test whose bands set the nozzle temperature
bool sweeps_nozzle_temperature(const CalibrationResolved &resolved)
{
    return resolved.sweep == CalibrationSweep::Action && resolved.swept == NOZZLE_TEMPERATURE_ACTION;
}

// True for a test that sweeps the pressure advance: by cell, or by height with a command in each band
bool sweeps_pressure_advance(const CalibrationResolved &resolved)
{
    return (resolved.sweep == CalibrationSweep::Cells || resolved.sweep == CalibrationSweep::Action) &&
           resolved.swept == PRESSURE_ADVANCE_ACTION;
}

// The row of the state a test sweeps; none where the test sweeps no state the table has
const CalibrationStateRow *swept_state(const CalibrationResolved &resolved)
{
    if (resolved.sweep != CalibrationSweep::State)
        return nullptr;
    const std::vector<CalibrationStateRow> &states = calibration_states();
    const auto state = std::find_if(states.begin(), states.end(),
                                    [&resolved](const CalibrationStateRow &row) { return resolved.swept == row.name; });
    return state == states.end() ? nullptr : &*state;
}

// The retraction a test holds where the printer's profile has Use firmware retraction on; none where it is off and on
// every other test
const CalibrationRetraction *firmware_retraction(const CalibrationResolved &resolved)
{
    return resolved.retraction && resolved.retraction->firmware_retraction ? &*resolved.retraction : nullptr;
}

// The switch Use firmware retraction, named in a sentence by what it turns on, as a link to it
NamedLink firmware_retraction_link(int tool)
{
    // TRN: Names the setting Use firmware retraction by what it turns on, inside a sentence such as "Firmware retraction
    // is enabled, but this test does not use it because each band needs a different retraction."
    return {_u8L("Firmware retraction"), link_to(FIRMWARE_RETRACTION_KEY, tool)};
}

// The perimeter speed named in a sentence by its own words, as a link to it. Its label, Perimeters, is also the label
// of the perimeter count.
NamedLink perimeter_speed_link(int tool)
{
    // TRN: Names the setting Perimeters under Print move speeds, as a link to it, inside the sentence "Take the value
    // the run shows for the band you chose and enter it as your perimeter speed."
    return {_u8L("perimeter speed"), link_to(PERIMETER_SPEED_KEY, tool)};
}

// A setting named in a sentence by its own label, translated, as a link to its field at the test's tool
NamedLink label_link(const std::string &key, int tool)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    if (def == nullptr || definition_name(*def).empty())
    {
        // A guard: every key a line of the window refers to has a definition with a label
        DBG_COUNT_LOAD("CAL_ROW_NAME_MISSING");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_NAME_MISSING key=%s", key.c_str());
        return {key, link_to(key, tool)};
    }
    return {I18N::translate(definition_name(*def)), link_to(key, tool)};
}

// True where the printer's profile has M207 (Retract) in use, as the resolver found it when it read the held length:
// the firmware has the field and How to apply limits is not Ignore
bool m207_in_use(const CalibrationRetraction &retraction)
{
    const CalibrationFirmwareMiss miss = retraction.length.miss;
    return miss != CalibrationFirmwareMiss::NotAsked && miss != CalibrationFirmwareMiss::NoField &&
           miss != CalibrationFirmwareMiss::LimitsIgnored;
}

// True where M207 (Retract) is in use but the value could not be read from it
bool m207_unread(CalibrationFirmwareMiss miss)
{
    switch (miss)
    {
    case CalibrationFirmwareMiss::FieldEmpty:
    case CalibrationFirmwareMiss::NotTheCommand:
    case CalibrationFirmwareMiss::OtherTool:
    case CalibrationFirmwareMiss::WordUnread:
    case CalibrationFirmwareMiss::LetterMissing:
    case CalibrationFirmwareMiss::OutOfRange:
        return true;
    case CalibrationFirmwareMiss::None:
    case CalibrationFirmwareMiss::NotAsked:
    case CalibrationFirmwareMiss::NoField:
    case CalibrationFirmwareMiss::LimitsIgnored:
    case CalibrationFirmwareMiss::LetterDefault:
        break;
    }
    return false;
}

// The printer's firmware as its profile has it; -1 where the presets do not say
int firmware_of(const DynamicPrintConfig &presets)
{
    const ConfigOption *flavor = presets.option("gcode_flavor");
    return flavor == nullptr || flavor->is_nil() ? -1 : flavor->getInt();
}

// True for a test whose bands each set an action of the table: by height with a command in each band, or by cell
bool sweeps_action(const CalibrationResolved &resolved)
{
    return resolved.sweep == CalibrationSweep::Action || resolved.sweep == CalibrationSweep::Cells;
}

// The row the printer's firmware writes the swept action with; none for a test that sweeps no action, and on a firmware
// that has no command for it
const CalibrationCommandRow *swept_row(const CalibrationResolved &resolved, const DynamicPrintConfig &presets)
{
    const int firmware = firmware_of(presets);
    if (!sweeps_action(resolved) || firmware < 0)
        return nullptr;
    return calibration_command_row(resolved.swept, GCodeFlavor(firmware));
}

// The name of the argument the recipe sets to each band's value; empty where it sets none
std::string swept_arg_name(const CalibrationRecipe &recipe)
{
    for (const CalibrationArg &arg : recipe.sweep.vary.args)
        if (arg.ref == "value")
            return arg.name;
    return std::string();
}

// The swept argument as the action declares it for every firmware, with what a run printed in a band; none for a test
// that sweeps no action of the table
const CalibrationActionArgDef *swept_action_arg(const Calibration &calibration)
{
    const CalibrationResolved &resolved = calibration.resolved();
    if (!sweeps_action(resolved))
        return nullptr;
    const std::string name = swept_arg_name(calibration.recipe());
    for (const CalibrationActionDef &action : calibration_actions())
        if (resolved.swept == action.name)
            for (const CalibrationActionArgDef &arg : action.args)
                if (name == arg.name)
                    return &arg;
    return nullptr;
}

// The swept argument on the printer's row, which says how a result is entered in the firmware and which settings of
// the printer's profile keep it; none where the printer's firmware has no row for the action
const CalibrationCommandArg *swept_command_arg(const Calibration &calibration, const DynamicPrintConfig &presets)
{
    const CalibrationCommandRow *row = swept_row(calibration.resolved(), presets);
    if (row == nullptr)
        return nullptr;
    const std::string name = swept_arg_name(calibration.recipe());
    for (const CalibrationCommandArg &arg : row->args)
        if (name == arg.name)
            return &arg;
    return nullptr;
}

// The entries of the file's by_flavor that list the printer's firmware, in the file's order, where there is more than
// one: each then names a build of its own, and the window offers the builds as Firmware cornering. None where the file
// lists the firmware once or not at all. The row and the note on the build in force both ask this function, so the
// note is never listed without the row.
std::vector<const CalibrationRecipeInForce *> firmware_builds(const Calibration &calibration,
                                                              const DynamicPrintConfig &presets)
{
    std::vector<const CalibrationRecipeInForce *> entries;
    const int firmware = firmware_of(presets);
    if (firmware < 0)
        return entries;
    for (const CalibrationRecipeInForce &entry : calibration.file().in_force)
        if (std::find(entry.flavors.begin(), entry.flavors.end(), GCodeFlavor(firmware)) != entry.flavors.end())
            entries.push_back(&entry);
    if (entries.size() < 2)
        entries.clear();
    return entries;
}

// The build of the file's copy the test was resolved with; empty where that copy names none, and where the test was
// resolved with no copy
std::string build_in_force(const Calibration &calibration)
{
    for (const CalibrationRecipeInForce &entry : calibration.file().in_force)
        if (entry.recipe == calibration.recipe_ptr())
            return entry.build;
    return std::string();
}

// The label of the Choice row that picks the firmware's build
std::string firmware_cornering_label()
{
    // TRN: The label of a field of a calibration test's window. It says whether the printer's firmware was built to
    // take corners with junction deviation or with classic jerk.
    return _u8L("Firmware cornering");
}

// A build as an option of Firmware cornering; empty for a build the window has no words for
std::string build_label(const std::string &build)
{
    if (build == "junction_deviation")
        // TRN: An option of the field Firmware cornering: the printer's firmware was built with junction deviation.
        return _u8L("Junction deviation");
    if (build == "classic_jerk")
        // TRN: An option of the field Firmware cornering: the printer's firmware was built with classic jerk.
        return _u8L("Classic jerk");
    return std::string();
}

// The note on how to pick the other build, where this one is in force; empty for a build the window has no words for
std::string build_note(const std::string &build)
{
    if (build == "junction_deviation")
        // TRN: Firmware cornering is the label of a field of the same window: use the same translation.
        return _u8L("If your firmware uses classic jerk, change Firmware cornering.");
    if (build == "classic_jerk")
        // TRN: Firmware cornering is the label of a field of the same window: use the same translation.
        return _u8L("If your firmware uses junction deviation, change Firmware cornering.");
    return std::string();
}

// Firmware cornering: one option for each build the file offers the printer's firmware, in the file's order, with the
// build in force chosen. A build the window has no words for is named by its id, and counted.
CalibrationRow build_row(const std::vector<const CalibrationRecipeInForce *> &builds, const std::string &in_force)
{
    CalibrationRow row = text_row(CalibrationRowKind::Choice, CalibrationSection::None, "build",
                                  firmware_cornering_label());
    for (const CalibrationRecipeInForce *entry : builds)
    {
        std::string label = build_label(entry->build);
        if (label.empty())
        {
            // A guard: the reader takes no build that has no words here
            DBG_COUNT_LOAD("CAL_ROW_NAME_MISSING");
            dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_NAME_MISSING key=%s", calibration_token(entry->build).c_str());
            label = entry->build;
        }
        row.options.push_back({entry->build, label});
    }
    row.value = in_force;
    return row;
}

// True where the filament's Retraction length override at the tool is set above 0, which opens the field of its
// Retraction speed override. A vector shorter than the number of extruders uses its first value for the others.
bool filament_length_set(const DynamicPrintConfig &presets, int tool)
{
    const ConfigOption *option = presets.option(FILAMENT_LENGTH_KEY);
    const auto *lengths = dynamic_cast<const ConfigOptionVectorBase *>(option);
    if (lengths == nullptr || lengths->empty())
        return false;
    const size_t at = tool >= 0 && size_t(tool) < lengths->size() ? size_t(tool) : 0;
    if (lengths->is_nil(at))
        return false;
    if (const auto *nullable = dynamic_cast<const ConfigOptionFloatsNullable *>(option))
        return nullable->get_at(at) > 0.;
    if (const auto *floats = dynamic_cast<const ConfigOptionFloats *>(option))
        return floats->get_at(at) > 0.;
    return false;
}

bool is_maximum_unset(const CalibrationNoticeLine &line)
{
    return line.cause.code == CalibrationCode::max_nozzle_temperature_not_set;
}

bool is_not_enabled(const CalibrationNoticeLine &line)
{
    return line.cause.code == CalibrationCode::pressure_advance_not_enabled;
}

// The Requirement row the window lists: the cause whose line is the row's state, and the setting the row's sentence
// names and links while it is unmet
struct ListedRequirement
{
    std::string code;
    CalibrationRowLink link;
};

// No row is listed where no requirement is asked for. A nozzle temperature sweep's row links the maximum at the
// test's extruder. A pressure advance test's row is listed only where pair is given, which the rows do only at an
// extruder the printer has, and it links the switch the check's line asks for, where the line names a setting that
// exists, and otherwise the pair's switch.
std::optional<ListedRequirement> listed_requirement(const Calibration &calibration,
                                                    const CalibrationPressureAdvancePair *pair,
                                                    const std::vector<CalibrationNoticeLine> &notice)
{
    if (!calibration_requirements_asked(calibration))
        return std::nullopt;
    const CalibrationResolved &resolved = calibration.resolved();
    const int tool = resolved.extruder;
    if (sweeps_nozzle_temperature(resolved))
        return ListedRequirement{CalibrationCode::max_nozzle_temperature_not_set,
                                 CalibrationRowLink{MAX_TEMPERATURE_KEY, CalibrationPreset::Printer, tool}};
    if (pair == nullptr)
        return std::nullopt;
    std::string key = pair->switch_key;
    // The check's line carries the key of the switch it asks for second
    const auto line = std::find_if(notice.begin(), notice.end(), is_not_enabled);
    if (line != notice.end() && line->cause.args.size() > 1 && print_config_def.get(line->cause.args[1]) != nullptr)
        key = line->cause.args[1];
    return ListedRequirement{CalibrationCode::pressure_advance_not_enabled, link_to(key, tool)};
}

// A field's parameter: a number, an integer or a boolean of the recipe
bool has_field(const CalibrationParam &param)
{
    return param.type == CalibrationParamType::Number || param.type == CalibrationParamType::Integer ||
           param.type == CalibrationParamType::Boolean;
}

// The ids of the parameters that get a field: a number, an integer or a boolean of the recipe, on a speed sweep the
// two flow fields, and last Rotation on every test
std::vector<std::string> field_ids(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    std::vector<std::string> ids;
    for (const CalibrationParam &param : recipe.params)
        if (has_field(param))
            ids.push_back(param.id);
    if (resolved.speed_sweep)
        ids.insert(ids.end(), {"flow_limit", "flow_floor"});
    ids.push_back(ROTATION_ID);
    return ids;
}

// Which lines of a notice only say what follows from another line's cause, so that fixing that cause fixes them too:
// the line of objects_missing where another line is body_does_not_fit_bed or body_taller_than_printer, and a line
// with no cause, which is the print's own sentence, where the first bed's print holds no object and another line has
// a cause. The Notice rows and the error notifications leave out the same lines.
struct FollowOnLines
{
    bool body_refused = false; // a line says the test is too big or too tall for the printer
    bool caused = false;       // a line has a cause
    bool first_bed_empty = false;

    bool follows(const CalibrationNoticeLine &line) const
    {
        const std::string &code = line.cause.code;
        return (code == CalibrationCode::objects_missing && body_refused) ||
               (code.empty() && first_bed_empty && caused);
    }
};

// The rule decided against these lines of a notice
FollowOnLines follow_on_lines(const std::vector<const CalibrationNoticeLine *> &lines, bool first_bed_empty)
{
    FollowOnLines rule;
    rule.first_bed_empty = first_bed_empty;
    for (const CalibrationNoticeLine *line : lines)
    {
        const std::string &code = line->cause.code;
        rule.body_refused = rule.body_refused || code == CalibrationCode::body_does_not_fit_bed ||
                            code == CalibrationCode::body_taller_than_printer;
        rule.caused = rule.caused || !code.empty();
    }
    return rule;
}

// Each line of the notice: a line that only follows from another line's cause is left out; a parameter's value refused
// is that field's problem; a line of the cause of the Requirement row the window lists is that row's state; every other
// line, and a line of a parameter with no field, a Notice row in the order given. requirement is that row, or none
// where no Requirement row is listed. first_bed_empty is true where the first bed's print holds no object.
void notice_rows(std::vector<CalibrationRow> &rows, const std::vector<CalibrationNoticeLine> &notice,
                 const std::vector<std::string> &fields, const std::optional<ListedRequirement> &requirement, int tool,
                 bool first_bed_empty, std::map<std::string, std::string> &problems)
{
    // The rule is decided against the lines that have a sentence, as the error notifications decide it
    std::vector<const CalibrationNoticeLine *> said;
    for (const CalibrationNoticeLine &line : notice)
        if (!line.text.empty())
            said.push_back(&line);
    const FollowOnLines follow_on = follow_on_lines(said, first_bed_empty);

    size_t shown = 0;
    for (const CalibrationNoticeLine &line : notice)
    {
        // One issue, one Notice row: fixing the cause the line follows from fixes it as well
        if (follow_on.follows(line))
            continue;
        if (requirement && line.cause.code == requirement->code)
            continue;
        const std::optional<std::string> parameter = refused_parameter(line.cause);
        if (parameter && std::find(fields.begin(), fields.end(), *parameter) != fields.end())
        {
            std::string &problem = problems[*parameter];
            problem += (problem.empty() ? "" : " ") + line.text;
            continue;
        }
        CalibrationRow row = make_row(CalibrationRowKind::Notice, CalibrationSection::None,
                                      "notice:" + std::to_string(++shown));
        if (const std::optional<std::string> key = named_setting(line.cause))
        {
            row.links.push_back(link_to(*key, tool));
            row.parts.push_back({line.text, 0});
        }
        else
            add_text(row, line.text);
        rows.push_back(std::move(row));
    }
}

size_t extruder_count(const DynamicPrintConfig &presets)
{
    const auto *nozzles = dynamic_cast<const ConfigOptionVectorBase *>(presets.option("nozzle_diameter"));
    return nozzles == nullptr ? 0 : nozzles->size();
}

// True where the printer has the test's extruder, as the Extruder row reads it
bool has_extruder(const DynamicPrintConfig &presets, int tool)
{
    return tool >= 0 && size_t(tool) < extruder_count(presets);
}

// The pair the user edits on a test that sweeps the pressure advance, at the test's extruder; none for any other
// test, and none at an extruder the printer does not have, where nothing is read
std::optional<CalibrationPressureAdvancePair> edited_pair(const CalibrationResolved &resolved,
                                                          const DynamicPrintConfig &presets, bool extruder_present)
{
    if (!sweeps_pressure_advance(resolved) || !extruder_present)
        return std::nullopt;
    return calibration_pressure_advance_pair(presets, resolved.extruder);
}

CalibrationRow extruder_row(size_t extruders, int tool)
{
    CalibrationRow row = text_row(CalibrationRowKind::Choice, CalibrationSection::None, "extruder", _u8L("Extruder"));
    for (size_t i = 1; i <= extruders; ++i)
        row.options.push_back({std::to_string(i), put_in(_u8L("Extruder %1%"), {std::to_string(i)})});
    // The tool counted from 1, which matches none of the options while the printer does not have it
    row.value = std::to_string(static_cast<long long>(tool) + 1);
    return row;
}

const CalibrationParamValue *value_of(const std::vector<CalibrationParamValue> &params, const std::string &id)
{
    for (const CalibrationParamValue &param : params)
        if (param.id == id)
            return &param;
    return nullptr;
}

const CalibrationParamValue *edited_value_of(const std::vector<CalibrationParamValue> &params, const std::string &id)
{
    for (const CalibrationParamValue &param : params)
        if (param.edited && param.id == id)
            return &param;
    return nullptr;
}

std::string value_text(const CalibrationParamValue &param)
{
    return param.text.empty() ? calibration_number_token(param.value) : param.text;
}

// A field's value, state and problem: the value in force where the resolver reached the parameter, else the one
// committed, else the recipe's default where it is a number; a commit the plate has not taken yet over all three
void field_value(CalibrationRow &row, const std::string &id, const Calibration &calibration,
                 const CalibrationRowsContext &context, const std::map<std::string, std::string> &problems,
                 const std::optional<CalibrationNumber> &default_value)
{
    bool edited = false;
    if (const CalibrationParamValue *in_force = value_of(calibration.resolved().params, id))
    {
        row.value = value_text(*in_force);
        edited = in_force->edited;
    }
    else if (const CalibrationParamValue *committed = edited_value_of(calibration.committed().params, id))
    {
        row.value = value_text(*committed);
        edited = true;
    }
    else if (default_value && !default_value->is_expression())
        row.value = calibration_number_token(default_value->literal);

    row.status = edited ? CalibrationFieldStatus::Edited : CalibrationFieldStatus::Default;
    // A value the user typed is refused; a default out of its bounds stays the default and says why it is refused
    if (const auto problem = problems.find(id); problem != problems.end())
    {
        if (edited)
            row.status = CalibrationFieldStatus::Refused;
        row.problem = problem->second;
    }
    if (context.held)
        if (const CalibrationParamValue *held = edited_value_of(context.held->params, id))
        {
            // The model's calibration still has the previous value until the plate applies this commit, so the field
            // shows what the user committed
            row.value = value_text(*held);
            row.status = CalibrationFieldStatus::Edited;
            row.problem.clear();
        }
}

// A field. Its hint is the bound setting's value in the presets, none at an extruder the printer does not have for a
// setting read by extruder, and on a pressure advance test, where pair is given, the pair's value for the field bound
// to the ordinary pressure advance
CalibrationRow parameter_row(const CalibrationParam &param, const Calibration &calibration,
                             const DynamicPrintConfig &presets, const CalibrationRowsContext &context,
                             const std::map<std::string, std::string> &problems,
                             const CalibrationPressureAdvancePair *pair, bool extruder_present)
{
    const CalibrationRecipe &recipe = calibration.recipe();
    const std::string &language = context.language;
    const ConfigOptionDef *bound = param.bind.empty() ? nullptr : print_config_def.get(param.bind);
    const std::string label = !param.label.empty()  ? recipe.translated(param.label, language)
                              : !param.bind.empty() ? calibration_setting_name(param.bind)
                                                    : param.id;
    // A box: its label, its value of 1 or 0 and its state as a number's field has them, and nothing else
    if (param.type == CalibrationParamType::Boolean)
    {
        CalibrationRow row = text_row(CalibrationRowKind::Switch, CalibrationSection::None, "param:" + param.id, label);
        field_value(row, param.id, calibration, context, problems, param.default_value);
        return row;
    }
    CalibrationRow row = text_row(CalibrationRowKind::Number, CalibrationSection::None, "param:" + param.id, label);
    if (!param.unit.empty())
        row.unit = recipe.translated(param.unit, language);
    else if (bound != nullptr && !bound->sidetext.empty())
        row.unit = I18N::translate(bound->sidetext);
    if (bound != nullptr)
    {
        if (!bound->tooltip.empty())
            row.tooltip = I18N::translate(bound->tooltip);
        std::string now;
        if (pair != nullptr && param.bind == PRESSURE_ADVANCE_KEY)
            now = pair->value;
        else if (extruder_present || !read_by_extruder(param.bind))
            now = preset_value_text(presets, param.bind, calibration.resolved().extruder);
        if (!now.empty())
            // TRN: %1% is the name of a settings tab (Print Settings, Filament Settings, Printer Settings), %2% a value
            // with its unit.
            row.hint = put_in(_u8L("Your current %1% are set to %2%."), {tab_name(preset_of(param.bind)), now});
    }
    row.whole = param.type == CalibrationParamType::Integer;
    row.step = param.step;
    if (!row.step && row.whole)
        row.step = 1.;
    // Where a step stops: those of the resolver's bounds on the value that are known without evaluating an expression
    const CalibrationParamStops stops = calibration_param_stops(param);
    row.lowest = stops.lowest;
    row.highest = stops.highest;
    field_value(row, param.id, calibration, context, problems, param.default_value);
    return row;
}

// Max flow, or under it Min flow: fields of the application's own on a speed sweep, bound to no setting
CalibrationRow flow_row(bool max_flow, const Calibration &calibration, const CalibrationRowsContext &context,
                        const std::map<std::string, std::string> &problems)
{
    const std::string id = max_flow ? "flow_limit" : "flow_floor";
    CalibrationRow row = text_row(CalibrationRowKind::Number, CalibrationSection::None, "param:" + id,
                                  max_flow ? _u8L("Max flow") : _u8L("Min flow"));
    row.unit = _u8L("mm³/s");
    if (max_flow)
    {
        row.hint = _u8L("Bands above this flow get a warning.");
        row.tooltip = _u8L(
            "Warns when a band prints above this flow. It does not change the print. By default this "
            "is your filament's Max volumetric flow, or just above the fastest band if that is not set.");
        row.lowest = MAX_FLOW_LOWEST;
        row.highest = MAX_FLOW_HIGHEST;
    }
    else
    {
        row.hint = _u8L("Bands below this flow get a warning.");
        row.tooltip = _u8L("Warns when a band prints below this flow. It does not change the print. Set it to 0 to "
                           "turn the warning off.");
        row.lowest = MIN_FLOW_LOWEST;
        row.highest = MIN_FLOW_HIGHEST;
    }
    row.step = FLOW_FIELD_STEP;
    field_value(row, id, calibration, context, problems, std::nullopt);
    return row;
}

// Rotation, the last field of every test: the application's own, bound to no setting, in degrees with decimals. It
// shows 0 where the resolver stopped before reading it. A test of several objects turns each one in place.
CalibrationRow rotation_row(const Calibration &calibration, const CalibrationRowsContext &context,
                            const std::map<std::string, std::string> &problems)
{
    CalibrationRow row = text_row(CalibrationRowKind::Number, CalibrationSection::None,
                                  std::string("param:") + ROTATION_ID, _u8L("Rotation"));
    row.unit = _u8L("°");
    row.tooltip = calibration.resolved().sweep == CalibrationSweep::SettingByCopy
                      ? _u8L("Rotates each object in place on the bed. A positive angle rotates them counterclockwise "
                             "as seen from above.")
                      : _u8L("Rotates the object on the bed. A positive angle rotates it counterclockwise as seen "
                             "from above.");
    row.step = CAL_ROTATION_STEP_DEG;
    row.lowest = CAL_ROTATION_LOWEST_DEG;
    row.highest = CAL_ROTATION_HIGHEST_DEG;
    field_value(row, ROTATION_ID, calibration, context, problems, CalibrationNumber());
    return row;
}

// True when no field of the window shows the number of bands: the recipe's values are missing or a list, or their count
// is not the id of a number or integer parameter
bool count_has_no_field(const CalibrationRecipe &recipe)
{
    const std::optional<CalibrationValues> &values = recipe.sweep.values;
    if (!values || values->is_list)
        return true;
    const std::string &count = values->count.text;
    return std::none_of(recipe.params.begin(), recipe.params.end(),
                        [&count](const CalibrationParam &param)
                        {
                            return param.id == count && (param.type == CalibrationParamType::Number ||
                                                         param.type == CalibrationParamType::Integer);
                        });
}

// The line of the test's values, labelled by their layout; a pattern with no words of its own shows the values alone.
// The labels that name a direction on the bed say, on a turned test, that it is the direction before the turn.
CalibrationRow derived_row(const CalibrationRecipe &recipe, const CalibrationResolved &resolved, ValuesLayout layout)
{
    const bool turned = resolved.rotation != 0.;
    std::string label;
    switch (layout)
    {
    case ValuesLayout::Bands:
        label = _u8L("Bands from bottom to top:");
        break;
    case ValuesLayout::Lines:
        if (turned)
            // TRN: The label in front of the values of a test that its Rotation field turns on the bed. The lines run
            // from front to back as the test is laid out before it is turned.
            label = _u8L("Lines from front to back before rotation:");
        else
            label = _u8L("Lines from front to back:");
        break;
    case ValuesLayout::Groups:
        if (turned)
            // TRN: The label in front of the values of a test that its Rotation field turns on the bed. The groups run
            // from left to right as the test is laid out before it is turned.
            label = _u8L("Groups from left to right before rotation:");
        else
            label = _u8L("Groups from left to right:");
        break;
    case ValuesLayout::Objects:
        label = _u8L("One object for each value:");
        break;
    case ValuesLayout::Unknown:
        break;
    }
    if (resolved.bands.empty())
        return text_row(CalibrationRowKind::Derived, CalibrationSection::None, "derived", label);
    // Only a tower's bands have a height, so lines, groups and objects write their long form by their values alone.
    // Numbers an expression works out take their step from what they show.
    const bool shown_by_expression = recipe.sweep.display && recipe.sweep.display->expr;
    std::string values = layout == ValuesLayout::Bands
                             ? bands_text(resolved.bands, resolved.band_height, shown_by_expression)
                             : cells_text(resolved.bands, shown_by_expression);
    // The listed values end with their count when no field shows it; the longer forms always include it
    if (resolved.bands.size() <= LISTED_VALUES_CAP && count_has_no_field(recipe))
        values = put_in(_u8L("%1% (%2% in all)"), {values, std::to_string(resolved.bands.size())});
    return text_row(CalibrationRowKind::Derived, CalibrationSection::None, "derived",
                    label.empty() ? values : label + " " + values);
}

// The Requirement row of a nozzle temperature sweep: the maximum at the test's tool, with its name linking to the key
// on the printer's page for that extruder, which listed_requirement gives as link. It is unmet when the notice
// contains the check's line that the maximum is not set, or when the presets leave it at 0 or do not have it, as the
// check reads it
CalibrationRow requirement_row(const DynamicPrintConfig &presets, const CalibrationRowsContext &context,
                               const CalibrationRowLink &link, int tool)
{
    CalibrationRow row = make_row(CalibrationRowKind::Requirement, CalibrationSection::BeforeYouSlice,
                                  std::string("req:") + MAX_TEMPERATURE_KEY);
    const std::string maximum = preset_value_at(presets, MAX_TEMPERATURE_KEY, tool).value_or(std::string());
    const double set_to = std::strtod(maximum.c_str(), nullptr);
    row.unmet = std::any_of(context.notice.begin(), context.notice.end(), is_maximum_unset) || !(set_to > 0.);
    const NamedLink named{calibration_setting_name(link.key), link};
    const std::string extruder = std::to_string(static_cast<long long>(tool) + 1);
    if (row.unmet)
        // TRN: %1% is a setting's label (Maximum nozzle temperature), %2% an extruder's number.
        put_links(row, _u8L("This test requires the %1% to be set for extruder %2%."), {named}, {extruder});
    else
        put_links(row, _u8L("%1% for extruder %2%: %3% °C"), {named}, {extruder, maximum});
    return row;
}

// The notes of a nozzle temperature sweep, in their order
void temperature_notes(std::vector<CalibrationRow> &rows, int tool)
{
    const CalibrationSection section = CalibrationSection::BeforeYouSlice;
    CalibrationRow gcode = make_row(CalibrationRowKind::Generated, section, "note:gcode");
    put_each_link(gcode,
                  _u8L("Nozzle temperature commands in your layer G-code (%1% and %2%) are left out while this test "
                       "runs."),
                  {{calibration_setting_name("before_layer_gcode"), link_to("before_layer_gcode", tool)},
                   {calibration_setting_name("layer_gcode"), link_to("layer_gcode", tool)}});
    rows.push_back(std::move(gcode));
    rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:no_wait",
                            // TRN: First layer is the label of a field of the temperature tower test: use the word
                            // that test's own translation uses.
                            _u8L("This test changes the nozzle temperature without waiting, so the first few layers "
                                 "of each band print while the nozzle heats or cools. If First layer is set to a "
                                 "different temperature than your start G-code heats to, the first layer also starts "
                                 "printing before the nozzle gets there.")));
    rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:firmware",
                            _u8L("Your printer's firmware has its own maximum nozzle temperature, so a band set above "
                                 "it will not print at the temperature its number shows.")));
    rows.push_back(
        text_row(CalibrationRowKind::Generated, section, "note:stopped",
                 _u8L("If you stop the print early, the nozzle may stay at the temperature of the band it was "
                      "printing.")));
}

// The Requirement row of a test that sweeps the pressure advance, for the pair the user edits at the test's tool.
// It is unmet where the notice has the check's line that the pressure advance is not enabled, or where the pair is not
// enabled, and then asks for the switch that listed_requirement gives as link: the one that line asks for, else the
// pair's. Met, it says that the printer keeps the test's last pressure advance. While the pair's value is 0 the row is
// a warning instead, with both settings of the pair as links, and a note after it says what the met row says.
void pressure_advance_requirement(std::vector<CalibrationRow> &rows, const CalibrationPressureAdvancePair &pair,
                                  const CalibrationRowsContext &context, const CalibrationRowLink &link, int tool)
{
    CalibrationRow row = make_row(CalibrationRowKind::Requirement, CalibrationSection::BeforeYouSlice,
                                  PRESSURE_ADVANCE_REQUIREMENT);
    const auto named = [tool](const std::string &key)
    {
        return NamedLink{pressure_advance_setting_name(key), link_to(key, tool)};
    };
    const auto line = std::find_if(context.notice.begin(), context.notice.end(), is_not_enabled);
    row.unmet = line != context.notice.end() || !pair.enabled;
    if (row.unmet)
    {
        std::string extruder = std::to_string(static_cast<long long>(tool) + 1);
        // The check's line carries the extruder's number first, so the row says what Slice's tooltip says
        if (line != context.notice.end() && !line->cause.args.empty())
            extruder = line->cause.args.front();
        // TRN: %1% is "Pressure advance" or "High flow pressure advance", the name of the switch Enable pressure
        // advance or Enable high flow pressure advance, as a link to it. %2% is an extruder's number, counted from 1.
        put_links(row, _u8L("This test requires %1% to be enabled for extruder %2%."),
                  {{pressure_advance_setting_name(link.key), link}}, {extruder});
        rows.push_back(std::move(row));
        return;
    }
    if (pair.value == "0")
    {
        row.kind = CalibrationRowKind::Warning;
        // A 0 in one pair leaves the prints on the other kind of nozzle as they are, so the sentence says which kind
        std::string sentence;
        if (pair.value_key == HIGH_FLOW_PRESSURE_ADVANCE_KEY)
            // TRN: %1% is "High flow pressure advance", the name of the switch Enable high flow pressure advance, as a
            // link to it. %2% is the label of the value it enables, High flow pressure advance, as a link to that
            // field.
            sentence = _u8L("%1% is enabled, but set to 0. If your start G-code sets your pressure advance, enter that "
                            "value in %2% instead. Otherwise every print with this filament on a high flow nozzle will "
                            "run without it.");
        else
            // TRN: %1% is "Pressure advance", the name of the switch Enable pressure advance, as a link to it. %2% is
            // the label of the value it enables, Pressure advance, as a link to that field.
            sentence = _u8L("%1% is enabled, but set to 0. If your start G-code sets your pressure advance, enter that "
                            "value in %2% instead. Otherwise every print with this filament on a standard nozzle will "
                            "run without it.");
        put_each_link(row, sentence, {named(pair.switch_key), named(pair.value_key)});
        rows.push_back(std::move(row));
        // The warning takes the met row's place, so this note says that the printer keeps the test's last value
        rows.push_back(text_row(CalibrationRowKind::Generated, CalibrationSection::BeforeYouSlice, "note:retained",
                                _u8L("Your printer will retain the last pressure advance from this test until your "
                                     "next print with this filament sets it again.")));
        return;
    }
    // TRN: %1% is "Pressure advance" or "High flow pressure advance", the name of the switch Enable pressure advance or
    // Enable high flow pressure advance, as a link to it.
    put_links(row,
              _u8L("%1% is enabled. Your printer will retain the last pressure advance from this test until your next "
                   "print with this filament sets it again."),
              {named(pair.switch_key)});
    rows.push_back(std::move(row));
}

// The notes of a test that sweeps the pressure advance, in their order: the commands left out of the layer G-code,
// then on a Marlin printer what its firmware must have
void pressure_advance_notes(std::vector<CalibrationRow> &rows, const DynamicPrintConfig &presets, int tool)
{
    const CalibrationSection section = CalibrationSection::BeforeYouSlice;
    CalibrationRow gcode = make_row(CalibrationRowKind::Generated, section, "note:gcode");
    // TRN: %1% and %2% are the labels of two settings, Before layer change G-code and After layer change G-code.
    put_each_link(gcode,
                  _u8L("Pressure advance commands in your layer G-code (%1% and %2%) are left out while this test "
                       "runs."),
                  {{calibration_setting_name("before_layer_gcode"), link_to("before_layer_gcode", tool)},
                   {calibration_setting_name("layer_gcode"), link_to("layer_gcode", tool)}});
    rows.push_back(std::move(gcode));
    const ConfigOption *flavor = presets.option("gcode_flavor");
    const int firmware = flavor == nullptr || flavor->is_nil() ? -1 : flavor->getInt();
    if (firmware == int(gcfMarlinFirmware) || firmware == int(gcfMarlinLegacy))
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:firmware",
                                _u8L("The printer's firmware (Marlin) must be built with Linear Advance. Without it, "
                                     "the printer ignores the values this test sets.")));
}

// The notes of a test whose action the printer's row writes, in their order: the row's note, what the firmware must
// have, how to pick the other build where the window lists Firmware cornering, then on a row written from lines of a
// coded action the commands left out of the layer G-code and that the printer keeps the last setting the test sent
void command_notes(std::vector<CalibrationRow> &rows, const Calibration &calibration, const DynamicPrintConfig &presets,
                   const CalibrationCommandRow &row)
{
    const CalibrationSection section = CalibrationSection::BeforeYouSlice;
    const int tool = calibration.resolved().extruder;
    // The row's two sentences are msgids of the table
    if (row.note != nullptr)
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:action", I18N::translate(row.note)));
    if (row.needs != nullptr)
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:needs", I18N::translate(row.needs)));
    // Listed where Firmware cornering is, so the note never names a field the window does not show
    if (!firmware_builds(calibration, presets).empty())
    {
        const std::string note = build_note(build_in_force(calibration));
        if (!note.empty())
            rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:build", note));
    }
    // A test of an action that is not coded yet is refused and never prints, so nothing is said of its print
    const std::vector<CalibrationActionDef> &actions = calibration_actions();
    const bool coded = std::any_of(actions.begin(), actions.end(), [&row](const CalibrationActionDef &action)
                                   { return action.coded && std::string_view(row.action) == action.name; });
    if (row.writer != CalibrationCommandWriter::Lines || !coded)
        return;
    CalibrationRow gcode = make_row(CalibrationRowKind::Generated, section, "note:gcode");
    // TRN: %1% and %2% are the labels of two settings, Before layer change G-code and After layer change G-code.
    put_each_link(gcode,
                  _u8L("Cornering commands in your layer G-code (%1% and %2%) are left out while this test runs."),
                  {{calibration_setting_name("before_layer_gcode"), link_to("before_layer_gcode", tool)},
                   {calibration_setting_name("layer_gcode"), link_to("layer_gcode", tool)}});
    rows.push_back(std::move(gcode));
    rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:restore",
                            // TRN: The setting is the one this test changes in each band, such as the square corner
                            // velocity or the jerk.
                            _u8L("Your printer will retain the last setting from this test until it is reset or the "
                                 "setting is changed.")));
}

// Where Use firmware retraction is on, the line on the value of the pair a retraction test holds: the speed in the
// length test, the length in the speed test. At most one: that the value could not be read from M207 (Retract), so the
// filament's override or the setting's default is used; that the setting's default is used on a printer with no
// M207 (Retract) in use; or that M207 (Retract) and the filament's override differ. None where the value is the
// firmware's or the user's own.
std::optional<CalibrationRow> held_value_row(const CalibrationRetraction &retraction, bool speed, int tool)
{
    const CalibrationHeldValue &held = speed ? retraction.length : retraction.speed;
    const std::string number = calibration_number_token(held.value);
    const NamedLink m207 = label_link(M207_KEY, tool);
    const CalibrationSection section = CalibrationSection::BeforeYouSlice;
    const bool not_firmware = held.source == CalibrationRetractionSource::Filament ||
                              held.source == CalibrationRetractionSource::Default;
    if (m207_unread(held.miss) && not_firmware)
    {
        CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "note:retraction_unread");
        if (speed)
            // TRN: %1% is the label of the field M207 (Retract), as a link to it. %2% is a length in mm, such as 2.
            // Retraction length is the label of a setting. M207 and the example command stay as they are.
            put_link_each_place(row,
                                _u8L("This test could not read your firmware's retraction length from %1%. Every band "
                                     "uses a Retraction length of %2% mm. To test with your firmware's length, enter "
                                     "this extruder's current M207 command. Ex: M207 S1.5 F2400."),
                                1, m207, {number});
        else
            // TRN: %1% is the label of the field M207 (Retract), as a link to it. %2% is a speed in mm/s, such as 40.
            // Retraction speed is the label of a setting. M207 and the example command stay as they are.
            put_link_each_place(row,
                                _u8L("This test could not read your firmware's retraction speed from %1%. Every band "
                                     "uses a Retraction speed of %2% mm/s. To test with your firmware's speed, enter "
                                     "this extruder's current M207 with speed set in mm/min. Ex: M207 S1.5 F2400."),
                                1, m207, {number});
        return row;
    }
    const bool no_field = held.miss == CalibrationFirmwareMiss::NoField ||
                          held.miss == CalibrationFirmwareMiss::LimitsIgnored;
    if (no_field && held.source == CalibrationRetractionSource::Default)
    {
        // The filament's override is the one field this printer gives for the firmware's value
        const NamedLink length = label_link(FILAMENT_LENGTH_KEY, tool);
        CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "note:retraction_default");
        if (speed)
            // TRN: %1% is a length in mm, such as 2. %2% is the label of the filament's Retraction length override, as
            // a link to it. Retraction length is the label of a setting.
            put_link_each_place(row,
                                _u8L("Every band uses a Retraction length of %1% mm. Your firmware may use different "
                                     "settings. To test with your firmware's length, enter it in %2%."),
                                2, length, {number});
        else
            // TRN: %1% is a speed in mm/s, such as 40. %2% is the label of the filament's Retraction speed override, as
            // a link to it. %3% is the label of the filament's Retraction length override, as a link to it.
            // Retraction speed is the label of a setting.
            put_each_link(row,
                          _u8L("Every band uses a Retraction speed of %1% mm/s. Your firmware may use different "
                               "settings. To test with your firmware's speed, enter it in %2% which enables once %3% "
                               "above it is set."),
                          {label_link(FILAMENT_SPEED_KEY, tool), length}, {number});
        return row;
    }
    if (held.source == CalibrationRetractionSource::Firmware && held.filament_differs)
    {
        CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "note:retraction_differs");
        const std::vector<std::string> numbers{number, calibration_number_token(*held.filament_differs)};
        if (speed)
            // TRN: %1% is the label of the field M207 (Retract), as a link to it, and it appears twice. %2% is the
            // length M207 gives, in mm, and it appears twice. %3% is the length the filament profile gives, in mm. M207
            // stays as it is.
            put_link_each_place(row,
                                _u8L("%1% has a retraction length of %2% mm. The filament profile has %3% mm. Every "
                                     "band will use %2% mm because that is your current firmware setting. If your "
                                     "firmware has changed, enter its current M207 in %1%."),
                                1, m207, numbers);
        else
            // TRN: %1% is the label of the field M207 (Retract), as a link to it, and it appears twice. %2% is the speed
            // M207 gives, in mm/s, and it appears twice. %3% is the speed the filament profile gives, in mm/s. M207
            // stays as it is.
            put_link_each_place(row,
                                _u8L("%1% has a retraction speed of %2% mm/s. The filament profile has %3% mm/s. Every "
                                     "band will use %2% mm/s because that is your current firmware setting. If your "
                                     "firmware has changed, enter its current M207 in %1%."),
                                1, m207, numbers);
        return row;
    }
    return std::nullopt;
}

// The lines a retraction test adds under Before you slice, in their order: that it does not use firmware retraction,
// the line on the value of the pair it holds, that a first band of 0 does not lift, and on the speed test its warnings
// of bands that print alike, then that the firmware may hold the fastest bands back
void retraction_notes(std::vector<CalibrationRow> &rows, const Calibration &calibration,
                      const CalibrationStateRow &state, const std::string &language)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const CalibrationSection section = CalibrationSection::BeforeYouSlice;
    const int tool = resolved.extruder;
    const bool speed = state.id == CalibrationStateId::RetractionSpeed;
    if (const CalibrationRetraction *firmware = firmware_retraction(resolved))
    {
        CalibrationRow bypassed = make_row(CalibrationRowKind::Generated, section, "note:retraction_bypassed");
        // TRN: %1% is "Firmware retraction", the name of the setting Use firmware retraction, as a link to it.
        put_links(bypassed,
                  _u8L("%1% is enabled, but this test does not use it because each band needs a different retraction. "
                       "The test does not change your printer's firmware settings."),
                  {firmware_retraction_link(tool)});
        rows.push_back(std::move(bypassed));
        if (std::optional<CalibrationRow> held = held_value_row(*firmware, speed, tool))
            rows.push_back(std::move(*held));
    }
    // A band's value is rounded to its state's decimals, so a band of no retraction is 0 exactly
    const bool band_at_zero = std::any_of(resolved.bands.begin(), resolved.bands.end(),
                                          [](const CalibrationBand &band) { return band.value == 0.; });
    if (!speed && band_at_zero && resolved.retraction && resolved.retraction->lift.value > 0.)
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:retraction_first_band",
                                _u8L("The first band prints with no retraction and no nozzle lift.")));
    if (!speed)
        return;
    for (const CalibrationCause &warning : calibration_flow_warnings(resolved))
        if (is_retraction_warning(warning.code))
        {
            CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "note:" + warning.code);
            std::vector<CalibrationNamedSetting> named;
            const std::string text = calibration_reason_text(warning, &calibration.recipe(), language, named);
            put_named_spans(row, text, named, tool);
            rows.push_back(std::move(row));
        }
    rows.push_back(text_row(CalibrationRowKind::Generated, section, "note:retraction_speed_maximum",
                            _u8L("Your printer's firmware may have its own maximum for retraction speed. Bands above "
                                 "it will all print at that maximum.")));
}

// The lines after the one that says where a retraction test's value goes: on the speed test, where the filament has no
// Retraction length override above 0, that its field opens once one is set; then, where Use firmware retraction is on,
// that the value goes in the firmware too, and in M207 (Retract) as well where that field is in use
void retraction_read_rows(std::vector<CalibrationRow> &rows, const CalibrationResolved &resolved,
                          const CalibrationStateRow &state, const DynamicPrintConfig &presets)
{
    const CalibrationSection section = CalibrationSection::ReadThePrint;
    const int tool = resolved.extruder;
    if (state.id == CalibrationStateId::RetractionSpeed && !filament_length_set(presets, tool))
    {
        CalibrationRow first = make_row(CalibrationRowKind::Generated, section, "read:length_first");
        // TRN: %1% is the label of the filament's Retraction speed override, as a link to it. %2% is the label of the
        // filament's Retraction length override, as a link to it. Retraction length is the label of a setting.
        put_each_link(first, _u8L("%1% enables once %2% above it is set. Enter your Retraction length first."),
                      {label_link(FILAMENT_SPEED_KEY, tool), label_link(FILAMENT_LENGTH_KEY, tool)});
        rows.push_back(std::move(first));
    }
    const CalibrationRetraction *firmware = firmware_retraction(resolved);
    if (firmware == nullptr)
        return;
    CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "read:firmware");
    if (!m207_in_use(*firmware))
        // TRN: %1% is "Firmware retraction", the name of the setting Use firmware retraction, as a link to it.
        put_links(row, _u8L("%1% is enabled. This will require entering the value in your firmware."),
                  {firmware_retraction_link(tool)});
    else
        // TRN: %1% is "Firmware retraction", the name of the setting Use firmware retraction, as a link to it. %2% is
        // the label of the field M207 (Retract), as a link to it.
        put_each_link(row,
                      _u8L("%1% is enabled. This will require entering the value in your firmware as well as in %2%."),
                      {firmware_retraction_link(tool), label_link(M207_KEY, tool)});
    rows.push_back(std::move(row));
}

// What a retraction test's run printed in a band, then where Use firmware retraction is on, the value as the printer's
// firmware takes it: M207 with its letter on RepRapFirmware and Rapid, M207 followed by M500 on Marlin, a line under
// [firmware_retraction] on Klipper. A speed names the move back too, which the band printed at its own speed where the
// test held none. Any other firmware gets the first sentence alone.
std::string firmware_form(const std::string &printed, const CalibrationStateRow &state, double value,
                          const CalibrationResolved &resolved, const DynamicPrintConfig &presets)
{
    const CalibrationRetraction *firmware = firmware_retraction(resolved);
    if (firmware == nullptr)
        return printed;
    const bool speed = state.id == CalibrationStateId::RetractionSpeed;
    const double held_back = firmware->deretract_speed.value;
    const double back = held_back > 0. ? held_back : value;
    const std::string number = calibration_number_token(value);
    // A firmware's command writes a speed in mm/min
    const auto feed = [](double speed_mm_s)
    {
        return calibration_number_token(speed_mm_s * 60.);
    };
    const int flavor = firmware_of(presets);
    if (flavor == int(gcfRepRapFirmware) || flavor == int(gcfRapid))
    {
        const std::string letters = speed ? "F" + feed(value) + (held_back > 0. ? " T" + feed(held_back) : "")
                                          : "S" + number;
        // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a retraction
        // length of 0.80 mm in this band." Its last character is its full stop. %2% is a letter and its number from the
        // M207 command, such as S0.8, F2400 or F2400 T1800. M207 and %2% stay as they are.
        return put_in(_u8L("%1% In your firmware, use M207 %2%."), {printed, letters});
    }
    if (flavor == int(gcfMarlinFirmware) || flavor == int(gcfMarlinLegacy))
    {
        if (!speed)
            // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a
            // retraction length of 0.80 mm in this band." Its last character is its full stop. %2% is a command such
            // as M207 S0.8. The commands stay as they are.
            return put_in(_u8L("%1% In your firmware, use %2% followed by M500."), {printed, "M207 S" + number});
        // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a retraction
        // speed of 40 mm/s in this band." Its last character is its full stop. %2% and %3% are two commands such as
        // M207 F2400 and M208 F2400. The commands stay as they are.
        return put_in(_u8L("%1% In your firmware, use %2% and %3% followed by M500."),
                      {printed, "M207 F" + feed(value), "M208 F" + feed(back)});
    }
    if (flavor == int(gcfKlipper))
    {
        if (!speed)
            // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a
            // retraction length of 0.80 mm in this band." Its last character is its full stop. %2% is a line of
            // Klipper's configuration such as retract_length: 0.8. The line and [firmware_retraction] stay as they are.
            return put_in(_u8L("%1% In your firmware, use %2% under [firmware_retraction]."),
                          {printed, "retract_length: " + number});
        // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a retraction
        // speed of 40 mm/s in this band." Its last character is its full stop. %2% and %3% are two lines of Klipper's
        // configuration such as retract_speed: 40 and unretract_speed: 40. The lines and [firmware_retraction] stay as
        // they are.
        return put_in(_u8L("%1% In your firmware, use %2% and %3% under [firmware_retraction]."),
                      {printed, "retract_speed: " + number, "unretract_speed: " + calibration_number_token(back)});
    }
    return printed;
}

// True for a key the recipe sets itself: an entry of its overrides, or its swept setting. On a flow test the wall
// settings the engine sets to 100% count as the recipe's, so that their rows do not read as automatic.
bool recipe_sets(const CalibrationRecipe &recipe, const std::string &key)
{
    if (recipe.sweep.vary.kind == CalibrationVaryKind::Setting && recipe.sweep.vary.name == key)
        return true;
    if (recipe.sweep.vary.kind == CalibrationVaryKind::Flow && listed_in(FLOW_FULL_KEYS, key))
        return true;
    return std::any_of(recipe.overrides.begin(), recipe.overrides.end(),
                       [&key](const CalibrationOverride &entry) { return entry.key == key; });
}

// True for a key the engine sets on a drawn body that acts on nothing the test prints
bool unused_by_drawn_body(const std::string &key)
{
    const std::vector<CalibrationDrawnKey> &keys = calibration_drawn_keys();
    return std::any_of(keys.begin(), keys.end(),
                       [&key](const CalibrationDrawnKey &entry) { return entry.unused && entry.key == key; });
}

// True where the printer's Extruder type at the tool is Bowden. Presets that do not have the key read as Direct drive.
bool extruder_is_bowden(const DynamicPrintConfig &presets, int tool)
{
    const size_t at = size_t(std::max(tool, 0));
    const ConfigOption *option = presets.option(EXTRUDER_TYPE_KEY);
    if (const auto *types = dynamic_cast<const ConfigOptionEnums<ExtruderType> *>(option))
        return !types->values.empty() && types->get_at(at) == ExtruderType::Bowden;
    if (const auto *types = dynamic_cast<const ConfigOptionEnumsGeneric *>(option))
        return !types->values.empty() && types->get_at(at) == int(ExtruderType::Bowden);
    return false;
}

// The row that says which Extruder type is set at the test's extruder, where the setting chooses the recipe's variant,
// with the setting's label as its one link
CalibrationRow extruder_type_row(const DynamicPrintConfig &presets, int tool)
{
    CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::None, EXTRUDER_TYPE_KEY);
    const std::string extruder = std::to_string(static_cast<long long>(tool) + 1);
    std::string sentence;
    if (extruder_is_bowden(presets, tool))
        // TRN: %1% is the label of the setting Extruder type, as a link to it. %2% is an extruder's number, counted
        // from 1. Bowden and direct drive are that setting's choices.
        sentence = _u8L("%1% for extruder %2% is set to Bowden. If your extruder is direct drive, change it.");
    else
        // TRN: %1% is the label of the setting Extruder type, as a link to it. %2% is an extruder's number, counted
        // from 1. Direct drive and Bowden are that setting's choices.
        sentence = _u8L("%1% for extruder %2% is set to Direct drive, which is the default. If your extruder is "
                        "Bowden, change it.");
    put_links_at(row, sentence, 1, {label_link(EXTRUDER_TYPE_KEY, tool)}, {extruder});
    return row;
}

// The note that the printer keeps the test's acceleration after the print. It is listed where the engine wrote Default
// acceleration for the test's objects, which it does where the recipe sets a wall acceleration and the profile has no
// Default acceleration, and on every printer but a Marlin one whose machine limits are written to the G-code: there
// the next print sets the acceleration again in its first lines.
std::optional<CalibrationRow> acceleration_note(const Calibration &calibration, const DynamicPrintConfig &presets)
{
    if (recipe_sets(calibration.recipe(), DEFAULT_ACCELERATION_KEY))
        return std::nullopt;
    const std::vector<CalibrationObjectOverride> &overrides = calibration.resolved().overrides;
    const auto written = std::find_if(overrides.begin(), overrides.end(), [](const CalibrationObjectOverride &entry)
                                      { return entry.key == DEFAULT_ACCELERATION_KEY; });
    if (written == overrides.end())
        return std::nullopt;
    const ConfigOption *flavor = presets.option("gcode_flavor");
    const ConfigOption *usage = presets.option("machine_limits_usage");
    if (flavor != nullptr && !flavor->is_nil() && usage != nullptr && !usage->is_nil() &&
        machine_limits_written(GCodeFlavor(flavor->getInt()), MachineLimitsUsage(usage->getInt())))
        return std::nullopt;

    CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::None, "note:acceleration");
    // TRN: %1% is the name of a setting, Acceleration > Default, written as the calibration window names it. %2% is
    // the acceleration this test prints its walls with, a number of mm/s².
    const std::string sentence = _u8L("%1% is set to 0. Your printer will retain this test's acceleration of %2% mm/s² "
                                      "until it is reset or the acceleration is changed.");
    put_links(row, sentence,
              {{calibration_setting_name(DEFAULT_ACCELERATION_KEY),
                link_to(DEFAULT_ACCELERATION_KEY, calibration.resolved().extruder)}},
              {calibration_object_value_text(*written)});
    return row;
}

// One row for each key the test sets, and no key twice: the swept setting, on a flow test the three settings each band
// sets, or on a test that sweeps a state the setting its result goes in, then each object override, each print
// override, then on a drawn test one shared row for the keys it does not
// use, in the order of their list, then one shared row for the five keys every test turns off, listing each one the
// test sets to 0
void set_rows(std::vector<CalibrationRow> &rows, const Calibration &calibration)
{
    const CalibrationRecipe &recipe = calibration.recipe();
    const CalibrationResolved &resolved = calibration.resolved();
    const int tool = resolved.extruder;
    const bool by_cell = resolved.sweep == CalibrationSweep::Cells;
    std::set<std::string> listed;
    std::set<std::string> off;
    std::set<std::string> unused;
    const auto setting_row = [&](const std::string &key, const std::string &sentence, const std::string &value)
    {
        CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::SetByThisTest, "set:" + key);
        put_links(row, sentence, {{calibration_setting_name(key), link_to(key, tool)}},
                  value.empty() ? std::vector<std::string>() : std::vector<std::string>{value});
        rows.push_back(std::move(row));
        listed.insert(key);
    };

    // The swept setting's sentence goes by the sweep alone, so a test stopped before it built its objects keeps it
    if (resolved.sweep == CalibrationSweep::SettingByCopy && !resolved.swept.empty())
        // TRN: %1% is the label of the setting the test varies, such as Bridge flow ratio. Each object of the test
        // prints with its own value.
        setting_row(resolved.swept, _u8L("%1%: a different value for each object"), std::string());
    else if (resolved.sweep == CalibrationSweep::SettingByHeight && !resolved.swept.empty())
        setting_row(resolved.swept, _u8L("%1%: a different value in each band"), std::string());
    else if (resolved.sweep == CalibrationSweep::FlowByHeight)
        // Each band's flow sets its own layer height, outer wall width and wall speed
        for (const char *key : FLOW_BAND_KEYS)
            setting_row(key, _u8L("%1%: a different value in each band"), std::string());
    else if (const CalibrationStateRow *state = swept_state(resolved))
    {
        // A state takes the place of the printer's setting and the filament's override alike, and is listed once, as
        // the override the result goes in: a value the test also writes at a setting it replaces gets no row
        setting_row(state->result_key, _u8L("%1%: a different value in each band"), std::string());
        for (const char *key : state->replaces)
            listed.insert(key);
    }

    // An override of the swept key, a speed the engine wrote for it, is said by the swept setting's row
    for (const CalibrationObjectOverride &entry : resolved.overrides)
    {
        if (entry.key.empty() || listed.count(entry.key) != 0)
            continue;
        if (listed_in(OFF_KEYS, entry.key) && entry.value == "0")
        {
            off.insert(entry.key);
            continue;
        }
        if (by_cell && unused_by_drawn_body(entry.key))
        {
            unused.insert(entry.key);
            continue;
        }
        const bool automatic = listed_in(AUTOMATIC_SPEEDS, entry.key) && !recipe_sets(recipe, entry.key);
        setting_row(entry.key, automatic ? _u8L("%1%: %2% (automatic in your profile)") : _u8L("%1%: %2%"),
                    calibration_object_value_text(entry));
    }
    for (const CalibrationPrintOverride &entry : resolved.print_overrides)
    {
        if (entry.key.empty() || entry.key == FLOW_LIMIT_TWIN || listed.count(entry.key) != 0)
            continue;
        if (listed_in(OFF_KEYS, entry.key) && entry.value == 0.)
        {
            off.insert(entry.key);
            continue;
        }
        const std::string value = entry.key == FLOW_LIMIT_KEY && entry.value == 0.
                                      ? _u8L("no limit")
                                      : calibration_print_value_text(entry);
        setting_row(entry.key, _u8L("%1%: %2%"), value);
    }

    if (!unused.empty())
    {
        std::vector<NamedLink> named;
        for (const CalibrationDrawnKey &entry : calibration_drawn_keys())
            if (entry.unused && unused.count(entry.key) != 0)
                named.emplace_back(calibration_setting_name(entry.key), link_to(entry.key, tool));
        CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::SetByThisTest, "set:unused");
        // TRN: %1% is a list of the labels of settings, such as Top solid layers, Sparse fill density.
        put_links(row, _u8L("Not used by this test: %1%"), named);
        rows.push_back(std::move(row));
    }

    if (off.empty())
        return;
    std::vector<NamedLink> named;
    for (const char *key : OFF_KEYS)
        if (off.count(key) != 0)
            named.emplace_back(calibration_setting_name(key), link_to(key, tool));
    CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::SetByThisTest, "set:off");
    put_links(row, _u8L("Off in every test: %1%"), named);
    rows.push_back(std::move(row));
}

// Where a result that goes into the firmware is kept in the printer's profile: each setting the swept argument of the
// printer's row lists, as a link by its label, two of them joined by "and". Nothing where the printer's firmware has
// no row for the action, or the list is empty.
void firmware_belongs_row(std::vector<CalibrationRow> &rows, const Calibration &calibration,
                          const DynamicPrintConfig &presets)
{
    const CalibrationCommandArg *arg = swept_command_arg(calibration, presets);
    if (arg == nullptr || arg->belongs_in.empty())
        return;
    const int tool = calibration.resolved().extruder;
    std::vector<NamedLink> named;
    for (const char *key : arg->belongs_in)
        named.push_back(label_link(key, tool));
    CalibrationRow row = make_row(CalibrationRowKind::Generated, CalibrationSection::ReadThePrint, "read:belongs");
    if (named.size() == 2)
        // TRN: %1% and %2% are the labels of two settings of the printer's profile, such as Maximum jerk X and Maximum
        // jerk Y, each a link to it. The value is the one the run's row in the Runs list shows for the band the user
        // counted to.
        put_each_link(row, _u8L("Take the value the run shows for the band you chose and enter it in %1% and %2%."),
                      named);
    else
        // TRN: %1% is the label of a setting of the printer's profile, such as Square corner velocity, as a link to
        // it. The value is the one the run's row in the Runs list shows for the band the user counted to.
        put_links(row, _u8L("Take the value the run shows for the band you chose and enter it in %1%."), named);
    rows.push_back(std::move(row));
}

// A test with ridges first says what they mark. Then come the author's lines on reading the print, the line on the
// Band field of a test read by count, and where the value read off the print goes, named by the setting's label as a
// link to it. The perimeter speed read by count is named in its own words instead. On a pressure advance test, where
// pair is given, that is the value of the pair the user edits. The sentence of a pressure advance test, and of a
// filament setting read off a test's objects or by count, also names the filament profile: by filament_shown, else by
// the whole name filament, which is counted, and with neither there is no row, which is counted too. Any other test
// read by count takes the value its run's row shows for the band chosen, which is the value to enter where the recipe
// works one out from the band's. There is no such row for a pattern with no words of its own, and none at an extruder
// the printer does not have for a pressure advance test or for a setting read by extruder. A retraction test's own
// lines follow that row where it is shown. A test whose result goes into the firmware names instead the settings of
// the printer's profile that keep it.
void read_rows(std::vector<CalibrationRow> &rows, const Calibration &calibration, const DynamicPrintConfig &presets,
               const std::string &language, ValuesLayout layout, const CalibrationPressureAdvancePair *pair,
               bool extruder_present, const std::string &filament, const std::string &filament_shown)
{
    const CalibrationRecipe &recipe = calibration.recipe();
    const CalibrationSection section = CalibrationSection::ReadThePrint;
    // One sentence for every test with ridges, so that no file can word it another way
    if (recipe.marks)
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "read:marks",
                                _u8L("Ridges on the print's outside wall mark the start of each band.")));
    for (size_t i = 0; i < recipe.read.text.size(); ++i)
        rows.push_back(text_row(CalibrationRowKind::Text, section, "read:" + std::to_string(i + 1),
                                recipe.translated(recipe.read.text[i], language)));
    const bool by_count = recipe.read.kind == CalibrationReadKind::Band;
    if (by_count)
        rows.push_back(
            text_row(CalibrationRowKind::Generated, section, "read:band",
                     // TRN: Band is the label of the field in each run's row of the Runs list, where the user enters
                     // the number of the band they chose. Use the word that label's translation uses.
                     _u8L("In the Runs list, enter the number you counted in the Band field of the run you printed.")));

    // A test whose result goes into the firmware says which settings of the printer's profile keep it
    if (recipe.read.belongs_in_firmware)
    {
        firmware_belongs_row(rows, calibration, presets);
        return;
    }

    // A test read by count says where its value goes: a pressure advance by the pair the rows give at an extruder the
    // printer has, and a swept setting by that setting, whose value the run's row shows
    const bool pressure_advance_by_count = by_count && pair != nullptr;
    const bool setting_by_count = by_count && !sweeps_pressure_advance(calibration.resolved());
    if ((recipe.read.kind != CalibrationReadKind::Pick && !pressure_advance_by_count && !setting_by_count) ||
        recipe.read.belongs_in.empty() || layout == ValuesLayout::Unknown)
        return;
    const std::string key = pair != nullptr ? pair->value_key : recipe.read.belongs_in.front();
    if (!extruder_present && read_by_extruder(key))
        return;

    // The filament profile the sentence names, as the sidebar's box shows it: a pressure advance test's, and the
    // profile of a filament setting read off a test's objects or by count
    const bool objects_of_filament = layout == ValuesLayout::Objects && preset_of(key) == CalibrationPreset::Filament;
    const bool count_of_filament = setting_by_count && layout == ValuesLayout::Bands &&
                                   preset_of(key) == CalibrationPreset::Filament;
    std::string profile;
    if (layout == ValuesLayout::Lines || layout == ValuesLayout::Groups || pressure_advance_by_count ||
        objects_of_filament || count_of_filament)
    {
        profile = filament_shown;
        if (profile.empty())
        {
            // A guard: the plater names the profile wherever the printer has the test's tool. The whole name is still
            // the profile's own
            DBG_COUNT_LOAD("CAL_ROW_FILAMENT_NAME_MISSING");
            dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_FILAMENT_NAME_MISSING");
            profile = filament;
        }
        // The name is plain text, which cannot contain the mark of a link
        profile.erase(std::remove(profile.begin(), profile.end(), LINK_MARK), profile.end());
        // With no name there is no profile to name
        if (profile.empty())
            return;
    }

    const int tool = calibration.resolved().extruder;
    const NamedLink named = label_link(key, tool);

    CalibrationRow row = make_row(CalibrationRowKind::Generated, section, "read:belongs");
    switch (layout)
    {
    case ValuesLayout::Lines:
        // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the value
        // goes into, such as Pressure advance, as a link to it.
        put_links_at(row, _u8L("Enter that line's value for the \"%1%\" filament profile in %2%."), 2, {named},
                     {profile});
        break;
    case ValuesLayout::Groups:
        // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the value
        // goes into, such as Pressure advance, as a link to it.
        put_links_at(row, _u8L("Enter that group's value for the \"%1%\" filament profile in %2%."), 2, {named},
                     {profile});
        break;
    case ValuesLayout::Objects:
        if (objects_of_filament)
        {
            // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the
            // number goes into, such as Extrusion multiplier, as a link to it. The number may be one object's or the
            // average of several objects'.
            put_links_at(row, _u8L("Enter the number you settled on for the \"%1%\" filament profile in %2%."), 2,
                         {named}, {profile});
            break;
        }
        // TRN: %1% is the label of the setting the number goes into, such as Bridge flow ratio, as a link to it. The
        // number may be one object's or the average of several objects'.
        put_links(row, _u8L("Enter the number you settled on in %1%."), {named});
        break;
    case ValuesLayout::Bands:
    case ValuesLayout::Unknown:
        if (pressure_advance_by_count)
        {
            // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the
            // value goes into, such as Pressure advance, as a link to it. The value is the one the run's row shows for
            // the band the user entered.
            const std::string sentence = _u8L("Take the value the run shows for the best quality band and enter it "
                                              "for the \"%1%\" filament profile in %2%.");
            put_links_at(row, sentence, 2, {named}, {profile});
        }
        else if (count_of_filament && recipe.read.expr)
            // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the
            // value goes into, such as Max volumetric flow, as a link to it. The run's row in the Runs list shows the
            // value to enter after the value the band printed with.
            put_links_at(row,
                         _u8L("The run shows the value to enter for the band you chose. Enter it for the \"%1%\" "
                              "filament profile in %2%."),
                         2, {named}, {profile});
        else if (count_of_filament)
            // TRN: %1% is the name of a filament profile, such as Generic PLA. %2% is the label of the setting the
            // value goes into, such as Retraction length, as a link to it. The value is the one the run's row in the
            // Runs list shows for the band the user counted to.
            put_links_at(row,
                         _u8L("Take the value the run shows for the band you chose and enter it for the \"%1%\" "
                              "filament profile in %2%."),
                         2, {named}, {profile});
        else if (setting_by_count && key == PERIMETER_SPEED_KEY)
            // TRN: %1% is "perimeter speed", the setting Perimeters under Print move speeds, as a link to it. The value
            // is the one the run's row in the Runs list shows for the band the user counted to.
            put_links(row, _u8L("Take the value the run shows for the band you chose and enter it as your %1%."),
                      {perimeter_speed_link(tool)});
        else if (setting_by_count)
            // TRN: %1% is the label of the setting the value goes into, as a link to it. The value is the one the run's
            // row in the Runs list shows for the band the user counted to.
            put_links(row, _u8L("Take the value the run shows for the band you chose and enter it in %1%."), {named});
        else
            // TRN: %1% is the label of the setting the number goes into, such as Nozzle temperature, as a link to it.
            // The line before this one says which band to choose.
            put_links(row, _u8L("Take the number on the band you chose and enter it in %1%."), {named});
        break;
    }
    rows.push_back(std::move(row));
    if (const CalibrationStateRow *state = swept_state(calibration.resolved()))
        retraction_read_rows(rows, calibration.resolved(), *state, presets);
}

// An entry of what Restore left out, as its row shows it: the variant, the extruder and the build by their words, Max
// flow and Min flow by the application's own labels, a parameter the recipe shows by the label of its field, and every
// other id as its token
std::string left_out_text(const CalibrationLeftOut &entry, const CalibrationRecipe &recipe, const std::string &language)
{
    switch (entry.kind)
    {
    case CalibrationLeftOutKind::Variant:
        // TRN: An item of the list in "Run %1% was restored except for: %2%": the test's variant.
        return _u8L("variant");
    case CalibrationLeftOutKind::Extruder:
        // TRN: An item of the list in "Run %1% was restored except for: %2%": the extruder the test prints with.
        return _u8L("extruder");
    case CalibrationLeftOutKind::Build:
        // TRN: An item of the list in "Run %1% was restored except for: %2%". It is the label of the Firmware
        // cornering row: whether the test was set for junction deviation or classic jerk.
        return _u8L("Firmware cornering");
    case CalibrationLeftOutKind::Parameter:
        break;
    }
    if (entry.id == "flow_limit")
        return _u8L("Max flow");
    if (entry.id == "flow_floor")
        return _u8L("Min flow");
    const auto param = std::find_if(recipe.params.begin(), recipe.params.end(),
                                    [&entry](const CalibrationParam &own) { return own.id == entry.id; });
    if (param != recipe.params.end() && param->type != CalibrationParamType::Hidden)
    {
        if (!param->label.empty())
            return recipe.translated(param->label, language);
        if (!param->bind.empty())
            return calibration_setting_name(param->bind);
    }
    return calibration_left_out_token(entry);
}

// A value worked out from a band, as the run's bands are shown: with the decimals of the recipe's display format, else
// as its token, then the display's unit in the language
std::string read_out_text(double value, const CalibrationRecipe &recipe, const std::string &unit,
                          const std::string &language)
{
    std::string text = calibration_number_token(value);
    const std::string format = recipe.sweep.display ? recipe.sweep.display->format : std::string();
    if (format.size() == 3 && format[0] == '.' && format[1] >= '0' && format[1] <= '6' && format[2] == 'f')
    {
        // Written from whole numbers, which no locale writes otherwise; a half rounds away from zero
        const int decimals = format[1] - '0';
        long long scale = 1;
        for (int i = 0; i < decimals; ++i)
            scale *= 10;
        const long long scaled = std::llround(std::abs(value) * double(scale));
        text = std::to_string(scaled / scale);
        if (decimals > 0)
        {
            const std::string fraction = std::to_string(scaled % scale);
            text += "." + std::string(size_t(decimals) - fraction.size(), '0') + fraction;
        }
        if (value < 0. && scaled != 0)
            text.insert(0, 1, '-');
    }
    if (!unit.empty())
        text += " " + recipe.translated(unit, language);
    return text;
}

// The Band field of a run of a test read by count: its label, the text entered for the run, and either what the run
// printed in that band or why the number is refused. The text is read as a whole number field reads it: tested against
// 1 and the run's own number of bands, then rounded. An empty text shows neither. A flow test says what the band
// printed first, then on the run's last band that the limit was not found, and on any other band the value to enter.
// A test whose recipe works out a value from the band's follows what the band printed with that value. A retraction
// test follows it with the value in the firmware's terms where Use firmware retraction is on. A test that sweeps an
// action says what the band printed in the words the table gives its swept argument, and where the printer's row says
// how a result is entered in the firmware, follows it with what to enter there. A sweep with no sentence for what the
// band printed shows no hint and is counted.
void band_field(CalibrationRow &row, const Calibration &calibration, const DynamicPrintConfig &presets,
                const CalibrationRun &run, const std::string &entered, const std::string &language)
{
    // TRN: The label of the field in each run's row of the Runs list, where the user enters the number of the band
    // they counted on the print.
    row.measure_label = _u8L("Band");
    row.whole = true;
    row.value = entered;
    if (entered.empty())
        return;
    const std::optional<double> number = calibration_parse_number(entered);
    if (!number)
    {
        // TRN: %1% is the label of a field.
        row.problem = put_in(_u8L("%1% is not a number."), {row.measure_label});
        return;
    }
    const double most = double(run.bands.size());
    if (!(*number >= 1.) || !(*number <= most))
    {
        const bool least = !(*number >= 1.);
        const std::pair<std::string, std::string> tokens = calibration_compared_tokens(*number, least ? 1. : most);
        row.problem = put_in(least ? _u8L("%1% is set to %2%, which is below the minimum of %3%.")
                                   : _u8L("%1% is set to %2%, which is above the maximum of %3%."),
                             {row.measure_label, tokens.first, tokens.second});
        return;
    }
    const std::optional<CalibrationCountRead> band = calibration_read_by_count(calibration.recipe(), run,
                                                                               int(std::round(*number)));
    if (!band)
        return;
    const CalibrationResolved &resolved = calibration.resolved();
    std::string printed;
    if (resolved.flow_test)
    {
        // TRN: %1% is a flow in mm³/s, such as 22.0, which the run printed its walls with in the band the user entered.
        printed = put_in(_u8L("This run printed with a flow of %1% mm³/s in this band."), {band->shown});
        if (band->last)
        {
            // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a flow of
            // 28.0 mm³/s in this band." Its last character is its full stop.
            row.hint = put_in(_u8L("%1% This is the last band of this run, so your limit may be higher. Raise First "
                                   "band flow and print again."),
                              {printed});
            return;
        }
    }
    else if (sweeps_action(resolved))
    {
        // The swept argument's sentence is a msgid of the command table
        const CalibrationActionArgDef *arg = swept_action_arg(calibration);
        if (arg != nullptr && arg->printed != nullptr)
            printed = put_in(I18N::translate(arg->printed), {band->shown});
    }
    else if (resolved.speed_sweep)
        // TRN: %1% is a speed in mm/s, which the run printed its walls at in the band the user entered.
        printed = put_in(_u8L("This run printed with a perimeter speed of %1% mm/s in this band."), {band->shown});
    else if (const CalibrationStateRow *state = swept_state(resolved))
    {
        // The row's sentence is a msgid of the table of states
        printed = put_in(I18N::translate(state->printed), {band->shown});
        const double value = run.bands[size_t(std::round(*number)) - 1].value;
        row.hint = firmware_form(printed, *state, value, resolved, presets);
        return;
    }
    if (printed.empty())
    {
        // A guard: every sweep that a test read by count opens has a sentence for what its band printed
        DBG_COUNT_LOAD("CAL_READ_OUT_TEXT_MISSING");
        dbg_log(DBG_ALL, 0., "CALLOCK", "READ_OUT_TEXT_MISSING swept=%s", calibration_token(resolved.swept).c_str());
        return;
    }
    // Where the printer's row says how a result is entered in the firmware, that sentence follows with what to enter for
    // the band's value. An empty text was counted where it was made, and the first sentence stands alone.
    const CalibrationCommandArg *command = swept_command_arg(calibration, presets);
    if (command != nullptr && command->stored != nullptr)
    {
        const std::string text = calibration_stored_text(*command, run.bands[size_t(std::round(*number)) - 1].value);
        row.hint = text.empty() ? printed : put_in(I18N::translate(command->stored), {printed, text});
        return;
    }
    if (!band->derived)
    {
        row.hint = printed;
        return;
    }
    // TRN: %1% is the sentence before this one, already translated, such as "This run printed with a flow of 22.0
    // mm³/s in this band." Its last character is its full stop. %2% is a number with its unit, such as 19.8 mm³/s:
    // the value the user enters in the setting the test is for.
    row.hint = put_in(_u8L("%1% The value to enter is %2%."),
                      {printed, read_out_text(*band->derived, calibration.recipe(), band->unit, language)});
}

// A run whose recorded sweep is not the one the test in force sweeps has no Band field: its bands are values of another
// setting, which the field would show as this one's. Where the window lists Firmware cornering with the run's build
// among its options, the hint says which option the run tests and which is chosen now. Otherwise the run was printed
// on another firmware, and the hint says which option it tests and what G-code flavor is set now. A run with no build
// has no hint. The row is counted either way.
void other_sweep_hint(CalibrationRow &row, const Calibration &calibration, const DynamicPrintConfig &presets,
                      const CalibrationRun &run)
{
    DBG_COUNT_LOAD("CAL_RUN_OTHER_SWEEP");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_OTHER_SWEEP run=%llu swept=%s now=%s",
            static_cast<unsigned long long>(run.number), calibration_token(run.swept).c_str(),
            calibration_token(calibration.resolved().swept).c_str());
    const std::vector<const CalibrationRecipeInForce *> builds = firmware_builds(calibration, presets);
    const bool offered = std::any_of(builds.begin(), builds.end(), [&run](const CalibrationRecipeInForce *entry)
                                     { return entry->build == run.committed.build; });
    const std::string tested = build_label(run.committed.build);
    if (tested.empty())
        return;
    if (offered)
    {
        const std::string now = build_label(build_in_force(calibration));
        if (now.empty())
            return;
        // TRN: %1% is the option of Firmware cornering the run was printed with, such as Junction deviation, and it
        // appears twice. %2% is Firmware cornering, the label of a field of the same window. %3% is the option chosen
        // now, such as Classic jerk.
        row.hint = put_in(_u8L("This run tests %1%, but %2% is set to %3%. Change it to %1% to enter this run's band."),
                          {tested, firmware_cornering_label(), now});
        return;
    }
    const ConfigOption *flavor = presets.option("gcode_flavor");
    if (flavor == nullptr || flavor->is_nil())
        return;
    // The firmware by its label in the printer settings, as a choice of a setting is shown
    const std::string firmware = calibration_object_value_text({"gcode_flavor", flavor->serialize()});
    // TRN: %1% is the option of Firmware cornering the run was printed with, such as Junction deviation. %2% is the
    // label of the printer setting G-code flavor. %3% is the printer's firmware as that setting shows it, such as
    // Klipper.
    row.hint = put_in(_u8L("This run tests %1%, but %2% is set to %3%."),
                      {tested, calibration_setting_name("gcode_flavor"), firmware});
}

void run_rows(std::vector<CalibrationRow> &rows, const Calibration &calibration, const DynamicPrintConfig &presets,
              const CalibrationRowsContext &context)
{
    const CalibrationRecipe &recipe = calibration.recipe();
    const CalibrationSection section = CalibrationSection::Runs;
    const std::vector<CalibrationRun> shown = calibration_runs_shown(context.runs, context.printer, context.filament);
    CalibrationRow heading = text_row(CalibrationRowKind::Heading, section, "heading:runs", _u8L("Runs"));
    heading.count = shown.size();
    rows.push_back(std::move(heading));

    // A run restored from another version of the test may print differently with the same values. The run is looked
    // for among all of the test's runs, so the row stays while another printer's or filament's runs are shown. A
    // recorded version that is not three numbers adds no row.
    const auto restored = std::find_if(context.runs.begin(), context.runs.end(), [&context](const CalibrationRun &run)
                                       { return context.restored_run != 0 && run.number == context.restored_run; });
    if (restored != context.runs.end())
    {
        const std::optional<std::array<long long, 3>> used = three_numbers(restored->test_version);
        const std::optional<std::array<long long, 3>> open = three_numbers(recipe.version);
        if (used && open && *used != *open)
        {
            // TRN: %1% is the run's number as the Runs list shows it. %2% is the version of the test that the run
            // used, and %3% is the version of the test that is open. Both versions are numbers such as 1.0.1.
            const std::string note = put_in(_u8L("Run %1% used version %2% of this test. This is version %3%, so the "
                                                 "same values may print differently."),
                                            {run_number_text(restored->number), restored->test_version,
                                             recipe.version});
            rows.push_back(text_row(CalibrationRowKind::Generated, section, "runs:other_version", note));
        }
    }

    if (!context.not_restored.empty())
    {
        std::vector<std::string> left_out;
        for (const CalibrationLeftOut &entry : context.not_restored)
            left_out.push_back(left_out_text(entry, recipe, context.language));
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "runs:not_restored",
                                put_in(_u8L("Run %1% was restored except for: %2%"),
                                       {run_number_text(context.restored_run), list_of(left_out)})));
    }
    if (shown.empty())
    {
        rows.push_back(text_row(CalibrationRowKind::Generated, section, "runs:none",
                                _u8L("No runs yet. A run is added here after each export.")));
        return;
    }

    for (size_t i = 0; i < shown.size(); ++i)
    {
        if (i == RUNS_BEFORE_MORE)
        {
            CalibrationRow more = text_row(CalibrationRowKind::More, section, "more",
                                           put_in(_u8L("show all %1%"), {std::to_string(shown.size())}));
            more.count = shown.size() - RUNS_BEFORE_MORE;
            rows.push_back(std::move(more));
        }
        const CalibrationRun &run = shown[i];
        const std::string values = run_bands_text(run.bands);
        CalibrationRow row = text_row(CalibrationRowKind::Run, section, "run:" + std::to_string(run.number),
                                      run.print.empty() ? values : put_in(_u8L("%1%: %2%"), {run.print, values}));
        row.run = run.number;
        row.time_utc = run.time_utc;
        row.beyond_more = i >= RUNS_BEFORE_MORE;
        // A run's bands are read only through the sweep that printed them
        if (recipe.read.kind == CalibrationReadKind::Band && run.swept != calibration.resolved().swept)
            other_sweep_hint(row, calibration, presets, run);
        else if (recipe.read.kind == CalibrationReadKind::Band)
        {
            // The text entered last for this run
            std::string entered;
            for (const auto &[number, text] : context.measured)
                if (number == run.number)
                    entered = text;
            band_field(row, calibration, presets, run, entered, context.language);
        }
        rows.push_back(std::move(row));
    }
}

// The maker of the object the test prints, under no heading
void credit_row(std::vector<CalibrationRow> &rows, const CalibrationRecipe &recipe, const std::string &language)
{
    if (!recipe.model_credit)
        return;
    const CalibrationModelCredit &credit = *recipe.model_credit;
    // An empty field is not looked up, and its separator goes with it
    const auto shown = [&](const std::string &text)
    {
        return text.empty() ? std::string() : recipe.translated(text, language);
    };
    std::string named = shown(credit.title.empty() ? credit.author : credit.title);
    if (!credit.title.empty() && !credit.author.empty())
        // TRN: %1% is the title of an object someone published, %2% the name of the person who made it.
        named = put_in(_u8L("%1% by %2%"), {named, shown(credit.author)});
    std::vector<std::string> parts;
    for (const std::string &part : {named, shown(credit.license), shown(credit.source)})
        if (!part.empty())
            parts.push_back(part);
    const std::string names = list_of(parts);
    const std::string changes = shown(credit.changes);
    if (names.empty() && changes.empty())
        return;
    std::string line;
    if (names.empty() || changes.empty())
        // TRN: The last line of a calibration test's window. %1% is either a list (the object's title, its maker, its
        // license and where it was published) with no period, or one whole sentence that says what preFlight changed.
        line = put_in(_u8L("Calibration object: %1%"), {names.empty() ? changes : names});
    else
        // TRN: The last line of a calibration test's window. %1% is a list (the object's title, its maker, its license
        // and where it was published) with no period. %2% is a whole sentence that says what preFlight changed,
        // and it ends with its own period.
        line = put_in(_u8L("Calibration object: %1%. %2%"), {names, changes});
    rows.push_back(text_row(CalibrationRowKind::Text, CalibrationSection::None, "credit", std::move(line)));
}

// For an extruder the printer does not have: each name whose link is to a setting read by extruder becomes plain text,
// joined to the plain text beside it, and the links that remain are numbered again in their order
void drop_extruder_links(std::vector<CalibrationRow> &rows)
{
    for (CalibrationRow &row : rows)
    {
        std::vector<int> renumbered(row.links.size(), -1);
        std::vector<CalibrationRowLink> kept;
        for (size_t i = 0; i < row.links.size(); ++i)
            if (linked_at(row.links[i], false))
            {
                renumbered[i] = int(kept.size());
                kept.push_back(row.links[i]);
            }
        if (kept.size() == row.links.size())
            continue;
        std::vector<CalibrationRowPart> parts;
        for (CalibrationRowPart &part : row.parts)
        {
            if (part.link >= 0)
                part.link = size_t(part.link) < renumbered.size() ? renumbered[size_t(part.link)] : -1;
            if (part.link < 0 && !parts.empty() && parts.back().link < 0)
                parts.back().text += part.text;
            else
                parts.push_back(std::move(part));
        }
        row.parts = std::move(parts);
        row.links = std::move(kept);
    }
}

} // namespace

std::vector<CalibrationRow> calibration_rows(const Calibration &calibration, const DynamicPrintConfig &presets,
                                             const CalibrationRowsContext &context)
{
    const CalibrationRecipe &recipe = calibration.recipe();
    const CalibrationResolved &resolved = calibration.resolved();
    const std::string &language = context.language;
    std::vector<CalibrationRow> rows;

    rows.push_back(title_row(recipe, context));
    warning_rows(rows, calibration, language);
    // The warning from the check of the last export's G-code, after the warnings of a speed sweep. A setting it names
    // is a link where its name stands.
    if (context.realised)
    {
        CalibrationRow row = make_row(CalibrationRowKind::Warning, CalibrationSection::None,
                                      CalibrationCode::realised_line_unread);
        std::vector<CalibrationNamedSetting> named;
        const std::string text = calibration_reason_text(*context.realised, &recipe, language, named);
        put_named_spans(row, text, named, resolved.extruder);
        rows.push_back(std::move(row));
    }
    const std::vector<std::string> fields = field_ids(recipe, resolved);
    const bool temperature_sweep = sweeps_nozzle_temperature(resolved);
    const bool pressure_advance = sweeps_pressure_advance(resolved);
    // The printer has the test's extruder as the Extruder row reads it; nothing is read or linked at one it does not
    // have
    const size_t extruders = extruder_count(presets);
    const bool extruder_present = has_extruder(presets, resolved.extruder);
    const std::optional<CalibrationPressureAdvancePair> pair = edited_pair(resolved, presets, extruder_present);
    // A Requirement row is listed where a setting can make the test run, and the line of its cause is then its state
    const std::optional<ListedRequirement> requirement = listed_requirement(calibration, pair ? &*pair : nullptr,
                                                                            context.notice);
    std::map<std::string, std::string> problems;
    notice_rows(rows, context.notice, fields, requirement, resolved.extruder, context.first_bed_empty, problems);

    // The fields: the extruder's first, where the printer has more than one or not the committed tool
    if (extruders > 1 || !extruder_present)
        rows.push_back(extruder_row(extruders, resolved.extruder));
    // Firmware cornering, where the file offers the printer's firmware more than one build: the build chooses the fields
    // that follow
    const std::vector<const CalibrationRecipeInForce *> builds = firmware_builds(calibration, presets);
    if (!builds.empty())
        rows.push_back(build_row(builds, build_in_force(calibration)));
    // Under no heading and above the other fields, so that both are in view when the window opens with every heading
    // closed: which Extruder type chooses the test's values, then that the printer keeps the test's acceleration
    if (calibration_variants_by_extruder_type(recipe) && calibration.committed().variant.empty() && extruder_present)
        rows.push_back(extruder_type_row(presets, resolved.extruder));
    if (std::optional<CalibrationRow> note = acceleration_note(calibration, presets))
        rows.push_back(std::move(*note));
    for (const CalibrationParam &param : recipe.params)
        if (has_field(param))
            rows.push_back(parameter_row(param, calibration, presets, context, problems, pair ? &*pair : nullptr,
                                         extruder_present));
    if (resolved.speed_sweep)
    {
        rows.push_back(flow_row(true, calibration, context, problems));
        rows.push_back(flow_row(false, calibration, context, problems));
    }
    rows.push_back(rotation_row(calibration, context, problems));
    const ValuesLayout layout = layout_of(recipe, resolved);
    rows.push_back(derived_row(recipe, resolved, layout));

    // Before you slice: the Requirement row, the notes, then the author's instructions; the heading is left out when no
    // row is under it. A flow test's note comes first on every run, whatever stops the test, and so does the retraction
    // speed test's first instruction.
    std::vector<CalibrationRow> before;
    if (resolved.flow_test)
        before.push_back(text_row(CalibrationRowKind::Generated, CalibrationSection::BeforeYouSlice, "note:watch",
                                  _u8L("Watch this test closely while it prints because it can clog the nozzle. Stop "
                                       "the print at the first sign of the extruder skipping.")));
    if (temperature_sweep)
    {
        if (requirement)
            before.push_back(requirement_row(presets, context, requirement->link, resolved.extruder));
        temperature_notes(before, resolved.extruder);
    }
    else if (pressure_advance)
    {
        if (requirement && pair)
            pressure_advance_requirement(before, *pair, context, requirement->link, resolved.extruder);
        pressure_advance_notes(before, presets, resolved.extruder);
    }
    // Any other action takes its notes from the printer's row. A firmware with no row lists none: the test is refused
    // there, and its notice says why.
    else if (const CalibrationCommandRow *row = swept_row(resolved, presets))
        command_notes(before, calibration, presets, *row);
    const auto instruction_row = [&recipe, &language](size_t i)
    {
        return text_row(CalibrationRowKind::Text, CalibrationSection::BeforeYouSlice,
                        "instruction:" + std::to_string(i + 1), recipe.translated(recipe.instructions[i], language));
    };
    size_t instructions_shown = 0;
    if (const CalibrationStateRow *state = swept_state(resolved))
    {
        // The speed test's first instruction says to run the length test first, so it opens the list
        if (state->id == CalibrationStateId::RetractionSpeed && !recipe.instructions.empty())
            before.push_back(instruction_row(instructions_shown++));
        retraction_notes(before, calibration, *state, language);
    }
    for (size_t i = instructions_shown; i < recipe.instructions.size(); ++i)
        before.push_back(instruction_row(i));
    if (!before.empty())
    {
        rows.push_back(text_row(CalibrationRowKind::Heading, CalibrationSection::BeforeYouSlice, "heading:before",
                                _u8L("Before you slice")));
        rows.insert(rows.end(), std::make_move_iterator(before.begin()), std::make_move_iterator(before.end()));
    }

    rows.push_back(text_row(CalibrationRowKind::Heading, CalibrationSection::SetByThisTest, "heading:set",
                            _u8L("Set by this test")));
    set_rows(rows, calibration);

    rows.push_back(text_row(CalibrationRowKind::Heading, CalibrationSection::ReadThePrint, "heading:read",
                            _u8L("Read the print")));
    read_rows(rows, calibration, presets, language, layout, pair ? &*pair : nullptr, extruder_present, context.filament,
              context.filament_shown);

    run_rows(rows, calibration, presets, context);
    credit_row(rows, recipe, language);
    if (!extruder_present)
        drop_extruder_links(rows);
    return rows;
}

std::string calibration_setting_name(const std::string &key)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    const std::string label = def == nullptr ? std::string() : definition_name(*def);
    if (label.empty())
    {
        // A guard: every key a line of the window refers to has a definition with a label
        DBG_COUNT_LOAD("CAL_ROW_NAME_MISSING");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_NAME_MISSING key=%s", key.c_str());
        return key;
    }
    const std::string name = I18N::translate(label);
    // A label another row carries says too little, and so does a label that is not a name on its own: the group of the
    // key's row goes in front of it, joined as a step of a menu path
    const SettingRow *row = find_setting_row(key);
    const auto shared = keys_per_name().find(label);
    const bool says_too_little = listed_in(GROUPED_KEYS, key) ||
                                 (shared != keys_per_name().end() && shared->second > 1);
    if (row != nullptr && row->group != nullptr && says_too_little)
        return I18N::translate(row->group) + PATH_SEPARATOR + name;
    return name;
}

std::string pressure_advance_setting_name(const std::string &key)
{
    // A line says "Pressure advance is enabled", not "Enable pressure advance is enabled"
    if (key == PRESSURE_ADVANCE_SWITCH_KEY)
        return calibration_setting_name(std::string(PRESSURE_ADVANCE_KEY));
    if (key == HIGH_FLOW_PRESSURE_ADVANCE_SWITCH_KEY)
        return calibration_setting_name(std::string(HIGH_FLOW_PRESSURE_ADVANCE_KEY));
    return calibration_setting_name(key);
}

std::string calibration_offering_id(const CalibrationRecipe &recipe)
{
    return recipe.id + ".obj" + std::to_string(recipe.object_number);
}

int calibration_object_number(const CalibrationSupported &supported, const CalibrationRecipe &recipe)
{
    // A test has one row for each of its files, each with its object's number
    const int number = recipe.object_number;
    const bool listed = std::any_of(supported.begin(), supported.end(),
                                    [&recipe, number](const CalibrationSupportedTest &test)
                                    { return test.id == recipe.id && test.object == number; });
    return listed ? number : 0;
}

std::string calibration_display_title(const CalibrationRecipe &recipe, const std::string &language,
                                      const CalibrationSupported &supported)
{
    const std::string &translated = recipe.translated(recipe.title, language);
    // A title of blanks shows nothing: the test is shown by its id
    const std::string title = translated.find_first_not_of(" \t") == std::string::npos ? recipe.id : translated;
    const int number = calibration_object_number(supported, recipe);
    if (number < 2)
        return title;
    // TRN: The title of a later object of a calibration test, as in "Pressure advance tower (Object 2)". %1% is the
    // test's title and %2% is the object's number in the test's submenu of the Calibration menu.
    return put_in(_u8L("%1% (Object %2%)"), {title, std::to_string(number)});
}

std::vector<CalibrationErrorLine> calibration_error_lines(const Calibration &calibration,
                                                          const DynamicPrintConfig &presets,
                                                          const std::vector<CalibrationNoticeLine> &notice,
                                                          bool first_bed_empty)
{
    // The lines kept: none with no text, and none with the text of an earlier line
    std::vector<const CalibrationNoticeLine *> kept;
    std::set<std::string> texts;
    for (const CalibrationNoticeLine &line : notice)
    {
        const char *skipped = line.text.empty() ? "empty" : !texts.insert(line.text).second ? "repeated" : nullptr;
        if (skipped != nullptr)
        {
            // A line with no text has nothing to show, and a notification is known by its text, so a sentence is shown
            // once
            DBG_COUNT_LOAD("CAL_ERROR_LINE_SKIPPED");
            dbg_log(DBG_ALL, 0., "CALLOCK", "ERROR_LINE_SKIPPED reason=%s", skipped);
            continue;
        }
        kept.push_back(&line);
    }
    // The lines that follow from another line's cause, decided against the lines kept, as the Notice rows leave out
    const FollowOnLines follow_on = follow_on_lines(kept, first_bed_empty);

    // The Requirement row the window lists, by the rule the rows use
    const CalibrationResolved &resolved = calibration.resolved();
    const bool extruder_present = has_extruder(presets, resolved.extruder);
    const std::optional<CalibrationPressureAdvancePair> pair = edited_pair(resolved, presets, extruder_present);
    const std::optional<ListedRequirement> requirement = listed_requirement(calibration, pair ? &*pair : nullptr,
                                                                            notice);

    std::vector<CalibrationErrorLine> lines;
    size_t issues = 0;
    for (const CalibrationNoticeLine *line : kept)
    {
        const std::string &code = line->cause.code;
        // A line that only follows from another line's cause says the same issue twice, and fixing that cause fixes it
        if (follow_on.follows(*line))
            continue;
        if (++issues > ERROR_LINES_SHOWN)
            continue;
        CalibrationErrorLine entry;
        entry.text = line->text;
        if (requirement && code == requirement->code && linked_at(requirement->link, extruder_present))
        {
            entry.link = requirement->link;
            // TRN: The link at the end of an error about a calibration test. A click opens the setting that the
            // sentence before it names.
            entry.link_text = _u8L("Click here to set");
        }
        lines.push_back(std::move(entry));
    }
    if (issues > ERROR_LINES_SHOWN)
    {
        // The issues past the first ones stay rows of the window, and the next one is shown once one of these is fixed
        DBG_COUNT_LOAD("CAL_ERROR_CAPPED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ERROR_CAPPED shown=%zu of=%zu", ERROR_LINES_SHOWN, issues);
    }
    if (!notice.empty() && lines.empty())
    {
        // A guard: a notice that keeps the test from slicing has at least one notification that says why
        DBG_COUNT_LOAD("CAL_ERROR_NO_ENTRY");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ERROR_NO_ENTRY lines=%zu", notice.size());
    }
    return lines;
}

} // namespace Luminary
