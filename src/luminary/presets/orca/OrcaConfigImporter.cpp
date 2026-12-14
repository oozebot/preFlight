///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "OrcaConfigImporter.hpp"
#include "luminary/macro/orca_aliases/OrcaGCodeAliases.hpp"
#include "OrcaKeyMapping.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/io/zip/miniz_extension.hpp"

#include "LocalesUtils.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

#include <boost/algorithm/string/join.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <miniz.h>
#include "nlohmann/json.hpp"

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

namespace Luminary
{

namespace
{

// The internal key under which a print profile keeps the text the bundle gave one of these Orca keys, until the
// profile has its parent's values
const char *const KEPT_SUPPORT_TYPE = "_orca_support_type";
const char *const KEPT_SUPPORT_STYLE = "_orca_support_style";
const char *const KEPT_IRONING_TYPE = "_orca_ironing_type";

// An acceleration Orca can write as a percent: the internal key that keeps its text, the preFlight setting it sets
// and the setting it is a share of
struct PercentAcceleration
{
    const char *orca_key;
    const char *kept_key;
    const char *preflight_key;
    const char *base_key;
};

// The outer wall comes before the bridge, whose share is of the outer wall's resolved value
const PercentAcceleration PERCENT_ACCELERATIONS[] = {
    {"sparse_infill_acceleration", "_orca_percent_sparse_infill_acceleration", "infill_acceleration",
     "default_acceleration"},
    {"internal_solid_infill_acceleration", "_orca_percent_internal_solid_infill_acceleration",
     "solid_infill_acceleration", "default_acceleration"},
    {"top_surface_acceleration", "_orca_percent_top_surface_acceleration", "top_solid_infill_acceleration",
     "default_acceleration"},
    {"initial_layer_acceleration", "_orca_percent_initial_layer_acceleration", "first_layer_acceleration",
     "default_acceleration"},
    {"inner_wall_acceleration", "_orca_percent_inner_wall_acceleration", "perimeter_acceleration",
     "default_acceleration"},
    {"outer_wall_acceleration", "_orca_percent_outer_wall_acceleration", "external_perimeter_acceleration",
     "default_acceleration"},
    {"travel_acceleration", "_orca_percent_travel_acceleration", "travel_acceleration", "default_acceleration"},
    {"bridge_acceleration", "_orca_percent_bridge_acceleration", "bridge_acceleration",
     "external_perimeter_acceleration"},
};

// The kept-text key of an Orca acceleration that can be a percent, or null for any other key
const char *kept_percent_key(const std::string &orca_key)
{
    for (const PercentAcceleration &acceleration : PERCENT_ACCELERATIONS)
        if (orca_key == acceleration.orca_key)
            return acceleration.kept_key;
    return nullptr;
}

// Whether a bundle's value is "nil", or a list of nothing but "nil": the value is the parent's
bool is_nil(const nlohmann::json &value)
{
    if (value.is_string())
        return value.get<std::string>() == "nil";
    if (!value.is_array())
        return false;
    for (const nlohmann::json &element : value)
        if (!element.is_string() || element.get<std::string>() != "nil")
            return false;
    return true;
}

// The numbers below are read and written with a decimal point, whatever language the application runs in. The C
// library's own functions follow the language, which writes a decimal comma in most of them.

// A number the bundle gives as text. Spaces and tabs around it are ignored; a text that is not wholly a finite number
// throws.
double orca_number(const std::string &text)
{
    const size_t first = text.find_first_not_of(" \t");
    const std::string number = first == std::string::npos
                                   ? std::string()
                                   : text.substr(first, text.find_last_not_of(" \t") - first + 1);
    size_t parsed = 0;
    const double value = string_to_double_decimal_point(number, &parsed);
    if (parsed == 0 || parsed != number.size() || !std::isfinite(value))
        throw std::invalid_argument("not a number: " + text);
    return value;
}

// A number with up to four significant digits, as printf's "%.4g" writes it in the C locale
std::string four_digit_text(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(4) << value;
    return out.str();
}

// A number with six decimals, as std::to_string writes it in the C locale
std::string six_decimal_text(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(6) << value;
    return out.str();
}

// The text of a setting that holds whole numbers, one or a list, with each element written as a plain whole number. A
// load reads such a setting only up to the first character that is not a digit, so "0.2" would be 0 and "1e3" would
// be 1. An element that does not read wholly as a whole number within the integer range throws; "20.0" is 20. "nil"
// and an empty element are left for the setting to read. The text of any other setting is returned as it is.
std::string whole_number_text(const std::string &key, const std::string &value)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    if (def == nullptr || (def->type != coInt && def->type != coInts))
        return value;
    std::string out;
    size_t start = 0;
    while (true)
    {
        const size_t comma = def->type == coInts ? value.find(',', start) : std::string::npos;
        std::string element = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const size_t first = element.find_first_not_of(" \t");
        if (first == std::string::npos)
            element.clear();
        else
            element = element.substr(first, element.find_last_not_of(" \t") - first + 1);
        if (element.empty() || element == "nil")
            out += element;
        else
        {
            size_t parsed = 0;
            const double number = string_to_double_decimal_point(element, &parsed);
            if (parsed != element.size() || !std::isfinite(number) || number != std::floor(number) ||
                number < double(std::numeric_limits<int>::min()) || number > double(std::numeric_limits<int>::max()))
                throw std::runtime_error("not a whole number: " + element);
            out += std::to_string(static_cast<long long>(number));
        }
        if (comma == std::string::npos)
            break;
        out += ',';
        start = comma + 1;
    }
    return out;
}

// Sets the key from its text as a load reads it. A text the setting refuses throws and leaves the config as it was,
// so a profile's config holds exactly the keys its file stored. A key that no setting has, which a load skips
// without a word, throws as well, and so does a number with a fraction for a setting that holds whole numbers.
void set_from_text(DynamicPrintConfig &config, const std::string &key, const std::string &value)
{
    DynamicPrintConfig set;
    set.set_deserialize_strict(key, whole_number_text(key, value));
    if (set.keys().empty())
        throw std::runtime_error("no setting takes " + key);
    for (const std::string &set_key : set.keys())
        config.set_key_value(set_key, set.option(set_key)->clone());
}

// Counts and logs a value of the bundle that the preFlight setting refused, and lists its Orca key among the keys not
// imported. The setting keeps what the profile would have without that value: its parent's, or the default.
void note_refused(const std::string &orca_key, const std::string &value, const std::string &profile_name,
                  const std::string &error, OrcaConfigImporter::ImportResult &result)
{
    DBG_COUNT_LOAD("ORCA_VALUE_REFUSED");
    BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_VALUE_REFUSED reason=" << orca_key << " name=" << profile_name
                               << " value=\"" << value << "\" error=" << error;
    result.dropped_keys.push_back(orca_key);
}

// A refused list or object is written out in the log only when it nests no deeper than this. Writing a value out
// recurses once for each level, and a bundle can nest a value deep enough to overflow the stack.
constexpr size_t refused_value_max_depth = 32;

// Whether a list or an object nests more than max_depth levels deep, counting itself as the first. The walk keeps the
// lists and objects it is inside in a list of its own instead of recursing, and stops once that list passes
// max_depth, so a value of any depth is measured safely.
bool nests_deeper_than(const nlohmann::json &value, size_t max_depth)
{
    if (!value.is_structured())
        return false;
    // Each list or object entered, the outermost first, with the next of its elements to look at
    std::vector<std::pair<const nlohmann::json *, nlohmann::json::const_iterator>> inside{{&value, value.cbegin()}};
    while (!inside.empty())
    {
        if (inside.size() > max_depth)
            return true;
        auto &[node, next] = inside.back();
        if (next == node->cend())
        {
            inside.pop_back();
            continue;
        }
        const nlohmann::json &element = *next;
        ++next;
        if (element.is_structured())
            inside.emplace_back(&element, element.cbegin());
    }
    return false;
}

// Refuses a value as note_refused does, with the bundle's own value. It is logged as its JSON text, except a list or
// an object nested deeper than refused_value_max_depth, which is logged by its type alone and counted on its own.
void note_refused_json(const std::string &orca_key, const nlohmann::json &value, const std::string &profile_name,
                       const std::string &error, OrcaConfigImporter::ImportResult &result)
{
    if (!nests_deeper_than(value, refused_value_max_depth))
    {
        note_refused(orca_key, value.dump(), profile_name, error, result);
        return;
    }
    DBG_COUNT_LOAD("ORCA_VALUE_TOO_DEEP");
    BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_VALUE_TOO_DEEP reason=" << orca_key << " name=" << profile_name
                               << " type=" << value.type_name();
    note_refused(orca_key,
                 std::string(value.type_name()) + " nested deeper than " + std::to_string(refused_value_max_depth) +
                     " levels",
                 profile_name, error, result);
}

// The kept text of an Orca key, empty when neither the profile nor a parent in the bundle gave one. The internal key
// is removed.
std::string take_kept(DynamicPrintConfig &config, const char *kept_key)
{
    std::string text;
    if (const auto *kept = config.opt<ConfigOptionString>(kept_key))
        text = kept->value;
    config.erase(kept_key);
    return text;
}

// Counts and logs a kept Orca value that no rule reads, which leaves the settings it decides as they are
void note_unread(const char *orca_key, const std::string &value, const std::string &profile_name)
{
    DBG_COUNT_LOAD("ORCA_VALUE_UNREAD");
    BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_VALUE_UNREAD reason=" << orca_key << " name=" << profile_name
                               << " value=\"" << value << "\"";
}

// Orca irons whenever the ironing type is not "no ironing", so the type sets both ironing and ironing_type
void apply_ironing_type(DynamicPrintConfig &config, const std::string &profile_name)
{
    const std::string type = take_kept(config, KEPT_IRONING_TYPE);
    if (type.empty())
        return;
    if (type == "no ironing")
    {
        config.set_key_value("ironing", new ConfigOptionBool(false));
        return;
    }
    static const std::pair<const char *, IroningType> ironing_types[] = {{"top", IroningType::TopSurfaces},
                                                                         {"topmost", IroningType::TopmostOnly},
                                                                         {"solid", IroningType::AllSolid}};
    for (const auto &[name, ironing_type] : ironing_types)
        if (type == name)
        {
            config.set_key_value("ironing", new ConfigOptionBool(true));
            config.set_key_value("ironing_type", new ConfigOptionEnum<IroningType>(ironing_type));
            return;
        }
    note_unread("ironing_type", type, profile_name);
}

// Orca's support type says whether supports are generated automatically: its manual types generate them only inside
// support enforcers. With the style "default", or no style given, the tree types have organic supports and the normal
// types grid ones, and Orca prints an organic style under a normal type as grid. A profile that gives no type has
// Orca's default type, normal(auto), and keeps its automatic switch as it is. The older type "hybrid(auto)" is
// tree(auto) with Orca's hybrid tree style, which preFlight does not have: that style is refused and the profile keeps
// the style it has without it. A profile whose type is not known keeps its support settings as they are.
void apply_support_type(DynamicPrintConfig &config, const std::string &profile_name,
                        OrcaConfigImporter::ImportResult &result)
{
    std::string type = take_kept(config, KEPT_SUPPORT_TYPE);
    const std::string style = take_kept(config, KEPT_SUPPORT_STYLE);
    if (type.empty())
    {
        if (style == "organic")
            config.set_key_value("support_material_style", new ConfigOptionEnum<SupportMaterialStyle>(smsGrid));
        return;
    }
    // Older bundles name the manual types "normal" and "tree"
    if (type == "normal")
        type = "normal(manual)";
    else if (type == "tree")
        type = "tree(manual)";
    const bool hybrid = type == "hybrid(auto)";
    if (hybrid)
        type = "tree(auto)";
    const bool tree = type == "tree(auto)" || type == "tree(manual)";
    const bool manual = type == "normal(manual)" || type == "tree(manual)";
    if (!tree && !manual && type != "normal(auto)")
    {
        note_unread("support_type", type, profile_name);
        return;
    }
    config.set_key_value("support_material_auto", new ConfigOptionBool(!manual));
    if (hybrid)
    {
        note_refused("support_style", "tree_hybrid", profile_name, "preFlight has no hybrid tree style", result);
        return;
    }
    if (style.empty() || style == "default" || (!tree && style == "organic"))
        config.set_key_value("support_material_style",
                             new ConfigOptionEnum<SupportMaterialStyle>(tree ? smsOrganic : smsGrid));
}

// Each acceleration the profile has as a percent, its own or a parent's, becomes that share of its base as the
// profile has it after inheritance, rounded to a whole number; any share of a base of 0 is 0. A number keeps its value.
void resolve_percent_accelerations(DynamicPrintConfig &config, const std::string &profile_name)
{
    for (const PercentAcceleration &acceleration : PERCENT_ACCELERATIONS)
    {
        const std::string text = take_kept(config, acceleration.kept_key);
        if (text.empty())
            continue;
        const std::string number = text.substr(0, text.size() - 1);
        size_t parsed = 0;
        const double percent = string_to_double_decimal_point(number, &parsed);
        const auto *base = config.option<ConfigOptionFloat>(acceleration.base_key);
        if (parsed == 0 || parsed != number.size() || !std::isfinite(percent) || base == nullptr)
        {
            note_unread(acceleration.orca_key, text, profile_name);
            continue;
        }
        try
        {
            set_from_text(config, acceleration.preflight_key,
                          std::to_string(static_cast<long long>(std::round(base->value * percent / 100.))));
        }
        catch (const std::exception &)
        {
            note_unread(acceleration.orca_key, text, profile_name);
        }
    }
}

// Removes every kept text from a profile, as the defaults a stored profile is laid over take no key they do not
// define
void erase_kept(DynamicPrintConfig &config)
{
    for (const char *kept_key : {KEPT_SUPPORT_TYPE, KEPT_SUPPORT_STYLE, KEPT_IRONING_TYPE})
        config.erase(kept_key);
    for (const PercentAcceleration &acceleration : PERCENT_ACCELERATIONS)
        config.erase(acceleration.kept_key);
}

} // namespace

// -----------------------------------------------------------------------
// Manifest parsing
// -----------------------------------------------------------------------

OrcaConfigImporter::BundleManifest OrcaConfigImporter::parse_manifest(const std::string &json_content)
{
    BundleManifest manifest;
    try
    {
        auto j = nlohmann::json::parse(json_content);
        manifest.bundle_id = j.value("bundle_id", "");
        manifest.bundle_type = j.value("bundle_type", "");
        manifest.printer_preset_name = j.value("printer_preset_name", "");
        manifest.version = j.value("version", "");

        if (j.contains("printer_config") && j["printer_config"].is_array())
            for (const auto &v : j["printer_config"])
                manifest.printer_configs.push_back(v.get<std::string>());

        if (j.contains("filament_config") && j["filament_config"].is_array())
            for (const auto &v : j["filament_config"])
                manifest.filament_configs.push_back(v.get<std::string>());

        if (j.contains("process_config") && j["process_config"].is_array())
            for (const auto &v : j["process_config"])
                manifest.process_configs.push_back(v.get<std::string>());
    }
    catch (const std::exception &e)
    {
        BOOST_LOG_TRIVIAL(error) << "OrcaImporter: Failed to parse manifest: " << e.what();
    }
    return manifest;
}

// -----------------------------------------------------------------------
// ZIP helpers
// -----------------------------------------------------------------------

std::string OrcaConfigImporter::read_zip_entry(void *zip_ptr, const std::string &entry_name)
{
    auto *zip = static_cast<mz_zip_archive *>(zip_ptr);

    int index = mz_zip_reader_locate_file(zip, entry_name.c_str(), nullptr, 0);
    if (index < 0)
        return {};

    size_t uncompressed_size = 0;
    void *data = mz_zip_reader_extract_to_heap(zip, (mz_uint) index, &uncompressed_size, 0);
    if (!data)
        return {};

    std::string result(static_cast<const char *>(data), uncompressed_size);
    mz_free(data);
    return result;
}

// -----------------------------------------------------------------------
// GCode placeholder translation
// -----------------------------------------------------------------------

std::string OrcaConfigImporter::translate_gcode(const std::string &orca_gcode, const std::string &profile_name,
                                                const std::string &field_name, std::vector<std::string> &warnings)
{
    std::string result = orca_gcode;

    // preFlight's PlaceholderParser natively supports both [bracket] (legacy) and
    // {brace} syntax, and resolves Orca key names via the alias map in
    // OrcaGCodeAliases. So we do NOT convert [brackets] to {braces} here.
    //
    // The one case that still needs fixup: {brace} syntax with a vector variable but no
    // index. The brace-syntax parser requires an explicit index for vectors (unlike the
    // bracket-syntax parser which defaults to current_extruder_id). Some Orca profiles
    // use {brace} syntax directly, so we append [0] where needed.

    const auto &aliases = orca_gcode_aliases();

    try
    {
        std::regex brace_pattern(R"(\{([a-z_][a-z_0-9]*)\})");
        std::string out;
        auto it = std::sregex_iterator(result.begin(), result.end(), brace_pattern);
        auto end = std::sregex_iterator();
        size_t last_pos = 0;
        for (; it != end; ++it)
        {
            const std::smatch &m = *it;
            out.append(result, last_pos, m.position() - last_pos);
            std::string key = m[1].str();

            // Look up the config definition, resolving Orca aliases if needed
            const auto *optdef = print_config_def.get(key);
            if (optdef == nullptr)
            {
                auto alias_it = aliases.find(key);
                if (alias_it != aliases.end())
                    optdef = print_config_def.get(alias_it->second);
            }

            if (optdef && !optdef->is_scalar())
                out += "{" + key + "[0]}";
            else
                out += m[0].str();
            last_pos = m.position() + m.length();
        }
        out.append(result, last_pos);
        result = std::move(out);
    }
    catch (...)
    {
    }

    // Warn about Orca-specific placeholders that have no preFlight equivalent.
    // Check both [bracket] and {brace} syntax since either may be present.
    static const std::set<std::string> orca_specific = {"flush_length",
                                                        "timelapse_pos_x",
                                                        "timelapse_pos_y",
                                                        "outer_wall_volumetric_speed",
                                                        "first_flush_volume",
                                                        "second_flush_volume",
                                                        "old_filament_e_feedrate",
                                                        "new_filament_e_feedrate",
                                                        "old_retract_length_toolchange",
                                                        "new_retract_length_toolchange"};

    for (const auto &ph : orca_specific)
    {
        std::string brace_search = "{" + ph + "}";
        std::string bracket_search = "[" + ph + "]";
        if (result.find(brace_search) != std::string::npos || result.find(bracket_search) != std::string::npos)
        {
            warnings.push_back(profile_name + ": Orca-only placeholder '" + ph + "' in " + field_name +
                               " has no preFlight equivalent");
        }
    }

    return result;
}

// -----------------------------------------------------------------------
// Bed temperature lossy mapping
// -----------------------------------------------------------------------

// Whether an Orca plate temperature's text is 0 however it is written ("0", "00", "0.0", " 0 "). Read without the
// locale, so "0.0" is 0 whatever the decimal separator.
static bool is_zero_plate_temperature(const std::string &text)
{
    size_t begin = text.find_first_not_of(" \t");
    size_t end = text.find_last_not_of(" \t");
    if (begin == std::string::npos)
        return false;
    if (text[begin] == '+' || text[begin] == '-')
        ++begin;
    bool digit = false;
    bool point = false;
    for (size_t i = begin; i <= end; ++i)
    {
        if (text[i] == '0')
            digit = true;
        else if (text[i] == '.' && !point)
            point = true;
        else
            return false;
    }
    return digit;
}

bool OrcaConfigImporter::map_bed_temperatures(const nlohmann::json &j, DynamicPrintConfig &config,
                                              bool is_initial_layer, const std::string &profile_name,
                                              ImportResult &result)
{
    // Priority order: hot_plate > textured_plate > supertack > eng_plate > textured_cool > cool_plate
    static const std::vector<std::string> plate_keys = {"hot_plate_temp",           "textured_plate_temp",
                                                        "supertack_plate_temp",     "eng_plate_temp",
                                                        "textured_cool_plate_temp", "cool_plate_temp"};

    const std::string suffix = is_initial_layer ? "_initial_layer" : "";
    const std::string pf_key = is_initial_layer ? "first_layer_bed_temperature" : "bed_temperature";

    std::string selected_plate;
    std::string selected_temp;
    std::vector<std::pair<std::string, std::string>> all_temps; // For lossy report
    // A plate the profile sets to 0: in Orca either "not heated" or "does not suit this plate"
    bool zero_stated = false;

    for (const auto &plate_key : plate_keys)
    {
        std::string full_key = plate_key + suffix;
        if (!j.contains(full_key))
            continue;

        const auto &val = j[full_key];
        std::string temp_str;
        if (val.is_array() && !val.empty())
        {
            if (val[0].is_string())
                temp_str = val[0].get<std::string>();
            else if (val[0].is_number())
                temp_str = std::to_string(val[0].get<int>());
        }
        else if (val.is_string())
        {
            temp_str = val.get<std::string>();
        }
        else if (val.is_number())
        {
            temp_str = std::to_string(val.get<int>());
        }

        // nil, empty text and a value that is neither text nor a number state no temperature
        if (temp_str.empty() || temp_str == "nil")
            continue;
        if (is_zero_plate_temperature(temp_str))
        {
            zero_stated = true;
            continue;
        }
        all_temps.emplace_back(plate_key, temp_str);
        if (selected_plate.empty())
        {
            selected_plate = plate_key;
            selected_temp = temp_str;
        }
    }

    // Every plate the profile states is at 0, so Orca heats the build plate on none of them. The profile's own 0 is
    // written, so that it wins over a parent's temperature.
    if (selected_temp.empty())
    {
        if (!zero_stated)
            return false;
        set_from_text(config, pf_key, "0");
        DBG_COUNT_LOAD("ORCA_BED_ZERO_OWN");
        return true;
    }

    try
    {
        set_from_text(config, pf_key, selected_temp);
    }
    catch (const std::exception &e)
    {
        note_refused(selected_plate + suffix, selected_temp, profile_name, e.what(), result);
        return false;
    }

    // Report the fold only when a plate it did not use holds another temperature
    const bool temperatures_differ = std::any_of(all_temps.begin() + 1, all_temps.end(),
                                                 [&selected_temp](const auto &plate)
                                                 { return plate.second != selected_temp; });
    if (temperatures_differ)
    {
        std::string detail = profile_name + ": " + pf_key + ": used " + selected_plate + " (" + selected_temp + "C)";
        for (size_t i = 1; i < all_temps.size(); ++i)
            detail += ", ignored " + all_temps[i].first + " (" + all_temps[i].second + "C)";
        result.lossy_mappings.push_back(detail);
    }
    return false;
}

// -----------------------------------------------------------------------
// JSON profile parsing + key mapping
// -----------------------------------------------------------------------

int OrcaConfigImporter::parse_and_map_profile(const std::string &json_content, Preset::Type preset_type,
                                              DynamicPrintConfig &out_config, const std::string &profile_name,
                                              ImportResult &result, bool *bed_not_heated)
{
    int mapped_count = 0;

    try
    {
        auto j = nlohmann::json::parse(json_content);
        const OrcaKeyMapper &mapper = OrcaKeyMapper::instance();

        // GCode field names that need placeholder translation
        static const std::set<std::string> gcode_fields = {
            "machine_start_gcode",
            "machine_end_gcode",
            "before_layer_change_gcode",
            "layer_change_gcode",
            "change_filament_gcode",
            "filament_start_gcode",
            "filament_end_gcode",
            "template_custom_gcode",
            "machine_pause_gcode",
            "printing_by_object_gcode",
            // preFlight names too, in case they appear
            "start_gcode",
            "end_gcode",
            "before_layer_gcode",
            "layer_gcode",
            "toolchange_gcode",
            "start_filament_gcode",
            "end_filament_gcode",
        };

        // Handle bed temperatures specially for filament profiles
        if (preset_type == Preset::TYPE_FILAMENT)
        {
            // Both layer kinds are folded, each on its own
            const bool other_layers_off = map_bed_temperatures(j, out_config, false, profile_name, result);
            const bool first_layer_off = map_bed_temperatures(j, out_config, true, profile_name, result);
            if (bed_not_heated != nullptr)
                *bed_not_heated = other_layers_off || first_layer_off;

            // Handle shrinkage compensation: Orca uses 100% = no shrinkage, preFlight uses 0% = no compensation.
            // filament_shrink (Orca XY) maps to both filament_shrinkage_compensation_x and _y.
            // filament_shrinkage_compensation_z also needs the same value conversion.
            // A text that is not a number throws, and the value is refused.
            auto convert_shrinkage = [](const nlohmann::json &val) -> std::string
            {
                std::string csv;
                // Convert: pf = 100 - orca, written with up to four significant digits
                auto convert_number = [](double orca_val) -> std::string
                {
                    return four_digit_text(100.0 - orca_val);
                };
                auto convert_one = [&convert_number](const std::string &s) -> std::string
                {
                    // Strip trailing '%' if present, then parse the number
                    std::string num_str = s;
                    if (!num_str.empty() && num_str.back() == '%')
                        num_str.pop_back();
                    return convert_number(orca_number(num_str));
                };

                if (val.is_array())
                {
                    for (size_t i = 0; i < val.size(); ++i)
                    {
                        if (i > 0)
                            csv += ",";
                        if (val[i].is_string())
                            csv += convert_one(val[i].get<std::string>());
                        else if (val[i].is_number())
                            csv += convert_number(val[i].get<double>());
                        else
                            csv += "0";
                    }
                }
                else if (val.is_string())
                {
                    csv = convert_one(val.get<std::string>());
                }
                else if (val.is_number())
                {
                    csv = convert_number(val.get<double>());
                }
                return csv;
            };

            // A nil shrinkage is the parent's
            if (j.contains("filament_shrink") && !is_nil(j["filament_shrink"]))
            {
                try
                {
                    const std::string pf_val = convert_shrinkage(j["filament_shrink"]);
                    if (!pf_val.empty())
                    {
                        set_from_text(out_config, "filament_shrinkage_compensation_x", pf_val);
                        set_from_text(out_config, "filament_shrinkage_compensation_y", pf_val);
                        mapped_count += 2;
                    }
                }
                catch (const std::exception &e)
                {
                    note_refused_json("filament_shrink", j["filament_shrink"], profile_name, e.what(), result);
                }
            }

            if (j.contains("filament_shrinkage_compensation_z") && !is_nil(j["filament_shrinkage_compensation_z"]))
            {
                try
                {
                    const std::string pf_val = convert_shrinkage(j["filament_shrinkage_compensation_z"]);
                    if (!pf_val.empty())
                    {
                        set_from_text(out_config, "filament_shrinkage_compensation_z", pf_val);
                        ++mapped_count;
                    }
                }
                catch (const std::exception &e)
                {
                    note_refused_json("filament_shrinkage_compensation_z", j["filament_shrinkage_compensation_z"],
                                      profile_name, e.what(), result);
                }
            }
        }

        // Handle printable_area -> bed_shape specially (JSON array of "XxY" strings -> CSV)
        if (preset_type == Preset::TYPE_PRINTER && j.contains("printable_area") && j["printable_area"].is_array())
        {
            std::string bed_shape;
            for (size_t i = 0; i < j["printable_area"].size(); ++i)
            {
                if (i > 0)
                    bed_shape += ",";
                bed_shape += j["printable_area"][i].get<std::string>();
            }
            if (!bed_shape.empty())
            {
                try
                {
                    set_from_text(out_config, "bed_shape", bed_shape);
                    ++mapped_count;
                }
                catch (const std::exception &e)
                {
                    note_refused("printable_area", bed_shape, profile_name, e.what(), result);
                }
            }
        }

        // Handle support Z distances specially for print profiles (Orca float mm -> preFlight enum).
        if (preset_type == Preset::TYPE_PRINT)
        {
            auto parse_z_distance = [](const nlohmann::json &val) -> double
            {
                if (val.is_number())
                    return val.get<double>();
                if (val.is_string())
                {
                    try
                    {
                        return orca_number(val.get<std::string>());
                    }
                    catch (...)
                    {
                    }
                }
                if (val.is_array() && !val.empty())
                {
                    if (val[0].is_number())
                        return val[0].get<double>();
                    if (val[0].is_string())
                    {
                        try
                        {
                            return orca_number(val[0].get<std::string>());
                        }
                        catch (...)
                        {
                        }
                    }
                }
                return -1.0; // sentinel: parse failed
            };

            // Top contact: use "custom" enum + set the custom distance float for precise mapping. A nil distance is
            // the parent's; one that is not a number is refused.
            if (j.contains("support_top_z_distance") && !is_nil(j["support_top_z_distance"]))
            {
                double dist = parse_z_distance(j["support_top_z_distance"]);
                if (dist < 0.0)
                    note_refused_json("support_top_z_distance", j["support_top_z_distance"], profile_name,
                                      "not a distance", result);
                else
                {
                    try
                    {
                        if (dist < 0.001)
                        {
                            set_from_text(out_config, "support_material_contact_distance", "no_gap");
                        }
                        else
                        {
                            set_from_text(out_config, "support_material_contact_distance", "custom");
                            set_from_text(out_config, "support_material_contact_distance_custom",
                                          float_to_string_decimal_point(dist));
                        }
                        ++mapped_count;
                    }
                    catch (const std::exception &e)
                    {
                        note_refused_json("support_top_z_distance", j["support_top_z_distance"], profile_name, e.what(),
                                          result);
                    }
                }
            }

            // Bottom contact: no "custom" option, use thresholds. A nil distance is the parent's; one that is not a
            // number is refused.
            if (j.contains("support_bottom_z_distance") && !is_nil(j["support_bottom_z_distance"]))
            {
                double dist = parse_z_distance(j["support_bottom_z_distance"]);
                if (dist < 0.0)
                    note_refused_json("support_bottom_z_distance", j["support_bottom_z_distance"], profile_name,
                                      "not a distance", result);
                else
                {
                    try
                    {
                        std::string enum_val;
                        if (dist < 0.05)
                            enum_val = "no_gap";
                        else if (dist < 0.15)
                            enum_val = "half_layer";
                        else
                            enum_val = "full_layer";
                        set_from_text(out_config, "support_material_bottom_contact_distance", enum_val);
                        ++mapped_count;
                    }
                    catch (const std::exception &e)
                    {
                        note_refused_json("support_bottom_z_distance", j["support_bottom_z_distance"], profile_name,
                                          e.what(), result);
                    }
                }
            }
        }

        // Iterate all JSON keys
        for (auto &[key, value] : j.items())
        {
            // Skip metadata and specially-handled keys
            if (key == "name" || key == "inherits" || key == "version" || key == "from" || key == "is_custom_defined" ||
                key == "setting_id" || key == "printable_area")
                continue;

            // Skip bed temperature and shrinkage compensation keys for filaments (handled above)
            if (preset_type == Preset::TYPE_FILAMENT &&
                (key.find("_plate_temp") != std::string::npos || key == "filament_shrink" ||
                 key == "filament_shrinkage_compensation_z"))
                continue;

            // Skip support Z distance keys for print profiles (handled above)
            if (preset_type == Preset::TYPE_PRINT &&
                (key == "support_top_z_distance" || key == "support_bottom_z_distance"))
                continue;

            // A print profile keeps the support type, the support style and the ironing type as the bundle gave them,
            // for the rules that read them once the profile has its parent's values. The style is mapped below as
            // well. The support type has no setting of its own, and a kept ironing type sets ironing and its type
            // through its rule alone, as preFlight's ironing type has no "no ironing".
            if (preset_type == Preset::TYPE_PRINT &&
                (key == "support_type" || key == "support_style" || key == "ironing_type"))
            {
                bool kept = false;
                if (value.is_string() && value.get<std::string>() != "nil")
                {
                    const char *kept_key = key == "support_type"    ? KEPT_SUPPORT_TYPE
                                           : key == "support_style" ? KEPT_SUPPORT_STYLE
                                                                    : KEPT_IRONING_TYPE;
                    out_config.set_key_value(kept_key, new ConfigOptionString(value.get<std::string>()));
                    kept = true;
                }
                if (key == "support_type" || (key == "ironing_type" && kept))
                    continue;
            }

            // A print profile keeps the text of each acceleration that can be a percent, for the rule that resolves
            // it once the profile has its parent's values. A percent is not stored here. Any other value is stored
            // as usual and keeps an empty text, so a parent's percent does not replace it. A nil value is the
            // parent's and keeps nothing.
            if (preset_type == Preset::TYPE_PRINT)
                if (const char *kept_key = kept_percent_key(key))
                {
                    const bool nil = is_nil(value);
                    const bool percent = value.is_string() && !value.get<std::string>().empty() &&
                                         value.get<std::string>().back() == '%';
                    if (!nil)
                        out_config.set_key_value(kept_key,
                                                 new ConfigOptionString(percent ? value.get<std::string>() : ""));
                    if (percent)
                        continue;
                }

            if (mapper.is_ignored(key, preset_type))
                continue;

            if (mapper.is_orca_only(key, preset_type))
            {
                result.dropped_keys.push_back(key);
                continue;
            }

            // Convert JSON value to string
            std::string str_value;
            if (value.is_string())
            {
                if (value.get<std::string>() == "nil")
                    continue; // "nil" means "use default" - skip entirely
                str_value = value.get<std::string>();
            }
            else if (value.is_array())
            {
                // Check if ALL elements are "nil" - if so, skip the key entirely
                // (means "use printer/system default" in Orca)
                bool all_nil = true;
                for (const auto &elem : value)
                {
                    if (!elem.is_string() || elem.get<std::string>() != "nil")
                    {
                        all_nil = false;
                        break;
                    }
                }
                if (all_nil)
                    continue; // Skip - default config already has correct values

                // G-code arrays need special handling: the strings contain ';' (G-code comments)
                // that deserialize would split on, destroying the G-code. Set directly to
                // bypass the serialize/deserialize roundtrip.
                if (gcode_fields.count(key) > 0)
                {
                    std::vector<std::string> gcode_strings;
                    for (const auto &elem : value)
                    {
                        if (elem.is_string() && elem.get<std::string>() != "nil")
                            gcode_strings.push_back(elem.get<std::string>());
                        else
                            gcode_strings.push_back("");
                    }

                    // Translate Orca placeholders to preFlight format
                    for (auto &s : gcode_strings)
                        s = translate_gcode(s, profile_name, key, result.gcode_warnings);

                    // Map the key name (e.g. filament_start_gcode -> start_filament_gcode)
                    auto [pf_key, pf_val_unused] = mapper.map_key_value(key, "", preset_type);
                    if (pf_key.empty())
                    {
                        result.dropped_keys.push_back(key);
                        continue;
                    }

                    try
                    {
                        // Filament G-code fields (start_filament_gcode, end_filament_gcode) are
                        // coStrings (one entry per extruder). Printer-level G-code fields
                        // (start_gcode, end_gcode, etc.) are coString (singular).
                        const ConfigOptionDef *opt_def = print_config_def.get(pf_key);
                        if (opt_def && opt_def->type == coStrings)
                            out_config.set_key_value(pf_key, new ConfigOptionStrings(std::move(gcode_strings)));
                        else
                            out_config.set_key_value(pf_key, new ConfigOptionString(boost::join(gcode_strings, "\n")));
                        ++mapped_count;
                    }
                    catch (const std::exception &e)
                    {
                        note_refused_json(key, value, profile_name, e.what(), result);
                    }
                    continue;
                }

                // Any array targeting a ConfigOptionStrings option must be set directly.
                // The generic comma-separated path below feeds into set_deserialize_strict,
                // which calls unescape_strings_cstyle - that splits on ';' and interprets '\'
                // as escape sequences, corrupting values that contain those characters.
                {
                    auto [pf_key_peek, unused] = mapper.map_key_value(key, "", preset_type);
                    const ConfigOptionDef *opt_def = pf_key_peek.empty() ? nullptr : print_config_def.get(pf_key_peek);
                    if (opt_def && opt_def->type == coStrings)
                    {
                        std::vector<std::string> strings;
                        for (const auto &elem : value)
                        {
                            if (elem.is_string())
                            {
                                std::string s = elem.get<std::string>();
                                if (s != "nil")
                                    strings.push_back(std::move(s));
                                else
                                    strings.push_back("");
                            }
                            else if (elem.is_number_float())
                                strings.push_back(six_decimal_text(elem.get<double>()));
                            else if (elem.is_number_integer())
                                strings.push_back(std::to_string(elem.get<int>()));
                            else
                                strings.push_back("");
                        }

                        try
                        {
                            out_config.set_key_value(pf_key_peek, new ConfigOptionStrings(std::move(strings)));
                            ++mapped_count;
                        }
                        catch (const std::exception &e)
                        {
                            note_refused_json(key, value, profile_name, e.what(), result);
                        }
                        continue;
                    }
                }

                // Convert array to comma-separated values (preFlight format for multi-value options)
                for (size_t i = 0; i < value.size(); ++i)
                {
                    std::string elem_str;
                    if (value[i].is_string())
                    {
                        std::string elem = value[i].get<std::string>();
                        // If a single element in a mixed array is "nil", use empty
                        // (for nullable options like ConfigOptionFloatsNullable)
                        if (elem != "nil")
                            elem_str = elem;
                    }
                    else if (value[i].is_number_float())
                    {
                        elem_str = six_decimal_text(value[i].get<double>());
                    }
                    else if (value[i].is_number_integer())
                    {
                        elem_str = std::to_string(value[i].get<int>());
                    }
                    else if (value[i].is_boolean())
                    {
                        elem_str = value[i].get<bool>() ? "1" : "0";
                    }
                    if (!str_value.empty())
                        str_value += ",";
                    str_value += elem_str;
                }
            }
            else if (value.is_number_float())
            {
                str_value = six_decimal_text(value.get<double>());
            }
            else if (value.is_number_integer())
            {
                str_value = std::to_string(value.get<int>());
            }
            else if (value.is_boolean())
            {
                str_value = value.get<bool>() ? "1" : "0";
            }
            else
            {
                continue; // Skip objects, nulls, etc.
            }

            // Translate GCode placeholders in GCode fields
            bool is_gcode_field = gcode_fields.count(key) > 0;
            if (is_gcode_field)
                str_value = translate_gcode(str_value, profile_name, key, result.gcode_warnings);

            // Map through the key mapper
            auto [pf_key, pf_value] = mapper.map_key_value(key, str_value, preset_type);

            if (pf_key.empty())
            {
                // Unknown key not in our mapping table at all - treat as dropped
                result.dropped_keys.push_back(key);
                continue;
            }

            // Apply GCode translation to the mapped value too if it's a renamed gcode field
            if (!is_gcode_field)
            {
                static const std::set<std::string> pf_gcode_keys = {
                    "start_gcode",        "end_gcode",
                    "before_layer_gcode", "layer_gcode",
                    "toolchange_gcode",   "start_filament_gcode",
                    "end_filament_gcode", "template_custom_gcode",
                };
                if (pf_gcode_keys.count(pf_key) > 0)
                    pf_value = translate_gcode(pf_value, profile_name, pf_key, result.gcode_warnings);
            }

            // Try to set the value in the config
            try
            {
                set_from_text(out_config, pf_key, pf_value);
                ++mapped_count;
            }
            catch (const std::exception &e)
            {
                note_refused(key, str_value, profile_name, e.what(), result);
            }
        }
    }
    catch (const nlohmann::json::parse_error &e)
    {
        result.errors.push_back("JSON parse error in " + profile_name + ": " + std::string(e.what()));
    }
    catch (const std::exception &e)
    {
        result.errors.push_back("Error processing " + profile_name + ": " + std::string(e.what()));
    }

    return mapped_count;
}

// -----------------------------------------------------------------------
// Inheritance resolution
// -----------------------------------------------------------------------

bool OrcaConfigImporter::resolve_inheritance(DynamicPrintConfig &config, const std::string &inherits,
                                             Preset::Type preset_type, PresetBundle &bundle,
                                             const std::set<std::string> *explicit_keys,
                                             const std::string &profile_name)
{
    if (inherits.empty())
        return true;

    // Helper: apply parent values for keys the child didn't explicitly set.
    auto apply_parent = [&](const DynamicPrintConfig &parent_config)
    {
        for (const auto &key : parent_config.keys())
        {
            if (explicit_keys && explicit_keys->count(key))
                continue; // Child explicitly set this key, don't override
            config.set_key_value(key, parent_config.option(key)->clone());
        }
    };

    // Step 1: Check pending profiles from this bundle
    auto it = m_pending_profiles.find(inherits);
    if (it != m_pending_profiles.end())
    {
        apply_parent(it->second);
        return true;
    }

    // Step 2: Check preFlight existing presets
    PresetCollection *collection = nullptr;
    switch (preset_type)
    {
    case Preset::TYPE_PRINTER:
        collection = &bundle.printers;
        break;
    case Preset::TYPE_FILAMENT:
        collection = &bundle.filaments;
        break;
    case Preset::TYPE_PRINT:
        collection = &bundle.prints;
        break;
    default:
        // A profile of another type has no collection to look in and is not listed
        return true;
    }

    // By the bundle's name, then by its cleaned name, so a parent an earlier import stored under its cleaned name is
    // found
    const Preset *parent = collection->find_preset(inherits, false);
    if (parent == nullptr)
    {
        const std::string cleaned = clean_profile_name(inherits).name;
        if (!cleaned.empty() && cleaned != inherits)
            parent = collection->find_preset(cleaned, false);
    }
    if (parent)
    {
        apply_parent(parent->config);
        return true;
    }

    // Step 2b: Try the bundled table of OrcaSlicer's built-in profiles
    if (load_orca_system_defaults(inherits, preset_type, config, explicit_keys, profile_name))
        return true;

    // Step 3: Parent not found, so the profile keeps preFlight's defaults under its own values
    DBG_COUNT_LOAD("ORCA_PARENT_NOT_FOUND");
    BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_PARENT_NOT_FOUND name=" << profile_name
                               << " parent=" << inherits;
    return false;
}

// -----------------------------------------------------------------------
// Orca system profile loading
// -----------------------------------------------------------------------

bool OrcaConfigImporter::load_orca_system_defaults(const std::string &parent_name, Preset::Type type,
                                                   DynamicPrintConfig &config,
                                                   const std::set<std::string> *explicit_keys,
                                                   const std::string &profile_name)
{
    // The table records each entry's type by OrcaSlicer's name for it
    const char *orca_type = nullptr;
    switch (type)
    {
    case Preset::TYPE_FILAMENT:
        orca_type = "filament";
        break;
    case Preset::TYPE_PRINT:
        orca_type = "process";
        break;
    case Preset::TYPE_PRINTER:
        orca_type = "machine";
        break;
    default:
        return false;
    }

    // Lazy-load the system profiles JSON
    if (!m_orca_system_loaded)
    {
        m_orca_system_loaded = true;
        std::string path = resources_dir() + "/profiles/orca_system_profiles.json";
        boost::nowide::ifstream ifs(path);
        if (ifs)
        {
            try
            {
                m_orca_system_profiles = nlohmann::json::parse(ifs);
            }
            catch (const std::exception &e)
            {
                BOOST_LOG_TRIVIAL(error) << "OrcaImporter: Failed to parse " << path << ": " << e.what();
            }
        }
        else
        {
            BOOST_LOG_TRIVIAL(warning) << "OrcaImporter: Orca system profiles not found at " << path;
        }
    }

    // An entry is used only for the type it records
    auto of_this_type = [orca_type](const nlohmann::json &entry)
    {
        if (!entry.is_object())
            return false;
        const auto it = entry.find("type");
        return it != entry.end() && it->is_string() && it->get<std::string>() == orca_type;
    };

    // A parent the table lacks, or holds only as another type, is not in the table, and no chain counts as broken
    if (!m_orca_system_profiles.contains(parent_name) || !of_this_type(m_orca_system_profiles[parent_name]))
        return false;

    // The chain from the parent up to the entry that inherits nothing. Every name past the parent must be in the
    // table with this type and met once, and the chain holds at most table_chain_max_names names; otherwise nothing
    // of it is used.
    std::vector<std::string> chain{parent_name};
    const char *broken_reason = nullptr;
    std::string next = m_orca_system_profiles[parent_name].value("inherits", "");
    while (!next.empty())
    {
        if (!m_orca_system_profiles.contains(next))
            broken_reason = "missing";
        else if (!of_this_type(m_orca_system_profiles[next]))
            broken_reason = "type";
        else if (std::find(chain.begin(), chain.end(), next) != chain.end())
            broken_reason = "loop";
        else if (chain.size() >= table_chain_max_names)
            broken_reason = "depth";
        if (broken_reason != nullptr)
            break;
        chain.push_back(next);
        next = m_orca_system_profiles[next].value("inherits", "");
    }
    if (broken_reason != nullptr)
    {
        DBG_COUNT_LOAD("ORCA_PARENT_CHAIN_BROKEN");
        BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_PARENT_CHAIN_BROKEN reason=" << broken_reason
                                   << " name=" << profile_name << " parent=" << parent_name << " at=" << next;
        return false;
    }

    // Merge from root to child (so child values override parent)
    nlohmann::json merged;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
    {
        for (auto &[key, value] : m_orca_system_profiles[*it].items())
        {
            if (key != "inherits") // Don't carry inherits into the merged result
                merged[key] = value;
        }
    }

    // Translate Orca keys to preFlight keys via the existing parser. A value a setting refuses here is counted but not
    // listed in the results: the table is preFlight's own file, not part of the user's bundle.
    DynamicPrintConfig system_config;
    ImportResult dummy_result;
    std::string merged_json = merged.dump();
    parse_and_map_profile(merged_json, type, system_config, parent_name, dummy_result);

    // Apply system profile values for keys the child didn't explicitly set
    size_t applied = 0;
    for (const auto &key : system_config.keys())
    {
        if (explicit_keys && explicit_keys->count(key))
            continue;
        config.set_key_value(key, system_config.option(key)->clone());
        ++applied;
    }

    DBG_COUNT_LOAD("ORCA_PARENT_FROM_TABLE");
    BOOST_LOG_TRIVIAL(info) << "Profile import: ORCA_PARENT_FROM_TABLE name=" << profile_name
                            << " parent=" << parent_name << " settings=" << applied;
    return true;
}

// -----------------------------------------------------------------------
// Saving a single preset
// -----------------------------------------------------------------------

ProfileStore OrcaConfigImporter::save_preset(DynamicPrintConfig &config, ProfileIntakeDecision &decision,
                                             const std::string &outside_name, Preset::Type preset_type,
                                             PresetBundle &bundle, ProfileIntake &intake, ImportResult &result)
{
    PresetCollection *collection = nullptr;
    switch (preset_type)
    {
    case Preset::TYPE_PRINTER:
        collection = &bundle.printers;
        break;
    case Preset::TYPE_FILAMENT:
        collection = &bundle.filaments;
        break;
    case Preset::TYPE_PRINT:
        collection = &bundle.prints;
        break;
    default:
        result.errors.push_back("Unknown preset type for '" + decision.name + "'");
        return ProfileStore::NotWritten;
    }

    // Normalize and clean up invalid keys
    const bool capped = Preset::normalize(config) > 0;

    const DynamicPrintConfig *default_config = nullptr;
    if (preset_type == Preset::TYPE_PRINTER)
        default_config = &collection->default_preset_for(config).config;
    else
        default_config = &collection->default_preset().config;

    Preset::remove_invalid_keys(config, *default_config);

    // Filaments are independent of printers - strip any Orca printer-coupling data
    if (preset_type == Preset::TYPE_FILAMENT)
    {
        if (config.has("compatible_printers"))
            config.option<ConfigOptionStrings>("compatible_printers")->values.clear();
        if (config.has("compatible_printers_condition"))
            config.option<ConfigOptionString>("compatible_printers_condition")->value.clear();
    }

    // The profile in memory is what a start reads from its file: its values repaired, read back from the text a save
    // writes and laid over the defaults as a load lays them. A profile that cannot be read back is stored as it is.
    ConfigSubstitutions listed;
    if (collection->config_as_loaded(config, decision.name, listed))
    {
        // A second read-back of a copy must change nothing; a profile that fails it is counted and stored all the same
        DynamicPrintConfig again = config;
        ConfigSubstitutions listed_again;
        std::string first_key;
        if (!collection->config_as_loaded(again, decision.name, listed_again))
            first_key = "<read_back_refused>";
        else if (!listed_again.empty())
            first_key = listed_again.front().opt_def != nullptr ? listed_again.front().opt_def->opt_key : "<no key>";
        else
        {
            for (const std::string &key : config.keys())
                if (!again.has(key) || again.opt_serialize(key) != config.opt_serialize(key))
                {
                    first_key = key;
                    break;
                }
            if (first_key.empty())
                for (const std::string &key : again.keys())
                    if (!config.has(key))
                    {
                        first_key = key;
                        break;
                    }
        }
        if (!first_key.empty())
        {
            DBG_COUNT_LOAD("ORCA_IMPORT_NOT_STABLE");
            BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_IMPORT_NOT_STABLE name=" << decision.name
                                       << " key=" << first_key;
        }
    }

    // A refused store leaves the config as it was, so a new name the store refuses is numbered and stored again.
    // Only the store finds two names that only the file system calls one, as no file stands in the folder while the
    // names are decided.
    ProfileStoreResult stored = collection->store_imported(decision.name, std::move(config),
                                                           decision.replaces ? ProfileStoreAs::Replacement
                                                                             : ProfileStoreAs::New);
    if (stored.outcome == ProfileStore::NameRefused && !decision.replaces)
    {
        DBG_COUNT_LOAD("PROFILE_STORE_RENUMBERED");
        BOOST_LOG_TRIVIAL(info) << "Profile import: PROFILE_STORE_RENUMBERED reason=" << stored.reason;
        decision = intake.number(preset_type, outside_name, [collection](const std::string &name)
                                 { return collection->import_name_verdict(name); });
        stored = collection->store_imported(decision.name, std::move(config), ProfileStoreAs::New);
    }

    if (stored.outcome != ProfileStore::Stored)
    {
        result.not_saved.push_back({decision.name, stored.file, stored.error});
        return stored.outcome;
    }
    if (capped)
        collection->note_capped_on_load(decision.name);
    // The notice's entry: the values the read-back listed, then any the store repaired. The load's own log lines
    // name no profile, so one line names it.
    for (ConfigSubstitution &record : stored.repaired)
        listed.emplace_back(std::move(record));
    if (!listed.empty())
    {
        BOOST_LOG_TRIVIAL(info) << "Profile import: values listed in the notice name=" << decision.name
                                << " count=" << listed.size();
        result.substitutions.push_back({decision.name, preset_type, PresetConfigSubstitutions::Source::ConfigBundle,
                                        std::string(), std::move(listed)});
    }
    return ProfileStore::Stored;
}

// -----------------------------------------------------------------------
// Links and inheritance between the bundle's profiles
// -----------------------------------------------------------------------

void OrcaConfigImporter::point_to_stored_names(DynamicPrintConfig &config, Preset::Type type,
                                               const StoredProfileNames &stored)
{
    const char *type_word = type == Preset::TYPE_PRINTER ? "printer" : "filament";
    // Each link is looked up once, by the text the bundle gave
    auto point = [&](const char *key, Preset::Type linked_type, std::string &link)
    {
        const auto it = stored.find({linked_type, link});
        if (it == stored.end() || it->second == link)
            return;
        link = it->second;
        DBG_COUNT_LOAD("PROFILE_LINK_RENAMED");
        BOOST_LOG_TRIVIAL(info) << "Profile import: PROFILE_LINK_RENAMED type=" << type_word << " reason=" << key
                                << " stored=\"" << link << "\"";
    };

    if (type == Preset::TYPE_PRINTER)
    {
        if (auto *print = config.opt<ConfigOptionString>("default_print_profile"))
            point("default_print_profile", Preset::TYPE_PRINT, print->value);
        if (auto *filaments = config.opt<ConfigOptionStrings>("default_filament_profile"))
            for (std::string &filament : filaments->values)
                point("default_filament_profile", Preset::TYPE_FILAMENT, filament);
    }
    else if (type == Preset::TYPE_FILAMENT)
    {
        if (auto *prints = config.opt<ConfigOptionStrings>("compatible_prints"))
            for (std::string &print : prints->values)
                point("compatible_prints", Preset::TYPE_PRINT, print);
    }
}

std::vector<std::string> OrcaConfigImporter::resolution_order(const std::map<std::string, std::string> &parent_of)
{
    std::vector<std::string> order;
    order.reserve(parent_of.size());
    std::set<std::string> placed;

    // The parent of `name` when it is in the map, else null
    auto parent_in_map = [&parent_of](const std::string &name) -> const std::string *
    {
        const auto it = parent_of.find(name);
        if (it == parent_of.end() || it->second.empty() || parent_of.count(it->second) == 0)
            return nullptr;
        return &it->second;
    };

    for (const auto &entry : parent_of)
    {
        if (placed.count(entry.first) != 0)
            continue;
        // The chain from this profile up to the first parent already placed or not in the map
        std::vector<std::string> chain{entry.first};
        size_t ring_start = std::string::npos;
        for (const std::string *parent = parent_in_map(entry.first); parent != nullptr && placed.count(*parent) == 0;
             parent = parent_in_map(*parent))
        {
            const auto seen = std::find(chain.begin(), chain.end(), *parent);
            if (seen != chain.end())
            {
                ring_start = size_t(seen - chain.begin());
                break;
            }
            chain.push_back(*parent);
        }

        size_t parents_end = chain.size();
        if (ring_start != std::string::npos)
        {
            // A chain that comes back to itself: its profiles keep the map's order, ahead of the profiles that
            // inherit them
            std::vector<std::string> ring(chain.begin() + ring_start, chain.end());
            std::sort(ring.begin(), ring.end(), parent_of.key_comp());
            for (const std::string &name : ring)
            {
                order.push_back(name);
                placed.insert(name);
            }
            parents_end = ring_start;
            DBG_COUNT_LOAD("ORCA_INHERIT_RING");
            BOOST_LOG_TRIVIAL(warning) << "Profile import: ORCA_INHERIT_RING profiles=" << ring.size();
        }
        // Each profile after its parent
        for (size_t i = parents_end; i-- > 0;)
        {
            order.push_back(chain[i]);
            placed.insert(chain[i]);
        }
    }
    return order;
}

// -----------------------------------------------------------------------
// Main import entry point
// -----------------------------------------------------------------------

OrcaConfigImporter::ImportResult OrcaConfigImporter::import_bundle(const std::string &zip_path,
                                                                   PresetBundle &preset_bundle,
                                                                   const ImportOptions &options, ProfileIntake &intake)
{
    ImportResult result;
    m_pending_profiles.clear();
    m_pending_types.clear();
    m_pending_explicit_keys.clear();
    m_pending_bed_not_heated.clear();
    m_orca_system_loaded = false;
    m_orca_system_profiles = nlohmann::json();

    // Open the ZIP archive
    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!open_zip_reader(&zip, zip_path))
    {
        result.errors.push_back("Failed to open ZIP archive: " + zip_path);
        return result;
    }

    // Read and parse manifest
    std::string manifest_json = read_zip_entry(&zip, "bundle_structure.json");
    if (manifest_json.empty())
    {
        result.errors.push_back("No bundle_structure.json found in archive");
        close_zip_reader(&zip);
        return result;
    }

    BundleManifest manifest = parse_manifest(manifest_json);

    // The collection the import stores a type's profiles in, null for another type
    auto collection_of = [&preset_bundle](Preset::Type type) -> PresetCollection *
    {
        switch (type)
        {
        case Preset::TYPE_PRINTER:
            return &preset_bundle.printers;
        case Preset::TYPE_FILAMENT:
            return &preset_bundle.filaments;
        case Preset::TYPE_PRINT:
            return &preset_bundle.prints;
        default:
            return nullptr;
        }
    };

    // Phase 1: Read all profiles into m_pending_profiles (for inheritance resolution)
    // Reads one profile into the pending maps under `key`; message_name names it in the result's lines
    auto add_pending = [&](const std::string &key, const nlohmann::json &j, const std::string &json_str,
                           Preset::Type type, const std::string &message_name)
    {
        PresetCollection *collection = collection_of(type);
        if (collection == nullptr)
            return;
        // The profile's own file is read into a config of its own, which then holds exactly the keys the file stored.
        // Those are the keys a parent never replaces, whatever their values; a key whose value a setting refused is
        // not among them.
        DynamicPrintConfig own;
        bool bed_not_heated = false;
        parse_and_map_profile(json_str, type, own, message_name, result, &bed_not_heated);
        if (bed_not_heated)
            m_pending_bed_not_heated.insert(key);

        // The profile's values laid over the defaults, so vector options have proper sizes
        DynamicPrintConfig config = collection->default_preset().config;
        std::set<std::string> explicit_keys;
        for (const std::string &own_key : own.keys())
        {
            config.set_key_value(own_key, own.option(own_key)->clone());
            explicit_keys.insert(own_key);
        }
        m_pending_explicit_keys[key] = std::move(explicit_keys);

        m_pending_profiles[key] = std::move(config);
        m_pending_types[key] = type;

        // Store inherits info for later resolution
        std::string inherits_val = j.value("inherits", "");
        if (!inherits_val.empty())
            m_pending_profiles[key].set_key_value("_orca_inherits", new ConfigOptionString(inherits_val));
    };

    // A file with no name, or an empty one, is read after every named file of all three types
    struct UnnamedFile
    {
        std::string path;
        std::string json_str;
        nlohmann::json j;
        Preset::Type type;
    };
    std::vector<UnnamedFile> unnamed_files;

    auto load_profiles = [&](const std::vector<std::string> &paths, Preset::Type type)
    {
        for (const auto &path : paths)
        {
            std::string json_str = read_zip_entry(&zip, path);
            if (json_str.empty())
            {
                result.errors.push_back("Failed to read " + path + " from archive");
                continue;
            }

            // Extract name from JSON
            try
            {
                auto j = nlohmann::json::parse(json_str);
                std::string name = j.value("name", "");
                if (name.empty())
                    unnamed_files.push_back({path, std::move(json_str), std::move(j), type});
                else
                    add_pending(name, j, json_str, type, name);
            }
            catch (const std::exception &e)
            {
                result.errors.push_back("Failed to parse profile from " + path + ": " + std::string(e.what()));
            }
        }
    };

    if (options.import_printer)
        load_profiles(manifest.printer_configs, Preset::TYPE_PRINTER);
    if (options.import_filaments)
        load_profiles(manifest.filament_configs, Preset::TYPE_FILAMENT);
    if (options.import_processes)
        load_profiles(manifest.process_configs, Preset::TYPE_PRINT);

    close_zip_reader(&zip);

    // A profile with no name is kept under the byte 0x1F followed by its path in the bundle, with 0x1F put in front
    // again while that key is taken, and reaches the intake with an empty name. Its key and path are kept here, and
    // nothing reads a key's first byte, as a bundle's own name can begin with that byte.
    std::map<std::string, std::string> unnamed_paths;
    for (UnnamedFile &file : unnamed_files)
    {
        std::string key = "\x1F" + file.path;
        while (m_pending_profiles.count(key) != 0)
            key = "\x1F" + key;
        unnamed_paths[key] = file.path;
        try
        {
            add_pending(key, file.j, file.json_str, file.type, file.path);
        }
        catch (const std::exception &e)
        {
            result.errors.push_back("Failed to parse profile from " + file.path + ": " + std::string(e.what()));
        }
    }

    // Phase 2: decide each profile's name, point the links at the stored names, resolve inheritance, then store.
    // Each profile's work is wrapped in try-catch so a single profile failure
    // (e.g. filesystem error during save) doesn't abort the entire import
    // and bypass the results dialog; a profile whose work failed is not stored.
    auto message_name = [&unnamed_paths](const std::string &key) -> const std::string &
    {
        const auto it = unnamed_paths.find(key);
        return it == unnamed_paths.end() ? key : it->second;
    };
    auto wanted = [&options](Preset::Type type)
    {
        return (type == Preset::TYPE_PRINTER && options.import_printer) ||
               (type == Preset::TYPE_FILAMENT && options.import_filaments) ||
               (type == Preset::TYPE_PRINT && options.import_processes);
    };

    // Every profile's decision, in the map's order, so every question is asked before anything is stored
    std::map<std::string, ProfileIntakeDecision> decisions;
    StoredProfileNames stored_names;
    for (const auto &[key, config] : m_pending_profiles)
    {
        try
        {
            const auto type_it = m_pending_types.find(key);
            if (type_it == m_pending_types.end() || !wanted(type_it->second))
                continue;
            const Preset::Type type = type_it->second;
            const PresetCollection *collection = collection_of(type);
            if (collection == nullptr)
                continue;

            const bool unnamed = unnamed_paths.count(key) != 0;
            ProfileIntakeDecision decision = intake.decide(type, unnamed ? std::string() : key,
                                                           [collection](const std::string &name)
                                                           { return collection->import_name_verdict(name); });
            // A link to a skipped or protected profile takes the name of the profile the user already has
            if (!unnamed)
            {
                const std::string &stored = decision.action == ProfileIntakeDecision::Action::Store ? decision.name
                                                                                                    : decision.taken_by;
                if (!stored.empty())
                    stored_names[{type, key}] = stored;
            }
            decisions.emplace(key, std::move(decision));
        }
        catch (const std::exception &e)
        {
            result.errors.push_back("Failed to import '" + message_name(key) + "': " + std::string(e.what()));
        }
    }

    // The links between the bundle's profiles take the stored names before any profile copies its parent's values,
    // so a link a child copies from a parent in the bundle is already rewritten and one copied from the user's own
    // profile is not
    for (auto &[key, config] : m_pending_profiles)
    {
        if (decisions.count(key) == 0)
            continue;
        try
        {
            point_to_stored_names(config, m_pending_types.at(key), stored_names);
        }
        catch (const std::exception &e)
        {
            result.errors.push_back("Failed to import '" + message_name(key) + "': " + std::string(e.what()));
            decisions.erase(key);
        }
    }

    // Inheritance for every profile, whatever its decision, each after its parent in the bundle. A profile whose parent
    // is found nowhere is kept here with its parent's name, and listed in the results once it is stored.
    std::map<std::string, std::string> parent_not_found;
    std::map<std::string, std::string> parent_of;
    for (const auto &[key, config] : m_pending_profiles)
    {
        const auto *inherits_opt = config.opt<ConfigOptionString>("_orca_inherits");
        parent_of[key] = inherits_opt != nullptr ? inherits_opt->value : std::string();
    }
    for (const std::string &key : resolution_order(parent_of))
    {
        if (decisions.count(key) == 0)
            continue;
        DynamicPrintConfig &config = m_pending_profiles.at(key);
        try
        {
            const Preset::Type type = m_pending_types.at(key);

            // Resolve inheritance
            auto *inherits_opt = config.opt<ConfigOptionString>("_orca_inherits");
            if (inherits_opt && !inherits_opt->value.empty())
            {
                auto ek_it = m_pending_explicit_keys.find(key);
                const std::set<std::string> *expl_keys = (ek_it != m_pending_explicit_keys.end()) ? &ek_it->second
                                                                                                  : nullptr;
                // A copy, as the parent's values replace the options of this config
                const std::string inherits = inherits_opt->value;
                if (!resolve_inheritance(config, inherits, type, preset_bundle, expl_keys, message_name(key)))
                    parent_not_found[key] = inherits;
            }

            // Remove our internal tracking key
            config.erase("_orca_inherits");
        }
        catch (const std::exception &e)
        {
            result.errors.push_back("Failed to import '" + message_name(key) + "': " + std::string(e.what()));
            decisions.erase(key);
        }
    }

    // Store, in the map's order
    for (auto &[key, config] : m_pending_profiles)
    {
        const auto decision_it = decisions.find(key);
        if (decision_it == decisions.end())
            continue;
        ProfileIntakeDecision &decision = decision_it->second;
        try
        {
            if (decision.action == ProfileIntakeDecision::Action::Protected)
            {
                result.errors.push_back("Skipped '" + decision.taken_by + "': system preset cannot be overwritten");
                continue;
            }
            if (decision.action != ProfileIntakeDecision::Action::Store)
                continue;

            const Preset::Type type = m_pending_types.at(key);

            // After inheritance, a print profile's support type and ironing type set the settings they decide, and
            // its percent accelerations become shares of their bases. The kept texts leave every profile here.
            if (type == Preset::TYPE_PRINT)
            {
                apply_support_type(config, message_name(key), result);
                apply_ironing_type(config, message_name(key));
                resolve_percent_accelerations(config, message_name(key));
            }
            erase_kept(config);

            // Apply default config as base for any missing keys
            PresetCollection *collection = collection_of(type);
            if (collection == nullptr)
                continue;

            const DynamicPrintConfig *default_config = nullptr;
            if (type == Preset::TYPE_PRINTER)
                default_config = &collection->default_preset_for(config).config;
            else
                default_config = &collection->default_preset().config;

            // Fill in defaults for keys not yet set
            DynamicPrintConfig full_config = *default_config;
            full_config.apply(config);

            // Orca has no overhang perimeter speeds or accelerations: they take the profile's bridge
            // speed and bridge acceleration. It has one set of dynamic overhang speed bands: the external
            // set takes a copy of the mapped inner set. Both after the inheritance, so inherited values
            // are the ones copied
            if (type == Preset::TYPE_PRINT)
            {
                PrintConfigDef::overhang_roles_from_bridge(full_config);
                PrintConfigDef::overhang_bands_to_external(full_config);
            }

            // Save the preset; a renumbered profile's line takes its new name
            const std::string outside_name = unnamed_paths.count(key) != 0 ? std::string() : key;
            if (save_preset(full_config, decision, outside_name, type, preset_bundle, intake, result) !=
                ProfileStore::Stored)
                continue;

            const ImportedProfile imported{decision.name, decision.renamed_from};
            switch (type)
            {
            case Preset::TYPE_PRINTER:
                result.imported_printers.push_back(imported);
                break;
            case Preset::TYPE_FILAMENT:
                result.imported_filaments.push_back(imported);
                break;
            case Preset::TYPE_PRINT:
                result.imported_prints.push_back(imported);
                break;
            default:
                break;
            }

            // A stored profile whose parent was found nowhere is listed under the name it is stored under
            const auto not_found_it = parent_not_found.find(key);
            if (not_found_it != parent_not_found.end())
                result.parents_not_found.push_back({decision.name, not_found_it->second, type});

            // A stored filament imported with the build plate not heated is listed under the name it is stored under
            if (m_pending_bed_not_heated.count(key) != 0)
                result.bed_not_heated.push_back(decision.name);
        }
        catch (const std::exception &e)
        {
            result.errors.push_back("Failed to import '" + message_name(key) + "': " + std::string(e.what()));
        }
    }

    // Count mapped settings
    // (We track per-type counts during parse_and_map_profile; for now use profile counts)
    result.printer_settings_count = (int) result.imported_printers.size();
    result.filament_settings_count = (int) result.imported_filaments.size();
    result.process_settings_count = (int) result.imported_prints.size();

    // Deduplicate dropped keys
    std::sort(result.dropped_keys.begin(), result.dropped_keys.end());
    result.dropped_keys.erase(std::unique(result.dropped_keys.begin(), result.dropped_keys.end()),
                              result.dropped_keys.end());

    // A profile that could not be saved counts as an error does
    result.success = (result.errors.empty() && result.not_saved.empty()) ||
                     (!result.imported_printers.empty() || !result.imported_filaments.empty() ||
                      !result.imported_prints.empty());

    return result;
}

} // namespace Luminary
