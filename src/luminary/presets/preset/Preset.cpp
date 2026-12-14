///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, Tomáš Mészáros @tamasmeszaros, Lukáš Hejl @hejllukas, Vojtěch Bubník @bubnikv, Pavel Mikuš @Godrak, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2021 Martin Budden
///|/ Copyright (c) 2021 Ilya @xorza
///|/ Copyright (c) 2019 John Drake @foxox
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <cassert>

#include "luminary/core/Exception.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "Preset.hpp"
#include "ProfileIntake.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/core/I18N.hpp"

#ifdef _MSC_VER
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif /* _MSC_VER */

// The flush of a new profile file to the disk before it is closed
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <boost/range/join.hpp>
#include <boost/format.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/property_tree/ini_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/locale.hpp>
#include <boost/log/trivial.hpp>

#include "luminary/core/Prelude.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/platform/files/FileIO.hpp"
#include "luminary/macro/placeholder/PlaceholderParser.hpp"
#include "luminary/config/thumbnails/Thumbnails.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/config/nozzles/TunedNozzles.hpp"

#include "luminary/presets/bundle/PresetBundle.hpp"

using boost::property_tree::ptree;

namespace Luminary
{

ConfigFileType guess_config_file_type(const ptree &tree)
{
    size_t app_config = 0;
    size_t bundle = 0;
    size_t config = 0;
    for (const ptree::value_type &v : tree)
    {
        if (v.second.empty())
        {
            if (v.first == "background_processing" || v.first == "last_output_path" || v.first == "no_controller" ||
                v.first == "no_defaults")
                ++app_config;
            else if (v.first == "nozzle_diameter" || v.first == "filament_diameter")
                ++config;
        }
        else if (boost::algorithm::starts_with(v.first, "print:") ||
                 boost::algorithm::starts_with(v.first, "filament:") ||
                 boost::algorithm::starts_with(v.first, "printer:") || v.first == "settings")
            ++bundle;
        else if (v.first == "presets")
        {
            ++app_config;
            ++bundle;
        }
        else if (v.first == "recent")
        {
            for (auto &kvp : v.second)
                if (kvp.first == "config_directory" || kvp.first == "skein_directory")
                    ++app_config;
        }
    }
    return (app_config > bundle && app_config > config) ? CONFIG_FILE_TYPE_APP_CONFIG
           : (bundle > config)                          ? CONFIG_FILE_TYPE_CONFIG_BUNDLE
                                                        : CONFIG_FILE_TYPE_CONFIG;
}

VendorProfile VendorProfile::from_ini(const boost::filesystem::path &path, bool load_all)
{
    ptree tree;
    boost::nowide::ifstream ifs(path.string());
    boost::property_tree::read_ini(ifs, tree);
    return VendorProfile::from_ini(tree, path, load_all);
}

static const std::unordered_map<std::string, std::string> pre_family_model_map{{
    {"MK3", "MK3"},
    {"MK3MMU2", "MK3"},
    {"MK2.5", "MK2.5"},
    {"MK2.5MMU2", "MK2.5"},
    {"MK2S", "MK2"},
    {"MK2SMM", "MK2"},
}};

VendorProfile VendorProfile::from_ini(const ptree &tree, const boost::filesystem::path &path, bool load_all)
{
    static const std::string printer_model_key = "printer_model:";
    static const std::string filaments_section = "default_filaments";

    const std::string id = path.stem().string();

    if (!boost::filesystem::exists(path))
    {
        throw Luminary::RuntimeError(
            (boost::format("Cannot load Vendor Config Bundle `%1%`: File not found: `%2%`.") % id % path).str());
    }

    VendorProfile res(id);

    // Helper to get compulsory fields
    auto get_or_throw = [&](const ptree &tree, const std::string &key) -> ptree::const_assoc_iterator
    {
        auto res = tree.find(key);
        if (res == tree.not_found())
        {
            throw Luminary::RuntimeError(
                (boost::format("Vendor Config Bundle `%1%` is not valid: Missing secion or key: `%2%`.") % id % key)
                    .str());
        }
        return res;
    };

    // Load the header
    const auto &vendor_section = get_or_throw(tree, "vendor")->second;
    res.name = get_or_throw(vendor_section, "name")->second.data();

    auto config_version_str = get_or_throw(vendor_section, "config_version")->second.data();
    auto config_version = Semver::parse(config_version_str);
    if (!config_version)
    {
        throw Luminary::RuntimeError(
            (boost::format("Vendor Config Bundle `%1%` is not valid: Cannot parse config_version: `%2%`.") % id %
             config_version_str)
                .str());
    }
    else
    {
        res.config_version = std::move(*config_version);
    }

    // config_update_url, changelog_url, and repo_id are no longer used -
    // profiles are served from profiles.preflight3d.com via ProfileServer

    const auto repo_prefix = vendor_section.find("repo_prefix");
    if (repo_prefix != vendor_section.not_found())
    {
        res.repo_prefix = repo_prefix->second.data();
    }
    else
    {
        res.repo_prefix = "";
    }

    if (!load_all)
    {
        return res;
    }

    // Load printer models
    for (auto &section : tree)
    {
        if (boost::starts_with(section.first, printer_model_key))
        {
            VendorProfile::PrinterModel model;
            model.id = section.first.substr(printer_model_key.size());
            model.name = section.second.get<std::string>("name", model.id);

            const char *technology_fallback = boost::algorithm::starts_with(model.id, "SL") ? "SLA" : "FFF";

            auto technology_field = section.second.get<std::string>("technology", technology_fallback);
            if (!ConfigOptionEnum<PrinterTechnology>::from_string(technology_field, model.technology))
            {
                BOOST_LOG_TRIVIAL(error) << boost::format(
                                                "Vendor bundle: `%1%`: Invalid printer technology field: `%2%`") %
                                                id % technology_field;
                model.technology = ptFFF;
            }

            model.family = section.second.get<std::string>("family", std::string());
            if (model.family.empty() && res.name == "oozeBot")
            {
                // If no family is specified, it can be inferred for known printers
                const auto from_pre_map = pre_family_model_map.find(model.id);
                if (from_pre_map != pre_family_model_map.end())
                {
                    model.family = from_pre_map->second;
                }
            }
            section.second.get<std::string>("variants", "");
            const auto variants_field = section.second.get<std::string>("variants", "");
            std::vector<std::string> variants;
            if (Luminary::unescape_strings_cstyle(variants_field, variants))
            {
                for (const std::string &variant_name : variants)
                {
                    if (model.variant(variant_name) == nullptr)
                        model.variants.emplace_back(VendorProfile::PrinterVariant(variant_name));
                }
            }
            else
            {
                BOOST_LOG_TRIVIAL(error) << boost::format("Vendor bundle: `%1%`: Malformed variants field: `%2%`") %
                                                id % variants_field;
            }
            model.bed_model = section.second.get<std::string>("bed_model", "");
            model.bed_texture = section.second.get<std::string>("bed_texture", "");
            model.thumbnail = section.second.get<std::string>("thumbnail", "");
            if (model.thumbnail.empty())
                model.thumbnail = model.id + "_thumbnail.png";

            if (!model.id.empty() && !model.variants.empty())
                res.models.push_back(std::move(model));
        }
    }

    // Load filaments to be installed by default
    const auto filaments = tree.find(filaments_section);
    if (filaments != tree.not_found())
    {
        for (auto &pair : filaments->second)
        {
            if (pair.second.data() == "1")
            {
                res.default_filaments.insert(pair.first);
            }
        }
    }

    return res;
}

std::vector<std::string> VendorProfile::families() const
{
    std::vector<std::string> res;

    for (auto &model : models)
    {
        if (std::find(res.begin(), res.end(), model.family) == res.end())
        {
            res.push_back(model.family);
        }
    }

    return res;
}

// Suffix to be added to a modified preset name in the combo box.
static std::string g_suffix_modified = " (modified)";
const std::string &Preset::suffix_modified()
{
    return g_suffix_modified;
}

void Preset::update_suffix_modified(const std::string &new_suffix_modified)
{
    g_suffix_modified = new_suffix_modified;
}
// Remove an optional "(modified)" suffix from a name.
// This converts a UI name to a unique preset identifier.
std::string Preset::remove_suffix_modified(const std::string &name)
{
    return boost::algorithm::ends_with(name, g_suffix_modified) ? name.substr(0, name.size() - g_suffix_modified.size())
                                                                : name;
}

size_t Preset::cap_extruders(DynamicPrintConfig &config)
{
    auto *nozzles = config.option<ConfigOptionFloats>("nozzle_diameter");
    if (nozzles == nullptr || nozzles->values.size() <= MAX_EXTRUDERS)
        return 0;
    const size_t original = nozzles->values.size();
    DBG_COUNT_LOAD("EXTRUDERS_CAPPED");
    BOOST_LOG_TRIVIAL(warning) << "A printer with " << original << " extruders is loaded with its first "
                               << MAX_EXTRUDERS << ", the most preFlight supports";

    auto truncate = [&config](const std::string &key, size_t size)
    {
        if (auto *opt = config.option(key, false); opt != nullptr && opt->is_vector())
            if (auto *vec = static_cast<ConfigOptionVectorBase *>(opt); vec->size() > size)
                vec->resize(size);
    };
    // The per-extruder values, the lists set_num_extruders and normalize resize
    for (const std::string &key : print_config_def.extruder_option_keys())
        truncate(key, MAX_EXTRUDERS);
    for (const std::string &key : Preset::filament_options())
        if (key != "compatible_prints" && key != "compatible_printers" &&
            !PresetCollection::is_independent_from_extruder_number_option(key))
            truncate(key, MAX_EXTRUDERS);
    truncate("filament_settings_id", MAX_EXTRUDERS);
    truncate("compatible_prints_condition_cummulative", MAX_EXTRUDERS);
    // A project's [print, filament 0..n-1, printer]: the printer's entry stays last
    for (const char *key : {"inherits_cummulative", "compatible_printers_condition_cummulative"})
        if (auto *opt = config.option<ConfigOptionStrings>(key);
            opt != nullptr && opt->values.size() > MAX_EXTRUDERS + 2)
        {
            std::string printer = std::move(opt->values.back());
            opt->values.resize(MAX_EXTRUDERS + 1);
            opt->values.push_back(std::move(printer));
        }
    // The purge matrix, row-major with one row per extruder: its top-left block
    if (auto *matrix = config.option<ConfigOptionFloats>("wiping_volumes_matrix"); matrix != nullptr)
    {
        const size_t side = size_t(std::sqrt(double(matrix->values.size())) + 0.001);
        if (side > MAX_EXTRUDERS && side * side == matrix->values.size())
        {
            std::vector<double> block;
            block.reserve(MAX_EXTRUDERS * MAX_EXTRUDERS);
            for (size_t row = 0; row < MAX_EXTRUDERS; ++row)
                for (size_t col = 0; col < MAX_EXTRUDERS; ++col)
                    block.push_back(matrix->values[row * side + col]);
            matrix->values = std::move(block);
        }
    }
    config.reset_extruders_above(MAX_EXTRUDERS);
    return original;
}

// Update new extruder fields at the printer profile.
size_t Preset::normalize(DynamicPrintConfig &config)
{
    const size_t capped = cap_extruders(config);
    auto *nozzle_diameter = dynamic_cast<const ConfigOptionFloats *>(config.option("nozzle_diameter"));
    if (nozzle_diameter != nullptr)
        // Loaded the FFF Printer settings. Verify, that all extruder dependent values have enough values.
        config.set_num_extruders((unsigned int) nozzle_diameter->values.size());
    // Beside a build plate list, z_offset is the copy a file holds for versions without lists. It is never added to a
    // plate: one that is not 0 here is set to 0 and counted.
    const bool has_list = has_bed_type_list(config);
    if (has_list)
    {
        const auto *installed = config.option<ConfigOptionString>("bed_type", false);
        const std::string_view installed_name = installed != nullptr ? std::string_view(installed->value)
                                                                     : std::string_view();
        if (zero_z_offset_beside_list(config, installed_name).zeroed)
            DBG_COUNT_LOAD("Z_OFFSET_BESIDE_LIST_DROPPED");
    }
    // The installed bed type as the name it resolves to, so a preset saved before it had a list (an
    // empty or missing name) and a project saved with the resolved name compare equal
    if (auto *bed_type = config.option<ConfigOptionString>("bed_type", false); bed_type != nullptr)
    {
        const auto *records = config.option<ConfigOptionStrings>("bed_types", false);
        BedTypeList list = parse_bed_types(records != nullptr ? records->values : std::vector<std::string>());
        // The printer-wide Z offset of a printer with no list moves into the first bed type, which is
        // what applies by default, so the file slices as it did and the offset is edited in one place.
        // A sum that is not finite cannot be written into the record, so the old key keeps its value.
        if (auto *z_offset = config.option<ConfigOptionFloat>("z_offset", false);
            !has_list && z_offset != nullptr && z_offset->value != 0. &&
            std::isfinite(list.types.front().z_offset + z_offset->value))
        {
            list.types.front().z_offset += z_offset->value;
            z_offset->value = 0.;
            config.option<ConfigOptionStrings>("bed_types", true)->values = serialize_bed_types(list.types);
            DBG_COUNT_LOAD("Z_OFFSET_MIGRATED_TO_BED_TYPE");
        }
        bed_type->value = resolve_bed_type(list.types, bed_type->value, nullptr).name;
    }
    // A print profile's tuned nozzles in their one form, so the pin reads the same whatever order it was ticked in.
    // A record that does not read, repeats an earlier identity or comes past the limit is dropped and counted; the
    // records are written only when the form changes them.
    if (auto *tuned = config.option<ConfigOptionStrings>("print_nozzles", false); tuned != nullptr)
    {
        const TunedNozzles pin = read_tuned_nozzles(config);
        for (size_t i = 0; i < pin.rejected; ++i)
            DBG_COUNT_LOAD("TUNED_NOZZLE_RECORD_REJECTED");
        if (std::vector<std::string> records = serialize_nozzles(canonical_tuned_nozzles(pin.nozzles));
            records != tuned->values)
            tuned->values = std::move(records);
    }
    // The nozzle list and each extruder's installed nozzle agree: a printer without a list is seeded
    // from its extruders, an identity the list lacks gets an entry, a list of the earlier form is
    // rewritten in the current one, and nozzle and nozzle_hardened are sized to the extruders. The
    // facts nozzle_diameter and nozzle_high_flow are never written.
    {
        const NozzleResolution nozzles = normalize_nozzles_into(config);
        for (size_t i = 0; i < nozzles.added; ++i)
            DBG_COUNT_LOAD("NOZZLE_ADDED_FOR_FACTS");
        for (size_t i = 0; i < nozzles.full; ++i)
            DBG_COUNT_LOAD("NOZZLE_LIST_FULL");
        for (size_t i = 0; i < nozzles.rejected; ++i)
            DBG_COUNT_LOAD("NOZZLES_RECORD_REJECTED");
        for (size_t i = 0; i < nozzles.out_of_range; ++i)
            DBG_COUNT_LOAD("NOZZLE_FACT_OUT_OF_RANGE");
        for (size_t i = 0; i < nozzles.current_kept; ++i)
            DBG_COUNT_LOAD("NOZZLE_CURRENT_IDENTIFIER_KEPT");
    }
    if (config.option("filament_diameter") != nullptr)
    {
        // This config contains single or multiple filament presets.
        // Ensure that the filament preset vector options contain the correct number of values.
        size_t n = (nozzle_diameter == nullptr) ? 1 : nozzle_diameter->values.size();
        const auto &defaults = FullPrintConfig::defaults();
        for (const std::string &key : Preset::filament_options())
        {
            if (key == "compatible_prints" || key == "compatible_printers" ||
                PresetCollection::is_independent_from_extruder_number_option(key))
                continue;
            auto *opt = config.option(key, false);
            /*assert(opt != nullptr);
            assert(opt->is_vector());*/
            if (opt != nullptr && opt->is_vector())
                static_cast<ConfigOptionVectorBase *>(opt)->resize(n, defaults.option(key));
        }
        // The following keys are mandatory for the UI, but they are not part of FullPrintConfig, therefore they are handled separately.
        for (const std::string key : {"filament_settings_id"})
        {
            auto *opt = config.option(key, false);
            assert(opt == nullptr || opt->type() == coStrings);
            if (opt != nullptr && opt->type() == coStrings)
                static_cast<ConfigOptionStrings *>(opt)->values.resize(n, std::string());
        }
    }
    // MVF is the primary volumetric limit; MVS is a legacy alias kept for scripting.
    // Legacy presets have MVS but no MVF - detected by MVF=0 with MVS>0 (safe because
    // the new UI always keeps both in sync, so this state only occurs from old presets).
    {
        auto *flow = config.option<ConfigOptionFloats>("filament_max_volumetric_flow", false);
        auto *speed = config.option<ConfigOptionFloats>("filament_max_volumetric_speed", false);
        if (flow && speed)
        {
            for (size_t i = 0; i < std::min(flow->values.size(), speed->values.size()); ++i)
            {
                if (flow->values[i] == 0 && speed->values[i] > 0)
                    flow->values[i] = speed->values[i];
            }
            speed->values = flow->values;
        }
    }
    // Print-level volumetric cap: max_volumetric_flow is primary, max_volumetric_speed is the
    // legacy alias kept for scripting. Legacy presets have the speed key but a zero flow key.
    {
        auto *flow = config.option<ConfigOptionFloat>("max_volumetric_flow", false);
        auto *speed = config.option<ConfigOptionFloat>("max_volumetric_speed", false);
        if (flow && speed)
        {
            if (flow->value == 0 && speed->value > 0)
                flow->value = speed->value;
            speed->value = flow->value;
        }
    }
    if (auto *first_layer_height = config.option<ConfigOptionFloatOrPercent>("first_layer_height", false);
        first_layer_height && first_layer_height->percent)
        if (const auto *layer_height = config.option<ConfigOptionFloat>("layer_height", false); layer_height)
        {
            // Legacy conversion - first_layer_height moved from PrintObject setting to a Print setting, thus we are getting rid of the dependency
            // of first_layer_height on PrintObject specific layer_height. Covert the first layer heigth to an absolute value.
            first_layer_height->value = first_layer_height->get_abs_value(layer_height->value);
            first_layer_height->percent = false;
        }
    return capped;
}

std::string Preset::remove_invalid_keys(DynamicPrintConfig &config, const DynamicPrintConfig &default_config)
{
    std::string incorrect_keys;
    for (const std::string &key : config.keys())
        if (!default_config.has(key))
        {
            if (incorrect_keys.empty())
                incorrect_keys = key;
            else
            {
                incorrect_keys += ", ";
                incorrect_keys += key;
            }
            config.erase(key);
        }
    return incorrect_keys;
}

void Preset::save()
{
    this->config.save(this->file);
}

// Return a label of this preset, consisting of a name and a "(modified)" suffix, if this preset is dirty.
std::string Preset::label() const
{
    return this->name + (this->is_dirty ? g_suffix_modified : "");
}

bool is_compatible_with_print(const PresetWithVendorProfile &preset, const PresetWithVendorProfile &active_print,
                              const PresetWithVendorProfile &active_printer)
{
    if (preset.vendor != nullptr && preset.vendor != active_printer.vendor)
        return false;
    auto &condition = preset.preset.compatible_prints_condition();
    auto *compatible_prints = dynamic_cast<const ConfigOptionStrings *>(
        preset.preset.config.option("compatible_prints"));
    bool has_compatible_prints = compatible_prints != nullptr && !compatible_prints->values.empty();
    if (!has_compatible_prints && !condition.empty())
    {
        try
        {
            return PlaceholderParser::evaluate_boolean_expression(condition, active_print.preset.config);
        }
        catch (const std::runtime_error &err)
        {
            // A condition that fails to parse counts as compatible, so the preset stays selectable.
            printf("Preset::is_compatible_with_print - parsing error of compatible_prints_condition %s:\n%s\n",
                   active_print.preset.name.c_str(), err.what());
            return true;
        }
    }
    return preset.preset.is_default || active_print.preset.name.empty() || !has_compatible_prints ||
           std::find(compatible_prints->values.begin(), compatible_prints->values.end(), active_print.preset.name) !=
               compatible_prints->values.end();
}

bool is_compatible_with_printer(const PresetWithVendorProfile &preset, const PresetWithVendorProfile &active_printer,
                                const DynamicPrintConfig *extra_config)
{
    if (preset.vendor != nullptr && preset.vendor != active_printer.vendor)
        return false;
    auto &condition = preset.preset.compatible_printers_condition();
    auto *compatible_printers = dynamic_cast<const ConfigOptionStrings *>(
        preset.preset.config.option("compatible_printers"));
    bool has_compatible_printers = compatible_printers != nullptr && !compatible_printers->values.empty();
    if (!has_compatible_printers && !condition.empty())
    {
        try
        {
            return PlaceholderParser::evaluate_boolean_expression(condition, active_printer.preset.config,
                                                                  extra_config);
        }
        catch (const std::runtime_error &err)
        {
            // A condition that fails to parse counts as compatible, so the preset stays selectable.
            printf("Preset::is_compatible_with_printer - parsing error of compatible_printers_condition %s:\n%s\n",
                   active_printer.preset.name.c_str(), err.what());
            return true;
        }
    }
    return preset.preset.is_default || active_printer.preset.name.empty() || !has_compatible_printers ||
           std::find(compatible_printers->values.begin(), compatible_printers->values.end(),
                     active_printer.preset.name) != compatible_printers->values.end();
}

bool is_compatible_with_printer(const PresetWithVendorProfile &preset, const PresetWithVendorProfile &active_printer)
{
    DynamicPrintConfig config;
    config.set_key_value("printer_preset", new ConfigOptionString(active_printer.preset.name));
    const ConfigOption *opt = active_printer.preset.config.option("nozzle_diameter");
    if (opt)
        config.set_key_value("num_extruders",
                             new ConfigOptionInt((int) static_cast<const ConfigOptionFloats *>(opt)->values.size()));
    return is_compatible_with_printer(preset, active_printer, &config);
}

void Preset::set_visible_from_appconfig(const AppConfig &app_config)
{
    if (vendor == nullptr)
    {
        return;
    }

    if (type == TYPE_PRINTER)
    {
        // User .ini files in the printer folder are the source of truth.
        // The vendor pointer is only for bed model/texture resolution.
        is_visible = true;
    }
    else if (type == TYPE_FILAMENT)
    {
        // All filament presets are always visible
        is_visible = true;
    }
}

std::string Preset::trim_vendor_repo_prefix(const std::string &id) const
{
    return Preset::trim_vendor_repo_prefix(id, this->vendor);
}
std::string Preset::trim_vendor_repo_prefix(const std::string &id, const VendorProfile *vendor_profile) const
{
    if (!vendor_profile)
    {
        return id;
    }
    std::string res = id;
    if (boost::algorithm::starts_with(res, vendor_profile->repo_prefix))
    {
        boost::algorithm::erase_head(res, vendor_profile->repo_prefix.size());
        boost::algorithm::trim_left(res);
    }
    return res;
}

static std::vector<std::string> s_Preset_machine_limits_options{
    "machine_max_acceleration_extruding",
    "machine_max_acceleration_retracting",
    "machine_max_acceleration_travel",
    "machine_max_acceleration_x",
    "machine_max_acceleration_y",
    "machine_max_acceleration_z",
    "machine_max_acceleration_e",
    "machine_max_feedrate_x",
    "machine_max_feedrate_y",
    "machine_max_feedrate_z",
    "machine_max_feedrate_e",
    "machine_min_extruding_rate",
    "machine_min_travel_rate",
    "machine_max_jerk_x",
    "machine_max_jerk_y",
    "machine_max_jerk_z",
    "machine_max_jerk_e",
    "machine_max_junction_deviation",
    "machine_rrf_m566",
    "machine_rrf_m201",
    "machine_rrf_m203",
    "machine_rrf_m204",
    "machine_rrf_m207",
    "machine_klipper_max_velocity",
    "machine_klipper_max_accel",
    "machine_klipper_square_corner_velocity",
    "machine_klipper_minimum_cruise_ratio",
    "machine_time_compensation",
};

// Preset::print_options, filament_options and printer_options are defined in SettingsSpec.cpp,
// the translation unit that owns the row specification they read.
const std::vector<std::string> &Preset::machine_limits_options()
{
    return s_Preset_machine_limits_options;
}
// The following nozzle options of a printer profile will be adjusted to match the size
// of the nozzle_diameter vector.
const std::vector<std::string> &Preset::nozzle_options()
{
    return print_config_def.extruder_option_keys();
}

PresetCollection::PresetCollection(Preset::Type type, const std::vector<std::string> &keys,
                                   const Luminary::StaticPrintConfig &defaults, const std::string &default_name)
    : m_type(type), m_edited_preset(type, "", false), m_saved_preset(type, "", false), m_idx_selected(0)
{
    // Insert just the default preset.
    this->add_default_preset(keys, defaults, default_name);
    m_edited_preset.config.apply(m_presets.front().config);
    update_saved_preset_from_current_preset();
}

void PresetCollection::reset(bool delete_files)
{
    if (m_presets.size() > m_num_default_presets)
    {
        if (delete_files)
        {
            // Erase the preset files.
            for (Preset &preset : m_presets)
                if (!preset.is_default && !preset.is_external && !preset.is_system)
                    boost::nowide::remove(preset.file.c_str());
        }
        // Don't use m_presets.resize() here as it requires a default constructor for Preset.
        m_presets.erase(m_presets.begin() + m_num_default_presets, m_presets.end());
        this->select_preset(0);
    }
    m_map_alias_to_profile_name.clear();
    m_map_system_profile_renamed.clear();
}

void PresetCollection::add_default_preset(const std::vector<std::string> &keys,
                                          const Luminary::StaticPrintConfig &defaults, const std::string &preset_name)
{
    // Insert just the default preset.
    m_presets.emplace_back(Preset(this->type(), preset_name, true));
    m_presets.back().config.apply_only(defaults, keys.empty() ? defaults.keys() : keys);
    m_presets.back().loaded = true;
    ++m_num_default_presets;
}

std::string PresetCollection::profile_config_from_loaded(DynamicPrintConfig &&loaded, const std::string &name,
                                                         DynamicPrintConfig &profile_config)
{
    // Find a default preset for the config. The PrintPresetCollection provides different default preset based on the
    // "printer_technology" field.
    const Preset &default_preset = this->default_preset_for(loaded);
    profile_config = default_preset.config;
    profile_config.apply(std::move(loaded));
    if (Preset::normalize(profile_config) > 0)
        this->note_capped_on_load(name);
    return Preset::remove_invalid_keys(profile_config, default_preset.config);
}

bool PresetCollection::config_as_loaded(DynamicPrintConfig &config, const std::string &name,
                                        ConfigSubstitutions &listed)
{
    config.repair_for_saving(listed);
    if (!config.reload_from_saved_text(listed))
        return false;
    // Built apart, so a step that throws leaves the config as it was read back
    DynamicPrintConfig profile_config;
    this->profile_config_from_loaded(std::move(config), name, profile_config);
    config = std::move(profile_config);
    return true;
}

// Load all presets found in dir_path.
// Throws an exception on error.
void PresetCollection::load_presets(const std::string &dir_path, const std::string &subdir,
                                    PresetsConfigSubstitutions &substitutions,
                                    ForwardCompatibilitySubstitutionRule substitution_rule)
{
    // Don't use boost::filesystem::canonical() on Windows, it is broken in regard to reparse points,
    // Fix for preset modification issue
    boost::filesystem::path dir =
        boost::filesystem::absolute(boost::filesystem::path(dir_path) / subdir).make_preferred();
    m_dir_path = dir.string();
    // The files this load switches are noted afresh
    m_limits_usage_switched.clear();
    std::string errors_cummulative;
    // Store the loaded presets into a new vector, otherwise the binary search for already existing presets would be broken.
    // (see the "Preset already present, not loading" message).
    std::deque<Preset> presets_loaded;
    for (auto &dir_entry : boost::filesystem::directory_iterator(dir))
        if (Luminary::is_ini_file(dir_entry))
        {
            std::string name = dir_entry.path().filename().string();
            // Remove the .ini suffix.
            name.erase(name.size() - 4);
            // User preset files take priority over vendor bundle presets.
            // If a preset with the same name was loaded from a vendor bundle, remove it
            // so the user's version (potentially with custom edits) wins.
            // Preserve the vendor pointer so bed models/textures still resolve.
            const VendorProfile *inherited_vendor = nullptr;
            {
                auto existing_it = this->find_preset_internal(name);
                if (existing_it != m_presets.end() && existing_it->name == name)
                {
                    // A default preset keeps its place at the head of the list: a file with its name is not loaded
                    if (existing_it->is_default)
                    {
                        errors_cummulative += "The preset file was not loaded: " + dir_entry.path().string() +
                                              "\n\tReason: its name is a built-in preset's\n";
                        continue;
                    }
                    inherited_vendor = existing_it->vendor;
                    m_presets.erase(existing_it);
                }
            }
            try
            {
                Preset preset(m_type, name, false);
                preset.vendor = inherited_vendor;
                preset.file = dir_entry.path().string();
                // Load the preset file, apply preset values on top of defaults.
                try
                {
                    DynamicPrintConfig config;
                    ConfigSubstitutionContext context(substitution_rule);
                    config.load_from_ini(preset.file, context);
                    if (!context.substitutions.empty())
                        substitutions.push_back({preset.name, m_type, PresetConfigSubstitutions::Source::UserFile,
                                                 preset.file, std::move(context.substitutions)});
                    // A printer profile whose load switched How to apply limits is saved with the new mode later
                    const bool limits_usage_switched = m_type == Preset::TYPE_PRINTER &&
                                                       std::any_of(context.quiet.begin(), context.quiet.end(),
                                                                   [](const ConfigSubstitution &record)
                                                                   {
                                                                       return record.opt_def != nullptr &&
                                                                              record.opt_def->opt_key ==
                                                                                  "machine_limits_usage";
                                                                   });
                    // Report configuration fields, which are misplaced into a wrong group.
                    const std::string incorrect_keys = this->profile_config_from_loaded(std::move(config), preset.name,
                                                                                        preset.config);
                    if (!incorrect_keys.empty())
                        BOOST_LOG_TRIVIAL(error)
                            << "Error in a preset file: The preset \"" << preset.file
                            << "\" contains the following incorrect keys: " << incorrect_keys << ", which were removed";
                    preset.loaded = true;
                    if (limits_usage_switched)
                        this->note_limits_usage_switched(preset.file);
                }
                catch (const std::ifstream::failure &err)
                {
                    throw Luminary::RuntimeError(std::string("The selected preset cannot be loaded: ") + preset.file +
                                                 "\n\tReason: " + err.what());
                }
                catch (const std::runtime_error &err)
                {
                    throw Luminary::RuntimeError(std::string("Failed loading the preset file: ") + preset.file +
                                                 "\n\tReason: " + err.what());
                }
                presets_loaded.emplace_back(preset);
            }
            catch (const std::runtime_error &err)
            {
                errors_cummulative += err.what();
                errors_cummulative += "\n";
            }
        }
    m_presets.insert(m_presets.end(), std::make_move_iterator(presets_loaded.begin()),
                     std::make_move_iterator(presets_loaded.end()));
    std::sort(m_presets.begin() + m_num_default_presets, m_presets.end());
    this->select_preset(first_visible_idx());
    if (!errors_cummulative.empty())
        throw Luminary::RuntimeError(errors_cummulative);
}

// Load a preset from an already parsed config file, insert it into the sorted sequence of presets
// and select it, losing previous modifications.
Preset &PresetCollection::load_preset(const std::string &path, const std::string &name,
                                      const DynamicPrintConfig &config, bool select)
{
    DynamicPrintConfig cfg(this->default_preset().config);
    cfg.apply_only(config, cfg.keys(), true);
    return this->load_preset(path, name, std::move(cfg), select);
}

static bool profile_print_params_same(const DynamicPrintConfig &cfg_old, const DynamicPrintConfig &cfg_new)
{
    t_config_option_keys diff = cfg_old.diff(cfg_new);
    // Following keys are used by the UI, not by the slicing core, therefore they are not important
    // when comparing profiles for equality. Ignore them.
    for (const char *key :
         {"compatible_prints", "compatible_prints_condition", "compatible_printers", "compatible_printers_condition",
          "inherits", "print_settings_id", "filament_settings_id", "printer_settings_id", "filament_vendor",
          "printer_model", "printer_variant", "default_print_profile", "default_filament_profile", "print_host",
          "printhost_apikey", "printhost_cafile",
          // A project's nozzle list is unioned into its printer's when it loads, and its build plate list
          // is merged into its printer's, so a list that differs only by entries one of them gained still
          // matches
          "nozzles", "bed_types"})
        diff.erase(std::remove(diff.begin(), diff.end(), key), diff.end());
    // Preset with the same name as stored inside the config exists.
    return diff.empty();
}

// Load a preset from an already parsed config file, insert it into the sorted sequence of presets
// and select it, losing previous modifications.
// Only a single profile could be edited at at the same time, which introduces complexity when loading
// filament profiles for multi-extruder printers.
ExternalPreset PresetCollection::load_external_preset(
    // Path to the profile source file (a G-code, an AMF or 3MF file, a config file)
    const std::string &path,
    // Name of the profile, derived from the source file name.
    const std::string &name,
    // Original name of the profile, extracted from the loaded config. Empty, if the name has not been stored.
    const std::string &original_name,
    // Config to initialize the preset from. It may contain configs of all presets merged in a single dictionary!
    const DynamicPrintConfig &combined_config,
    // Select the preset after loading?
    LoadAndSelect select)
{
    // Load the preset over a default preset, so that the missing fields are filled in from the default preset.
    DynamicPrintConfig cfg(this->default_preset_for(combined_config).config);
    t_config_option_keys keys = cfg.keys();
    cfg.apply_only(combined_config, keys, true);
    std::string &inherits = Preset::inherits(cfg);
    if (select == LoadAndSelect::Never)
    {
        // Some filament profile has been selected and modified already.
        // Check whether this profile is equal to the modified edited profile.
        const Preset &edited = this->get_edited_preset();
        if ((edited.name == original_name || edited.name == inherits) && profile_print_params_same(edited.config, cfg))
            // Just point to that already selected and edited profile.
            return ExternalPreset(&(*this->find_preset_internal(edited.name)), false);
    }
    // The preset of the name stored inside the config, or of a name it was renamed from, or, when the loaded preset may
    // be selected, the one it inherits, whose settings the loaded ones then override. keep_bed_types_of_named_preset
    // looks the preset up by the same function.
    bool by_inherits = false;
    const size_t target = this->find_external_target(original_name,
                                                     select != LoadAndSelect::Never ? inherits : std::string(),
                                                     by_inherits);
    const bool found = target != size_t(-1);
    std::deque<Preset>::iterator it = found ? m_presets.begin() + target : m_presets.end();
    if (found && profile_print_params_same(it->config, cfg) && (by_inherits || it->is_visible))
    {
        // The preset exists and it matches the values stored inside config. One found by its own name must also be
        // visible.
        if (select == LoadAndSelect::Always)
            this->select_preset(target);
        return ExternalPreset(&(*it), false);
    }
    if (found)
    {
        if (select != LoadAndSelect::Never)
        {
            const size_t idx = it - m_presets.begin();
            // The newly selected preset can be activated AND have to be make as visible.
            bool is_installed = !m_presets[idx].is_visible;

            // Select the existing preset and override it with new values, so that
            // the differences will be shown in the preset editor against the referenced profile.
            this->select_preset(idx);

            // update dirty state only if it's needed
            if (!profile_print_params_same(it->config, cfg))
            {
                // The source config may contain keys from many possible preset types. Just copy those that relate to this preset.

                // Following keys are not used neither by the UI nor by the slicing core, therefore they are not important
                // Erase them from config apply to avoid redundant "dirty" parameter in loaded preset.
                for (const char *key :
                     {"print_settings_id", "filament_settings_id", "printer_settings_id", "filament_vendor",
                      "printer_model", "printer_variant", "default_print_profile", "default_filament_profile"})
                    keys.erase(std::remove(keys.begin(), keys.end(), key), keys.end());

                this->get_edited_preset().config.apply_only(combined_config, keys, true);
                this->update_dirty();
                // Don't save the newly loaded project as a "saved into project" state.
                //update_saved_preset_from_current_preset();
                assert(this->get_edited_preset().is_dirty);
            }
            return ExternalPreset(&(*it), this->get_edited_preset().is_dirty, is_installed);
        }
        if (inherits.empty())
        {
            // Update the "inherits" field.
            // There is a profile with the same name already loaded. Should we update the "inherits" field?
            inherits = it->vendor ? it->name : it->inherits();
        }
    }

    // The external preset does not match an internal preset, load the external preset.
    std::string new_name;
    for (size_t idx = 0;; ++idx)
    {
        std::string suffix;
        if (original_name.empty())
        {
            if (idx > 0)
                suffix = " (" + std::to_string(idx) + ")";
        }
        else
        {
            if (idx == 0)
                suffix = " (" + original_name + ")";
            else
                suffix = " (" + original_name + "-" + std::to_string(idx) + ")";
        }
        new_name = name + suffix;
        it = this->find_preset_internal(new_name);
        if (it == m_presets.end() || it->name != new_name)
            // Unique profile name. Insert a new profile.
            break;
        if (profile_print_params_same(it->config, cfg))
        {
            // The preset exists and it matches the values stored inside config.
            if (select == LoadAndSelect::Always)
                this->select_preset(it - m_presets.begin());
            return ExternalPreset(&(*it), false);
        }
        // Form another profile name.
    }
    // Insert a new profile.
    Preset &preset = this->load_preset(path, new_name, std::move(cfg), select == LoadAndSelect::Always);
    preset.is_external = true;
    if (this->m_idx_selected != size_t(-1) && &this->get_selected_preset() == &preset)
        this->get_edited_preset().is_external = true;

    return ExternalPreset(&preset, false);
}

size_t PresetCollection::find_external_target(const std::string &original_name, const std::string &inherits,
                                              bool &by_inherits) const
{
    by_inherits = false;
    if (const auto it = this->find_preset_internal(original_name); it != m_presets.end() && it->name == original_name)
        return size_t(it - m_presets.begin());
    // A name the loaded system profiles were renamed from
    if (const auto it = this->find_preset_renamed(original_name); it != m_presets.end())
        return size_t(it - m_presets.begin());
    if (!inherits.empty())
        if (const auto it = this->find_preset_internal(inherits); it != m_presets.end() && it->name == inherits)
        {
            by_inherits = true;
            return size_t(it - m_presets.begin());
        }
    return size_t(-1);
}

// The printer's entry of a loaded file's inherits_cummulative, read before Preset::normalize, at the place
// load_config_file_config reads it after the normalization. inherits_cummulative holds the print's entry, one for each
// extruder, then the printer's. The normalization cuts the nozzles to MAX_EXTRUDERS and sizes the filament diameters to
// them, so the load reads at the nozzle count plus 1, whatever the file's filament diameters are. In a file with more
// nozzles than that, the cap keeps the printer's entry last in a list of MAX_EXTRUDERS + 2 entries or more. Empty when
// the file has no such entry.
static std::string inherited_printer_name(const DynamicPrintConfig &file_config)
{
    const auto *nozzles = file_config.option<ConfigOptionFloats>("nozzle_diameter");
    const auto *inherited = file_config.option<ConfigOptionStrings>("inherits_cummulative");
    if (nozzles == nullptr || inherited == nullptr)
        return {};
    const size_t count = nozzles->values.size();
    if (count <= MAX_EXTRUDERS)
        return count + 1 < inherited->values.size() ? inherited->values[count + 1] : std::string();
    return inherited->values.size() >= MAX_EXTRUDERS + 2 ? inherited->values.back() : std::string();
}

bool PresetCollection::keep_bed_types_of_named_preset(DynamicPrintConfig &file_config) const
{
    if (has_bed_type_list(file_config))
        return false;
    // The names load_config_file_config hands load_external_preset: the file's printer name and the name its printer
    // inherits
    const ConfigOptionString *printer_name = file_config.option<ConfigOptionString>("printer_settings_id");
    bool by_inherits = false;
    const size_t target = this->find_external_target(printer_name != nullptr ? printer_name->value : std::string(),
                                                     inherited_printer_name(file_config), by_inherits);
    if (target == size_t(-1))
        return false;

    // The selected preset may hold an installed plate the user picked since it was saved
    const DynamicPrintConfig &printer = target == m_idx_selected ? m_edited_preset.config : m_presets[target].config;
    const ConfigOptionFloat *file_z_offset = file_config.option<ConfigOptionFloat>("z_offset");
    const double asked = file_z_offset != nullptr ? file_z_offset->value : 0.;
    for (const char *key : {"bed_types", "bed_type", "z_offset"})
        if (const ConfigOption *option = printer.option(key); option != nullptr)
            file_config.set_key_value(key, option->clone());
    DBG_COUNT_LOAD("BED_TYPES_KEPT_FOR_FILE_WITHOUT_LIST");

    // What the printer prints at: its own z_offset and its installed plate's offset, as the engine adds them
    const ConfigOptionStrings *records = printer.option<ConfigOptionStrings>("bed_types");
    const ConfigOptionString *installed = printer.option<ConfigOptionString>("bed_type");
    const BedType plate =
        resolve_bed_type(parse_bed_types(records != nullptr ? records->values : std::vector<std::string>()).types,
                         installed != nullptr ? std::string_view(installed->value) : std::string_view(), nullptr);
    const ConfigOptionFloat *printer_z_offset = printer.option<ConfigOptionFloat>("z_offset");
    const double prints_at = (printer_z_offset != nullptr ? printer_z_offset->value : 0.) + plate.z_offset;
    if (!(std::abs(asked - prints_at) <= kZOffsetCopyTolerance))
    {
        DBG_COUNT_LOAD("Z_OFFSET_OF_FILE_NOT_USED");
        BOOST_LOG_TRIVIAL(warning) << "A file with no build plate list was opened on printer \""
                                   << m_presets[target].name << "\", which keeps its installed build plate \""
                                   << plate.name << "\": the file's Z offset of " << asked
                                   << " mm is not used, and the printer prints at " << prints_at << " mm";
    }
    return true;
}

Preset &PresetCollection::load_preset(const std::string &path, const std::string &name, DynamicPrintConfig &&config,
                                      bool select)
{
    auto it = this->find_preset_internal(name);
    if (it == m_presets.end() || it->name != name)
    {
        // The preset was not found. Create a new preset.
        const size_t idx = size_t(it - m_presets.begin());
        it = m_presets.emplace(it, Preset(m_type, name, false));
        // An insert at or ahead of the selected preset moves it one place on, so it stays the selected one
        if (m_idx_selected != size_t(-1) && idx <= m_idx_selected)
            ++m_idx_selected;
    }
    Preset &preset = *it;
    preset.file = path;
    preset.config = std::move(config);
    preset.loaded = true;
    preset.is_dirty = false;
    if (select)
        this->select_preset_by_name(name, true);
    return preset;
}

bool PresetCollection::save_current_preset(const std::string &new_name, bool detach)
{
    bool is_saved_as_new{false};
    // 1) Find the preset with a new_name or create a new one,
    // initialize it with the edited config.
    auto it = this->find_preset_internal(new_name);
    if (it != m_presets.end() && it->name == new_name)
    {
        // Preset with the same name found.
        Preset &preset = *it;
        if (preset.is_default || preset.is_external || preset.is_system)
            // Cannot overwrite the default preset.
            return false;
        // Overwriting an existing preset.
        preset.config = std::move(m_edited_preset.config);
        // The newly saved preset will be activated -> make it visible.
        preset.is_visible = true;
        if (detach)
        {
            // Clear the link to the parent profile.
            preset.vendor = nullptr;
            preset.inherits().clear();
            preset.alias.clear();
            preset.renamed_from.clear();
        }
    }
    else
    {
        is_saved_as_new = true;
        // Creating a new preset.
        Preset &preset = *m_presets.insert(it, m_edited_preset);
        std::string &inherits = preset.inherits();
        std::string old_name = preset.name;
        preset.name = new_name;
        preset.file = this->path_from_name(new_name);
        preset.vendor = nullptr;
        preset.alias.clear();
        preset.renamed_from.clear();
        if (detach)
        {
            // Clear the link to the parent profile.
            inherits.clear();
        }
        else if (preset.is_system)
        {
            // Inheriting from a system preset.
            inherits = /* preset.vendor->name + "/" + */ old_name;
        }
        else if (inherits.empty())
        {
            // Inheriting from a user preset. Link the new preset to the old preset.
            // inherits = old_name;
        }
        else
        {
            // Inherited from a user preset. Just maintain the "inherited" flag,
            // meaning it will inherit from either the system preset, or the inherited user preset.
        }
        preset.is_default = false;
        preset.is_system = false;
        preset.is_external = false;
        // The newly saved preset will be activated -> make it visible.
        preset.is_visible = true;
        // Just system presets have aliases
        preset.alias.clear();
    }
    // 2) Activate the saved preset.
    this->select_preset_by_name(new_name, true);
    // 2) Store the active preset to disk.
    this->get_selected_preset().save();

    return is_saved_as_new;
}

Preset &PresetCollection::get_preset_with_name(const std::string &new_name, const Preset *initial_preset)
{
    // 1) Find the preset with a new_name or create a new one,
    // initialize it with the preset_to config.
    auto it = this->find_preset_internal(new_name);
    if (it != m_presets.end() && it->name == new_name)
    {
        // Preset with the same name found.
        Preset &preset = *it;
        if (!preset.is_default && !preset.is_external && !preset.is_system && initial_preset->name != new_name)
        {
            // Overwriting an existing preset if it isn't default/external/system or isn't an initial_preset
            preset.config = initial_preset->config;
            // The newly saved preset can be activated -> make it visible.
            preset.is_visible = true;
        }
        return preset;
    }

    const std::string selected_preset_name = this->get_selected_preset_name();

    // Creating a new preset.
    Preset &preset = *m_presets.insert(it, *initial_preset);
    std::string &inherits = preset.inherits();
    std::string old_name = preset.name;
    preset.name = new_name;
    preset.file = this->path_from_name(new_name);
    preset.vendor = nullptr;
    preset.alias.clear();
    preset.renamed_from.clear();
    if (preset.is_system)
    {
        // Inheriting from a system preset.
        inherits = old_name;
    }
    else if (inherits.empty())
    {
        // Inheriting from a user preset. Link the new preset to the old preset.
        // inherits = old_name;
    }
    else
    {
        // Inherited from a user preset. Just maintain the "inherited" flag,
        // meaning it will inherit from either the system preset, or the inherited user preset.
    }
    preset.is_default = false;
    preset.is_system = false;
    preset.is_external = false;
    // The newly saved preset can be activated -> make it visible.
    preset.is_visible = true;
    // Just system presets have aliases
    preset.alias.clear();

    // sort printers and get new it
    std::sort(m_presets.begin(), m_presets.end());

    // set initial preset selection
    this->select_preset_by_name(selected_preset_name, true);

    it = this->find_preset_internal(new_name);
    assert(it != m_presets.end());

    return *it;
}

bool PresetCollection::delete_current_preset()
{
    const Preset &selected = this->get_selected_preset();
    if (selected.is_default)
        return false;
    if (!selected.is_external && !selected.is_system)
    {
        // Erase the preset file.
        boost::nowide::remove(selected.file.c_str());
    }
    // Remove the preset from the list.
    m_presets.erase(m_presets.begin() + m_idx_selected);
    // Rebuild maps so stale entries don't cause false matches on re-import
    update_map_alias_to_profile_name();
    update_map_system_profile_renamed();
    // Find the next visible preset.
    size_t new_selected_idx = m_idx_selected;
    if (new_selected_idx < m_presets.size())
        for (; new_selected_idx < m_presets.size() && !m_presets[new_selected_idx].is_visible; ++new_selected_idx)
            ;
    if (new_selected_idx == m_presets.size())
        for (--new_selected_idx; new_selected_idx > 0 && !m_presets[new_selected_idx].is_visible; --new_selected_idx)
            ;
    this->select_preset(new_selected_idx);
    return true;
}

bool PresetCollection::delete_preset(const std::string &name)
{
    if (name == this->get_selected_preset().name)
        return delete_current_preset();

    const std::string selected_preset_name = this->get_selected_preset_name();

    auto it = this->find_preset_internal(name);
    if (it == m_presets.end() || it->name != name)
        return false;

    const Preset &preset = *it;
    if (preset.is_default)
        return false;
    if (!preset.is_external && !preset.is_system)
    {
        // Erase the preset file.
        boost::nowide::remove(preset.file.c_str());
    }
    m_presets.erase(it);
    // Rebuild maps so stale entries don't cause false matches on re-import
    update_map_alias_to_profile_name();
    update_map_system_profile_renamed();

    // update selected preset
    this->select_preset_by_name(selected_preset_name, true);

    return true;
}

std::string PresetCollection::renamed_file_path(const std::string &new_name) const
{
    if (m_idx_selected >= m_presets.size())
        return std::string();
    return (boost::filesystem::path(this->get_selected_preset().file).parent_path() / (new_name + ".ini"))
        .make_preferred()
        .string();
}

PresetRenameRefusal PresetCollection::name_or_file_taken(const std::string &name, const std::string &file,
                                                         const std::string &own_file, size_t excluded_idx) const
{
    if (index_of_name_case_ignored(name, excluded_idx) != size_t(-1))
        return PresetRenameRefusal::NameInUse;

    // The file exists and is not the preset's own (another preset's, or no loaded preset's); an error of either
    // call reads as false
    boost::system::error_code exists_error;
    const bool file_exists = boost::filesystem::exists(file, exists_error) && !exists_error;
    boost::system::error_code own_error;
    const bool is_own_file = file_exists && boost::filesystem::equivalent(file, own_file, own_error) && !own_error;
    if (file_exists && !is_own_file)
        return PresetRenameRefusal::FileExists;

    return PresetRenameRefusal::None;
}

PresetRenameRefusal PresetCollection::rename_refusal(const std::string &new_name) const
{
    if (m_idx_selected >= m_presets.size())
        return PresetRenameRefusal::NotRenamable;
    const Preset &selected = this->get_selected_preset();
    if (!selected.is_renamable())
        return PresetRenameRefusal::NotRenamable;

    // A plain file name, with no folder part
    const std::string file_name = new_name + ".ini";
    if (new_name.empty() || boost::filesystem::path(file_name).filename().string() != file_name)
        return PresetRenameRefusal::InvalidName;

    return name_or_file_taken(new_name, renamed_file_path(new_name), selected.file, m_idx_selected);
}

size_t PresetCollection::index_of_name_case_ignored(const std::string &name, size_t excluded_idx) const
{
    // The rename dialog's comparison: letter case ignored, the default presets included
    const std::string lower_name = boost::to_lower_copy(name);
    for (size_t idx = 0; idx < m_presets.size(); ++idx)
        if (idx != excluded_idx && boost::to_lower_copy(m_presets[idx].name) == lower_name)
            return idx;
    return size_t(-1);
}

ProfileNameVerdict PresetCollection::import_name_verdict(const std::string &name) const
{
    auto verdict_of = [](const Preset &preset)
    {
        ProfileNameVerdict verdict;
        verdict.taken_by = preset.name;
        if (preset.is_default || preset.is_system)
            verdict.state = ProfileNameState::Protected;
        else if (preset.is_external)
            verdict.state = ProfileNameState::Occupied;
        else
            verdict.state = ProfileNameState::Replaces;
        return verdict;
    };

    for (const Preset &preset : m_presets)
        if (preset.name == name)
            return verdict_of(preset);
    if (const size_t idx = index_of_name_case_ignored(name, size_t(-1)); idx != size_t(-1))
        return verdict_of(m_presets[idx]);

    ProfileNameVerdict verdict;
    // A name that is not its own cleaned form never reaches the disk
    if (clean_profile_name(name).name != name)
    {
        verdict.state = ProfileNameState::Unusable;
        return verdict;
    }
    if (m_dir_path.empty())
        return verdict;

    // ".ini" is added whatever the name ends in; an error of the test reads as "does not exist"
    const boost::filesystem::path file = (boost::filesystem::path(m_dir_path) / (name + ".ini")).make_preferred();
    boost::system::error_code exists_error;
    if (!boost::filesystem::exists(file, exists_error) || exists_error)
        return verdict;

    // The file is a preset's when the file system calls it that preset's own file: a name that differs in the case
    // of a letter outside A to Z, or the file's short name, is that preset where the file system says so. An error
    // or an empty file reads as "not the same".
    for (const Preset &preset : m_presets)
    {
        if (preset.file.empty())
            continue;
        boost::system::error_code same_error;
        if (boost::filesystem::equivalent(file, boost::filesystem::path(preset.file), same_error) && !same_error)
            return verdict_of(preset);
    }
    verdict.state = ProfileNameState::Occupied;
    verdict.taken_by = file.string();
    return verdict;
}

const Preset *PresetCollection::get_selected_preset_parent() const
{
    if (this->get_selected_idx() == size_t(-1))
        // This preset collection has no preset activated yet. Only the get_edited_preset() is valid.
        return nullptr;

    const Preset &selected_preset = this->get_selected_preset();
    if (selected_preset.is_system || selected_preset.is_default)
        return &selected_preset;

    const Preset &edited_preset = this->get_edited_preset();
    const std::string &inherits = edited_preset.inherits();
    const Preset *preset = nullptr;
    if (inherits.empty())
    {
        if (selected_preset.is_external)
            return nullptr;
        preset = &this->default_preset(0);
    }
    else
        preset = this->find_preset(inherits, false);
    if (preset == nullptr)
    {
        // Resolve the "renamed_from" field.
        assert(!inherits.empty());
        auto it = this->find_preset_renamed(inherits);
        if (it != m_presets.end())
            preset = &(*it);
    }
    return (preset == nullptr /* || preset->is_default*/ || preset->is_external) ? nullptr : preset;
}

const Preset *PresetCollection::get_preset_parent(const Preset &child) const
{
    const std::string &inherits = child.inherits();
    if (inherits.empty())
        // 		return this->get_selected_preset().is_system ? &this->get_selected_preset() : nullptr;
        return nullptr;
    const Preset *preset = this->find_preset(inherits, false);
    if (preset == nullptr)
    {
        auto it = this->find_preset_renamed(inherits);
        if (it != m_presets.end())
            preset = &(*it);
    }
    return
        // not found
        (preset == nullptr /* || preset->is_default */ ||
         // this should not happen, user profile should not derive from an external profile
         preset->is_external ||
         // this should not happen, however people are creative
         preset == &child)
            ? nullptr
            : preset;
}

// Return vendor of the first parent profile, for which the vendor is defined, or null if such profile does not exist.
PresetWithVendorProfile PresetCollection::get_preset_with_vendor_profile(const Preset &preset) const
{
    const Preset *p = &preset;
    const VendorProfile *v = nullptr;
    do
    {
        if (p->vendor != nullptr)
        {
            v = p->vendor;
            break;
        }
        p = this->get_preset_parent(*p);
    } while (p != nullptr);
    return PresetWithVendorProfile(preset, v);
}

const std::string &PresetCollection::get_preset_name_by_alias(const std::string &alias) const
{
    for (
        // Find the 1st profile name with the alias.
        auto it =
            Luminary::lower_bound_by_predicate(m_map_alias_to_profile_name.begin(), m_map_alias_to_profile_name.end(),
                                               [&alias](auto &l) { return l.first < alias; });
        // Continue over all profile names with the same alias.
        it != m_map_alias_to_profile_name.end() && it->first == alias; ++it)
        if (auto it_preset = this->find_preset_internal(it->second);
            it_preset != m_presets.end() && it_preset->name == it->second && it_preset->is_visible &&
            (it_preset->is_compatible || size_t(it_preset - m_presets.begin()) == m_idx_selected))
            return it_preset->name;
    return alias;
}

const std::string &PresetCollection::get_preset_name_by_alias_invisible(const std::string &alias) const
{
    for (
        // Find the 1st profile name with the alias.
        auto it =
            Luminary::lower_bound_by_predicate(m_map_alias_to_profile_name.begin(), m_map_alias_to_profile_name.end(),
                                               [&alias](auto &l) { return l.first < alias; });
        // Continue over all profile names with the same alias.
        it != m_map_alias_to_profile_name.end() && it->first == alias; ++it)
        if (auto it_preset = this->find_preset_internal(it->second);
            it_preset != m_presets.end() && it_preset->name == it->second && it_preset->is_compatible)
            return it_preset->name;
    return alias;
}

const std::string *PresetCollection::get_preset_name_renamed(const std::string &old_name) const
{
    auto it_renamed = m_map_system_profile_renamed.find(old_name);
    if (it_renamed != m_map_system_profile_renamed.end())
        return &it_renamed->second;
    return nullptr;
}

const std::string &PresetCollection::get_suffix_modified()
{
    return g_suffix_modified;
}

// Return a preset by its name. If the preset is active, a temporary copy is returned.
// If a preset is not found by its name, null is returned.
Preset *PresetCollection::find_preset(const std::string &name, bool first_visible_if_not_found,
                                      bool respect_active_preset /*= true*/)
{
    Preset key(m_type, name, false);
    auto it = this->find_preset_internal(name);
    // Ensure that a temporary copy is returned if the preset found is currently selected.
    return (it != m_presets.end() && it->name == key.name)
               ? &this->preset(it - m_presets.begin(), respect_active_preset)
           : first_visible_if_not_found ? &this->first_visible()
                                        : nullptr;
}

size_t PresetCollection::get_preset_idx_by_name(const std::string name) const
{
    auto it = this->find_preset_internal(name);
    return it != m_presets.end() ? it - m_presets.begin() : size_t(-1);
}

// Return index of the first visible preset. Certainly at least the '- default -' preset shall be visible.
size_t PresetCollection::first_visible_idx() const
{
    size_t idx = m_default_suppressed ? m_num_default_presets : 0;
    for (; idx < m_presets.size(); ++idx)
        if (m_presets[idx].is_visible)
            break;
    if (idx == m_presets.size())
        idx = 0;
    return idx;
}

void PresetCollection::set_default_suppressed(bool default_suppressed)
{
    if (m_default_suppressed != default_suppressed)
    {
        m_default_suppressed = default_suppressed;
        bool default_visible = !default_suppressed || m_idx_selected < m_num_default_presets;
        for (size_t i = 0; i < m_num_default_presets; ++i)
            m_presets[i].is_visible = default_visible;
    }
}

size_t PresetCollection::update_compatible_internal(const PresetWithVendorProfile &active_printer,
                                                    const PresetWithVendorProfile *active_print,
                                                    PresetSelectCompatibleType unselect_if_incompatible)
{
    DynamicPrintConfig config;
    config.set_key_value("printer_preset", new ConfigOptionString(active_printer.preset.name));
    const ConfigOption *opt = active_printer.preset.config.option("nozzle_diameter");
    if (opt)
        config.set_key_value("num_extruders",
                             new ConfigOptionInt((int) static_cast<const ConfigOptionFloats *>(opt)->values.size()));
    bool some_compatible = false;
    for (size_t idx_preset = m_num_default_presets; idx_preset < m_presets.size(); ++idx_preset)
    {
        bool selected = idx_preset == m_idx_selected;
        Preset &preset_selected = m_presets[idx_preset];
        Preset &preset_edited = selected ? m_edited_preset : preset_selected;

        const PresetWithVendorProfile this_preset_with_vendor_profile = this->get_preset_with_vendor_profile(
            preset_edited);
        bool was_compatible = preset_edited.is_compatible;
        preset_edited.is_compatible = is_compatible_with_printer(this_preset_with_vendor_profile, active_printer,
                                                                 &config);
        some_compatible |= preset_edited.is_compatible;
        if (active_print != nullptr)
            preset_edited.is_compatible &= is_compatible_with_print(this_preset_with_vendor_profile, *active_print,
                                                                    active_printer);
        if (!preset_edited.is_compatible && selected &&
            (unselect_if_incompatible == PresetSelectCompatibleType::Always ||
             (unselect_if_incompatible == PresetSelectCompatibleType::OnlyIfWasCompatible && was_compatible)))
            m_idx_selected = size_t(-1);
        if (selected)
            preset_selected.is_compatible = preset_edited.is_compatible;
    }

    // Update visibility of the default profiles here if the defaults are suppressed, the current profile is not compatible and we don't want to select another compatible profile.
    if (m_idx_selected >= m_num_default_presets && m_default_suppressed)
        for (size_t i = 0; i < m_num_default_presets; ++i)
            m_presets[i].is_visible = !some_compatible;
    return m_idx_selected;
}

// Update a dirty flag of the current preset
// Return true if the dirty flag changed.
bool PresetCollection::update_dirty()
{
    bool was_dirty = this->get_selected_preset().is_dirty;
    bool is_dirty = current_is_dirty();
    this->get_selected_preset().is_dirty = is_dirty;
    this->get_edited_preset().is_dirty = is_dirty;

    return was_dirty != is_dirty;
}

template<class T>
void add_correct_opts_to_diff(const std::string &opt_key, t_config_option_keys &vec, const ConfigBase &other,
                              const ConfigBase &this_c)
{
    const T *opt_init = static_cast<const T *>(other.option(opt_key));
    const T *opt_cur = static_cast<const T *>(this_c.option(opt_key));

    // Safety check for empty vectors
    if (!opt_init || !opt_cur)
    {
        return;
    }

    // Special handling for print_nozzles which might have empty values
    if (opt_key == "print_nozzles")
    {
        if (opt_init->values.empty() && opt_cur->values.empty())
        {
            // Both empty, no difference
            return;
        }
        if (opt_init->values.empty() != opt_cur->values.empty())
        {
            // One is empty, one isn't - they're different
            vec.emplace_back(opt_key);
            return;
        }
    }

    int opt_init_max_id = opt_init->values.size() - 1;
    for (int i = 0; i < int(opt_cur->values.size()); i++)
    {
        int init_id = i <= opt_init_max_id ? i : 0;
        if (opt_init->values.empty() || opt_cur->values[i] != opt_init->values[init_id])
            vec.emplace_back(opt_key + "#" + std::to_string(i));
    }
}

// list of options with vector variable, which is independent from number of extruders
static const std::set<std::string> independent_from_extruder_number_options = {
    "bed_shape",
    // One record per bed type, not per extruder
    "bed_types",
    "compatible_printers",
    "compatible_prints",
    "filament_ramming_parameters",
    "gcode_substitutions",
    // One record per nozzle, not per extruder
    "nozzles",
    "post_process",
    "preprocessing_scripts_filament",
    "preprocessing_scripts_print",
    "preprocessing_scripts_printer",
    // One record per tuned nozzle of the print preset, not per extruder
    "print_nozzles",
};

bool PresetCollection::is_independent_from_extruder_number_option(const std::string &opt_key)
{
    return independent_from_extruder_number_options.find(opt_key) != independent_from_extruder_number_options.end();
}

// Use deep_diff to correct return of changed options, considering individual options for each extruder.
inline t_config_option_keys deep_diff(const ConfigBase &config_this, const ConfigBase &config_other)
{
    t_config_option_keys diff;
    for (const t_config_option_key &opt_key : config_this.keys())
    {
        const ConfigOption *this_opt = config_this.option(opt_key);
        const ConfigOption *other_opt = config_other.option(opt_key);
        if (this_opt != nullptr && other_opt != nullptr && *this_opt != *other_opt)
        {
            if (PresetCollection::is_independent_from_extruder_number_option(opt_key))
            {
                // Scalar variable, or a vector variable, which is independent from number of extruders,
                // thus the vector is presented to the user as a single input.
                diff.emplace_back(opt_key);
            }
            else if (opt_key == "default_filament_profile")
            {
                // Ignore this field, it is not presented to the user, therefore showing a "modified" flag for this parameter does not help.
                // Also the length of this field may differ, which may lead to a crash if the block below is used.
            }
            else if (opt_key == "thumbnails")
            {
                // "thumbnails" can not contain extensions in old config but they are valid and use PNG extension by default
                // So, check if "thumbnails" is really changed
                // We will compare full thumbnails instead of exactly config values
                auto [thumbnails, er] = GCodeThumbnails::make_and_check_thumbnail_list(config_this);
                auto [thumbnails_new, er_new] = GCodeThumbnails::make_and_check_thumbnail_list(config_other);
                if (thumbnails != thumbnails_new || er != er_new)
                    // if those strings are actually the same, erase them from the list of dirty oprions
                    diff.emplace_back(opt_key);
            }
            else
            {
                switch (other_opt->type())
                {
                case coInts:
                    add_correct_opts_to_diff<ConfigOptionInts>(opt_key, diff, config_other, config_this);
                    break;
                case coBools:
                    add_correct_opts_to_diff<ConfigOptionBools>(opt_key, diff, config_other, config_this);
                    break;
                case coFloats:
                    add_correct_opts_to_diff<ConfigOptionFloats>(opt_key, diff, config_other, config_this);
                    break;
                case coStrings:
                    add_correct_opts_to_diff<ConfigOptionStrings>(opt_key, diff, config_other, config_this);
                    break;
                case coPercents:
                    add_correct_opts_to_diff<ConfigOptionPercents>(opt_key, diff, config_other, config_this);
                    break;
                case coPoints:
                    add_correct_opts_to_diff<ConfigOptionPoints>(opt_key, diff, config_other, config_this);
                    break;
                case coFloatsOrPercents:
                    add_correct_opts_to_diff<ConfigOptionFloatsOrPercents>(opt_key, diff, config_other, config_this);
                    break;
                case coEnums:
                    add_correct_opts_to_diff<ConfigOptionEnumsGeneric>(opt_key, diff, config_other, config_this);
                    break;
                default:
                    diff.emplace_back(opt_key);
                    break;
                }
                // "nozzle_diameter" is a vector option which contain info about diameter for each nozzle
                // But in the same time size of this vector indicates about count of extruders,
                // So, we need to add it to the diff if its size is changed.
                if (opt_key == "nozzle_diameter" && static_cast<const ConfigOptionFloats *>(this_opt)->size() !=
                                                        static_cast<const ConfigOptionFloats *>(other_opt)->size())
                    diff.emplace_back(opt_key);
            }
        }
    }
    return diff;
}

static constexpr const std::initializer_list<const char *> optional_keys{"compatible_prints", "compatible_printers"};

bool PresetCollection::is_dirty(const Preset *edited, const Preset *reference)
{
    if (edited != nullptr && reference != nullptr)
    {
        // Special handling for print presets with print_nozzles
        if (edited->type == Preset::TYPE_PRINT)
        {
            // Ensure both configs have print_nozzles before comparison
            bool edited_has = edited->config.has("print_nozzles");
            bool ref_has = reference->config.has("print_nozzles");

            if (edited_has != ref_has)
            {
                // One has it, one doesn't - configs are different
                return true;
            }
        }

        // Only compares options existing in both configs.

        try
        {
            bool is_dirty = !reference->config.equals(edited->config);

            if (is_dirty && edited->type != Preset::TYPE_FILAMENT)
            {
                // for non-filaments preset check deep difference for compared configs
                // there can be cases (as for thumbnails), when configs can logically equal
                // even when their values are not equal.
                is_dirty = !deep_diff(edited->config, reference->config).empty();
            }

            if (is_dirty)
                return true;
        }
        catch (const std::exception &)
        {
            return true; // Consider it dirty if comparison fails
        }
        catch (...)
        {
            return true; // Consider it dirty if comparison fails
        }
        // The "compatible_printers" option key is handled differently from the others:
        // It is not mandatory. If the key is missing, it means it is compatible with any printer.
        // If the key exists and it is empty, it means it is compatible with no printer.
        for (auto &opt_key : optional_keys)
            if (reference->config.has(opt_key) != edited->config.has(opt_key))
                return true;
    }
    return false;
}

std::vector<std::string> PresetCollection::dirty_options(const Preset *edited, const Preset *reference,
                                                         const bool deep_compare /*= false*/)
{
    std::vector<std::string> changed;
    if (edited != nullptr && reference != nullptr)
    {
        // Only compares options existing in both configs.
        changed = deep_compare ? deep_diff(edited->config, reference->config) : reference->config.diff(edited->config);
        // The "compatible_printers" option key is handled differently from the others:
        // It is not mandatory. If the key is missing, it means it is compatible with any printer.
        // If the key exists and it is empty, it means it is compatible with no printer.
        for (auto &opt_key : optional_keys)
            if (reference->config.has(opt_key) != edited->config.has(opt_key))
                changed.emplace_back(opt_key);
    }
    return changed;
}

std::vector<std::string> PresetCollection::edited_dirty_options(const Preset *edited, const Preset *reference,
                                                                const bool deep_compare /*= false*/)
{
    std::vector<std::string> changed = dirty_options(edited, reference, deep_compare);
    // For printer presets, the installed nozzle's four keys get no per-key mark: they are set in the
    // nozzle editor, not edited as settings. The deep compare lists them per extruder ("nozzle_diameter#1"),
    // so the match is on the base key. The installed build plate and the plate list get none either: the
    // build plates editor writes them into both copies, so they are never a per-key edit. Two named presets
    // compared with dirty_options still list them
    if (edited != nullptr && reference != nullptr && edited->type == Preset::TYPE_PRINTER)
        changed.erase(std::remove_if(changed.begin(), changed.end(),
                                     [](const std::string &key)
                                     {
                                         const std::string base = key.substr(0, key.find('#'));
                                         return base == "nozzle_diameter" || base == "nozzle_high_flow" ||
                                                base == "nozzle" || base == "nozzle_hardened" || base == "bed_type" ||
                                                base == "bed_types";
                                     }),
                      changed.end());
    return changed;
}

std::string PresetCollection::option_of_key(const std::string &key)
{
    return key.substr(0, key.find('#'));
}

size_t PresetCollection::apply_listed_options(DynamicPrintConfig &to, const DynamicPrintConfig &from,
                                              const std::vector<std::string> &keys)
{
    const std::vector<std::string> &extruder_keys = print_config_def.extruder_option_keys();
    size_t left_out = 0;
    for (const std::string &key : keys)
    {
        const std::string name = option_of_key(key);
        if (to.def()->get(name) == nullptr)
        {
            DBG_COUNT_LOAD("PRESET_OPTION_ELEMENT_UNUSABLE");
            ++left_out;
            continue;
        }

        const size_t hash = key.find('#');
        if (hash == std::string::npos)
        {
            to.apply_only(from, {key});
            continue;
        }

        // One element: an index of one to four digits, and a non-empty source vector of the target's type
        const std::string index_text = key.substr(hash + 1);
        const bool index_ok = !index_text.empty() && index_text.size() <= 4 &&
                              std::all_of(index_text.begin(), index_text.end(),
                                          [](char c) { return c >= '0' && c <= '9'; });
        ConfigOption *target_option = to.option(name);
        const ConfigOption *source_option = from.option(name);
        if (!index_ok || target_option == nullptr || source_option == nullptr || !target_option->is_vector() ||
            !source_option->is_vector() || target_option->type() != source_option->type() ||
            static_cast<const ConfigOptionVectorBase *>(source_option)->empty())
        {
            DBG_COUNT_LOAD("PRESET_OPTION_ELEMENT_UNUSABLE");
            ++left_out;
            continue;
        }

        auto *target = static_cast<ConfigOptionVectorBase *>(target_option);
        const size_t i = size_t(std::stoul(index_text));
        // An extruder the target does not have stays out, so the vector keeps one value per extruder; set_at
        // would grow it. Any other vector grows by its first value, which is what is read for a missing element.
        if (i >= target->size() && std::find(extruder_keys.begin(), extruder_keys.end(), name) != extruder_keys.end())
        {
            DBG_COUNT_LOAD("PRESET_OPTION_ELEMENT_BEYOND_TARGET");
            ++left_out;
            continue;
        }
        // Element i of the source, or its first element when it is shorter (the element the comparison held)
        target->set_at(source_option, i, i);
    }
    return left_out;
}

// Select a new preset. This resets all the edits done to the currently selected preset.
// If the preset with index idx does not exist, a first visible preset is selected.
Preset &PresetCollection::select_preset(size_t idx)
{
    for (Preset &preset : m_presets)
        preset.is_dirty = false;
    if (idx >= m_presets.size())
        idx = first_visible_idx();
    m_idx_selected = idx;
    if (!m_presets[idx].is_visible)
        // The newly selected preset can be activated -> make it visible.
        m_presets[idx].is_visible = true;

    m_edited_preset = m_presets[idx];
    bool default_visible = !m_default_suppressed || m_idx_selected < m_num_default_presets;
    for (size_t i = 0; i < m_num_default_presets; ++i)
        m_presets[i].is_visible = default_visible;
    return m_presets[idx];
}

bool PresetCollection::select_preset_by_name(const std::string &name_w_suffix, bool force,
                                             bool force_invisible /*= false*/)
{
    std::string name = Preset::remove_suffix_modified(name_w_suffix);
    // 1) Try to find the preset by its name.
    auto it = this->find_preset_internal(name);
    size_t idx = 0;
    if (it != m_presets.end() && it->name == name && (force_invisible || it->is_visible))
        // Preset found by its name and it is visible.
        idx = it - m_presets.begin();
    else
    {
        // Find the first visible preset.
        for (size_t i = m_default_suppressed ? m_num_default_presets : 0; i < m_presets.size(); ++i)
            if (m_presets[i].is_visible)
            {
                idx = i;
                break;
            }
        // If the first visible preset was not found, return the 0th element, which is the default preset.
    }

    // 2) Select the new preset.
    if (m_idx_selected != idx || force)
    {
        this->select_preset(idx);
        return true;
    }

    return false;
}

bool PresetCollection::select_preset_by_name_strict(const std::string &name)
{
    // 1) Try to find the preset by its name.
    auto it = this->find_preset_internal(name);
    size_t idx = (size_t) -1;
    if (it != m_presets.end() && it->name == name && it->is_visible)
        // Preset found by its name.
        idx = it - m_presets.begin();
    // 2) Select the new preset.
    if (idx != (size_t) -1)
    {
        this->select_preset(idx);
        return true;
    }
    m_idx_selected = idx;
    return false;
}

// Merge one vendor's presets with the other vendor's presets, report duplicates.
std::vector<std::string> PresetCollection::merge_presets(PresetCollection &&other, const VendorMap &new_vendors)
{
    std::vector<std::string> duplicates;
    for (Preset &preset : other.m_presets)
    {
        if (preset.is_default || preset.is_external)
            continue;
        Preset key(m_type, preset.name);
        auto it = std::lower_bound(m_presets.begin() + m_num_default_presets, m_presets.end(), key);
        if (it == m_presets.end() || it->name != preset.name)
        {
            if (preset.vendor != nullptr)
            {
                // Re-assign a pointer to the vendor structure in the new PresetBundle.
                auto it = new_vendors.find(preset.vendor->id);
                assert(it != new_vendors.end());
                preset.vendor = &it->second;
            }
            m_presets.emplace(it, std::move(preset));
        }
        else
            duplicates.emplace_back(std::move(preset.name));
    }
    return duplicates;
}

void PresetCollection::update_vendor_ptrs_after_copy(const VendorMap &new_vendors)
{
    auto update = [&new_vendors](Preset &preset)
    {
        if (preset.vendor != nullptr)
        {
            assert(!preset.is_default && !preset.is_external);
            // Re-assign a pointer to the vendor structure in the new PresetBundle.
            auto it = new_vendors.find(preset.vendor->id);
            assert(it != new_vendors.end());
            preset.vendor = &it->second;
        }
    };

    for (Preset &preset : m_presets)
        update(preset);
    // update vendor for edited preset too
    update(m_edited_preset);
}

void PresetCollection::update_map_alias_to_profile_name()
{
    m_map_alias_to_profile_name.clear();
    for (const Preset &preset : m_presets)
        m_map_alias_to_profile_name.emplace_back(preset.alias, preset.name);
    std::sort(m_map_alias_to_profile_name.begin(), m_map_alias_to_profile_name.end(),
              [](auto &l, auto &r) { return l.first < r.first; });
}

void PresetCollection::update_map_system_profile_renamed()
{
    m_map_system_profile_renamed.clear();
    for (Preset &preset : m_presets)
        for (const std::string &renamed_from : preset.renamed_from)
        {
            const auto [it, success] = m_map_system_profile_renamed.insert(
                std::pair<std::string, std::string>(renamed_from, preset.name));
            if (!success)
                BOOST_LOG_TRIVIAL(error)
                    << boost::format(
                           "Preset name \"%1%\" was marked as renamed from \"%2%\", though preset name \"%3%\" was marked as renamed from \"%2%\" as well.") %
                           preset.name % renamed_from % it->second;
        }
}

std::string PresetCollection::name() const
{
    switch (this->type())
    {
    case Preset::TYPE_PRINT:
        return L("print");
    case Preset::TYPE_FILAMENT:
        return L("filament");
    case Preset::TYPE_PRINTER:
        return L("printer");
    default:
        return "invalid";
    }
}

std::string PresetCollection::section_name() const
{
    switch (this->type())
    {
    case Preset::TYPE_PRINT:
        return "print";
    case Preset::TYPE_FILAMENT:
        return "filament";
    case Preset::TYPE_PRINTER:
        return "printer";
    default:
        return "invalid";
    }
}

// Used for validating the "inherits" flag when importing user's config bundles.
// Returns names of all system presets including the former names of these presets.
std::vector<std::string> PresetCollection::system_preset_names() const
{
    size_t num = 0;
    for (const Preset &preset : m_presets)
        if (preset.is_system)
            ++num;
    std::vector<std::string> out;
    out.reserve(num);
    for (const Preset &preset : m_presets)
        if (preset.is_system)
        {
            out.emplace_back(preset.name);
            out.insert(out.end(), preset.renamed_from.begin(), preset.renamed_from.end());
        }
    std::sort(out.begin(), out.end());
    return out;
}

// Generate a file path from a profile name. Add the ".ini" suffix if it is missing.
std::string PresetCollection::path_from_name(const std::string &new_name) const
{
    std::string file_name = boost::iends_with(new_name, ".ini") ? new_name : (new_name + ".ini");
    return (boost::filesystem::path(m_dir_path) / file_name).make_preferred().string();
}

const Preset &PrinterPresetCollection::default_preset_for(const DynamicPrintConfig &config) const
{
    const ConfigOptionEnumGeneric *opt_printer_technology = config.opt<ConfigOptionEnumGeneric>("printer_technology");
    return this->default_preset((opt_printer_technology == nullptr || opt_printer_technology->value == ptFFF) ? 0 : 1);
}

const Preset *PrinterPresetCollection::find_system_preset_by_model_and_variant(const std::string &model_id,
                                                                               const std::string &variant) const
{
    if (model_id.empty())
    {
        return nullptr;
    }

    const auto it = std::find_if(cbegin(), cend(),
                                 [&](const Preset &preset)
                                 {
                                     if (!preset.is_system || preset.config.opt_string("printer_model") != model_id)
                                         return false;
                                     if (variant.empty())
                                         return true;
                                     return preset.config.opt_string("printer_variant") == variant;
                                 });

    return it != cend() ? &*it : nullptr;
}

bool PrinterPresetCollection::only_default_printers() const
{
    for (const auto &printer : get_presets())
    {
        if (!printer.is_default)
            return false;
    }
    return true;
}
// -------------------------
// ***  PhysicalPrinter  ***
// -------------------------

std::string PhysicalPrinter::separator()
{
    return " * ";
}

static std::vector<std::string> s_PhysicalPrinter_opts{
    "preset_name", // temporary option to compatibility with older Slicer
    "preset_names", "printer_technology", "host_type", "print_host", "print_host_webui", "printhost_apikey",
    "printhost_cafile", "printhost_port", "printhost_authorization_type",
    // HTTP digest authentization (RFC 2617)
    "printhost_user", "printhost_password", "printhost_ssl_ignore_revoke"};

const std::vector<std::string> &PhysicalPrinter::printer_options()
{
    return s_PhysicalPrinter_opts;
}

static constexpr auto legacy_print_host_options = {
    "print_host",
    "printhost_apikey",
    "printhost_cafile",
};

std::vector<std::string> PhysicalPrinter::presets_with_print_host_information(
    const PrinterPresetCollection &printer_presets)
{
    std::vector<std::string> presets;
    for (const Preset &preset : printer_presets)
        if (has_print_host_information(preset.config))
            presets.emplace_back(preset.name);

    return presets;
}

bool PhysicalPrinter::has_print_host_information(const DynamicPrintConfig &config)
{
    for (const char *opt : legacy_print_host_options)
        if (!config.opt_string(opt).empty())
            return true;

    return false;
}

// Only the Klipper host type serves its web interface apart from Moonraker, so a web interface address
// left over from a host-type switch never redirects another host type's Printer tab.
std::string PhysicalPrinter::web_interface_host(const DynamicPrintConfig &config)
{
    const auto *host_type = config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    if (host_type != nullptr && host_type->value == htMoonraker)
    {
        const std::string webui = config.opt_string("print_host_webui");
        if (!webui.empty())
            return webui;
    }
    return config.opt_string("print_host");
}

DynamicPrintConfig PhysicalPrinter::with_stored_credentials(
    const DynamicPrintConfig &config, const std::function<bool(std::string &, std::string &)> &load)
{
    // The printer's own config keeps "stored", so nothing that saves or exports it writes the password
    DynamicPrintConfig request = config;
    if (config.opt_string("printhost_password") != "stored")
        return request;
    std::string username;
    std::string password;
    if (load(username, password))
    {
        if (!username.empty())
            request.opt_string("printhost_user") = username;
        if (!password.empty())
            request.opt_string("printhost_password") = password;
    }
    else
    {
        // This request goes without credentials; the next one reads the store again
        request.opt_string("printhost_user") = std::string();
        request.opt_string("printhost_password") = std::string();
    }
    return request;
}

const std::set<std::string> &PhysicalPrinter::get_preset_names() const
{
    return preset_names;
}

bool PhysicalPrinter::has_empty_config() const
{
    return config.opt_string("print_host").empty() && config.opt_string("print_host_webui").empty() &&
           config.opt_string("printhost_apikey").empty() && config.opt_string("printhost_cafile").empty() &&
           config.opt_string("printhost_port").empty() && config.opt_string("printhost_user").empty() &&
           config.opt_string("printhost_password").empty();
}

// temporary workaround for compatibility with older Slicer
static void update_preset_name_option(const std::set<std::string> &preset_names, DynamicPrintConfig &config)
{
    std::string name;
    for (auto el : preset_names)
        name += el + ";";
    name.pop_back();
    config.set_key_value("preset_name", new ConfigOptionString(name));
}

void PhysicalPrinter::update_preset_names_in_config()
{
    if (!preset_names.empty())
    {
        std::vector<std::string> &values = config.option<ConfigOptionStrings>("preset_names")->values;
        values.clear();
        for (const std::string &preset : preset_names)
            values.push_back(preset);

        // temporary workaround for compatibility with older Slicer
        update_preset_name_option(preset_names, config);
    }
}

void PhysicalPrinter::save(const std::string &file_name_from, const std::string &file_name_to)
{
    // rename the file
    boost::nowide::rename(file_name_from.data(), file_name_to.data());
    this->file = file_name_to;
    // save configuration
    this->config.save(this->file);
}

void PhysicalPrinter::update_from_preset(const Preset &preset)
{
    config.apply_only(preset.config, printer_options(), true);
    // add preset names to the options list
    preset_names.emplace(preset.name);
    update_preset_names_in_config();
}

void PhysicalPrinter::update_from_config(const DynamicPrintConfig &new_config)
{
    config.apply_only(new_config, printer_options(), false);

    const std::vector<std::string> &values = config.option<ConfigOptionStrings>("preset_names")->values;

    if (values.empty())
        preset_names.clear();
    else
    {
        for (const std::string &val : values)
            preset_names.emplace(val);
        // temporary workaround for compatibility with older Slicer
        update_preset_name_option(preset_names, config);
    }
}

void PhysicalPrinter::reset_presets()
{
    return preset_names.clear();
}

bool PhysicalPrinter::add_preset(const std::string &preset_name)
{
    return preset_names.emplace(preset_name).second;
}

bool PhysicalPrinter::delete_preset(const std::string &preset_name)
{
    return preset_names.erase(preset_name) > 0;
}

PhysicalPrinter::PhysicalPrinter(const std::string &name, const DynamicPrintConfig &default_config)
    : name(name), config(default_config)
{
    update_from_config(config);
}

PhysicalPrinter::PhysicalPrinter(const std::string &name, const DynamicPrintConfig &default_config,
                                 const Preset &preset)
    : name(name), config(default_config)
{
    update_from_preset(preset);
}

void PhysicalPrinter::set_name(const std::string &name)
{
    this->name = name;
}

std::string PhysicalPrinter::get_full_name(const std::string &preset_name) const
{
    return name + separator() + preset_name;
}

std::string PhysicalPrinter::get_short_name(std::string full_name)
{
    int pos = full_name.find(separator());
    if (pos > 0)
        boost::erase_tail(full_name, full_name.length() - pos);
    return full_name;
}

std::string PhysicalPrinter::get_preset_name(std::string name)
{
    int pos = name.find(separator());
    boost::erase_head(name, pos + 3);
    return Preset::remove_suffix_modified(name);
}

// -----------------------------------
// ***  PhysicalPrinterCollection  ***
// -----------------------------------

PhysicalPrinterCollection::PhysicalPrinterCollection(const std::vector<std::string> &keys, PresetBundle *preset_bundle)
    : m_preset_bundle_owner(preset_bundle)
{
    // Default config for a physical printer containing all key/value pairs of PhysicalPrinter::printer_options().
    for (const std::string &key : keys)
    {
        const ConfigOptionDef *opt = print_config_def.get(key);
        assert(opt);
        assert(opt->default_value);
        m_default_config.set_key_value(key, opt->default_value->clone());
    }
}

static void update_preset_names_if_were_renamed(std::set<std::string> &preset_names,
                                                const PrinterPresetCollection &printer_presets)
{
    std::set<std::string> new_names;

    bool was_renamed{false};
    for (const std::string &preset_name : preset_names)
    {
        const Preset *preset = printer_presets.find_preset(preset_name);
        if (preset)
            new_names.emplace(preset_name);
        else
        {
            if (const std::string *new_name = printer_presets.get_preset_name_renamed(preset_name))
            {
                BOOST_LOG_TRIVIAL(warning)
                    << "Printer preset present " << preset_name << "was renamed to: " << *new_name << std::endl;
                new_names.emplace(*new_name);
                was_renamed = true;
            }
        }
    }

    if (was_renamed)
        preset_names = new_names;
}

// Load all printers found in dir_path.
// Throws an exception on error.
void PhysicalPrinterCollection::load_printers(const std::string &dir_path, const std::string &subdir,
                                              PresetsConfigSubstitutions &substitutions,
                                              ForwardCompatibilitySubstitutionRule substitution_rule)
{
    // Don't use boost::filesystem::canonical() on Windows, it is broken in regard to reparse points,
    // Fix for preset modification issue
    boost::filesystem::path dir =
        boost::filesystem::absolute(boost::filesystem::path(dir_path) / subdir).make_preferred();
    m_dir_path = dir.string();
    std::string errors_cummulative;
    // Store the loaded printers into a new vector, otherwise the binary search for already existing presets would be broken.
    std::deque<PhysicalPrinter> printers_loaded;
    for (auto &dir_entry : boost::filesystem::directory_iterator(dir))
        if (Luminary::is_ini_file(dir_entry))
        {
            std::string name = dir_entry.path().filename().string();
            // Remove the .ini suffix.
            name.erase(name.size() - 4);
            if (PhysicalPrinter *found_printer = this->find_printer(name, false))
            {
                // This happens when there's is a preset (most likely legacy one) with the same name as a system preset
                // that's already been loaded from a bundle.
                BOOST_LOG_TRIVIAL(warning) << "Printer already present, not loading: " << name;

                // But some of used printer_preset might have been renamed.
                // Check it and replace with new name(s) if it's needed
                update_preset_names_if_were_renamed(found_printer->preset_names, m_preset_bundle_owner->printers);

                continue;
            }
            try
            {
                PhysicalPrinter printer(name, this->default_config());
                printer.file = dir_entry.path().string();
                // Load the preset file, apply preset values on top of defaults.
                try
                {
                    DynamicPrintConfig config;
                    ConfigSubstitutions config_substitutions = config.load_from_ini(printer.file, substitution_rule);
                    if (!config_substitutions.empty())
                        substitutions.push_back({name, Preset::TYPE_PHYSICAL_PRINTER,
                                                 PresetConfigSubstitutions::Source::UserFile, printer.file,
                                                 std::move(config_substitutions)});
                    printer.update_from_config(config);
                    printer.loaded = true;
                    // Some of used printer_preset might have been renamed.
                    // Check it and replace with new name(s) if it's needed
                    update_preset_names_if_were_renamed(printer.preset_names, m_preset_bundle_owner->printers);
                }
                catch (const std::ifstream::failure &err)
                {
                    throw Luminary::RuntimeError(std::string("The selected preset cannot be loaded: ") + printer.file +
                                                 "\n\tReason: " + err.what());
                }
                catch (const std::runtime_error &err)
                {
                    throw Luminary::RuntimeError(std::string("Failed loading the preset file: ") + printer.file +
                                                 "\n\tReason: " + err.what());
                }
                printers_loaded.emplace_back(printer);
            }
            catch (const std::runtime_error &err)
            {
                errors_cummulative += err.what();
                errors_cummulative += "\n";
            }
        }
    m_printers.insert(m_printers.end(), std::make_move_iterator(printers_loaded.begin()),
                      std::make_move_iterator(printers_loaded.end()));
    std::sort(m_printers.begin(), m_printers.end());
    if (!errors_cummulative.empty())
        throw Luminary::RuntimeError(errors_cummulative);
}

void PhysicalPrinterCollection::load_printer(const std::string &path, const std::string &name,
                                             DynamicPrintConfig &&config, bool select, bool save /* = false*/)
{
    auto it = this->find_printer_internal(name);
    if (it == m_printers.end() || it->name != name)
    {
        // The preset was not found. Create a new preset.
        it = m_printers.emplace(it, PhysicalPrinter(name, config));
    }

    it->file = path;
    it->config = std::move(config);
    it->loaded = true;
    // Some of used printer_preset might have been renamed.
    // Check it and replace with new name(s) if it's needed
    update_preset_names_if_were_renamed(it->preset_names, m_preset_bundle_owner->printers);
    if (select)
        this->select_printer(*it);

    if (save)
        it->save();
}

// if there is saved user presets, contains information about "Print Host upload",
// Create default printers with this presets
// Note! "Print Host upload" options will be cleared after physical printer creations
void PhysicalPrinterCollection::load_printers_from_presets(PrinterPresetCollection &printer_presets)
{
    int cnt = 0;
    for (Preset &preset : printer_presets)
    {
        DynamicPrintConfig &config = preset.config;
        for (const char *option : legacy_print_host_options)
        {
            if (!config.opt_string(option).empty())
            {
                // check if printer with those "Print Host upload" options already exist
                PhysicalPrinter *existed_printer = find_printer_with_same_config(config);
                if (existed_printer)
                    // just add preset for this printer
                    existed_printer->add_preset(preset.name);
                else
                {
                    std::string new_printer_name = (boost::format("Printer %1%") % ++cnt).str();
                    while (find_printer(new_printer_name))
                        new_printer_name = (boost::format("Printer %1%") % ++cnt).str();

                    // create new printer from this preset
                    PhysicalPrinter printer(new_printer_name, this->default_config(), preset);
                    printer.loaded = true;
                    save_printer(printer);
                }

                // erase "Print Host upload" information from the preset
                for (const char *opt : legacy_print_host_options)
                    config.opt_string(opt).clear();
                // save changes for preset
                preset.save();

                // update those changes for edited preset if it's equal to the preset
                Preset &edited = printer_presets.get_edited_preset();
                if (preset.name == edited.name)
                {
                    for (const char *opt : legacy_print_host_options)
                        edited.config.opt_string(opt).clear();
                }

                break;
            }
        }
    }
}

PhysicalPrinter *PhysicalPrinterCollection::find_printer(const std::string &name, bool case_sensitive_search)
{
    auto it = this->find_printer_internal(name, case_sensitive_search);

    // Ensure that a temporary copy is returned if the preset found is currently selected.
    auto is_equal_name = [name, case_sensitive_search](const std::string &in_name)
    {
        if (case_sensitive_search)
            return in_name == name;
        return boost::to_lower_copy<std::string>(in_name) == boost::to_lower_copy<std::string>(name);
    };

    if (it == m_printers.end() || !is_equal_name(it->name))
        return nullptr;
    return &this->printer(it - m_printers.begin());
}

std::deque<PhysicalPrinter>::iterator PhysicalPrinterCollection::find_printer_internal(
    const std::string &name, bool case_sensitive_search /* = true*/)
{
    if (case_sensitive_search)
        return Luminary::lower_bound_by_predicate(m_printers.begin(), m_printers.end(),
                                                  [&name](const auto &l) { return l.name < name; });

    std::string low_name = boost::to_lower_copy<std::string>(name);

    size_t i = 0;
    for (const PhysicalPrinter &printer : m_printers)
    {
        if (boost::to_lower_copy<std::string>(printer.name) == low_name)
            break;
        i++;
    }
    if (i == m_printers.size())
        return m_printers.end();

    return m_printers.begin() + i;
}

PhysicalPrinter *PhysicalPrinterCollection::find_printer_with_same_config(const DynamicPrintConfig &config)
{
    for (const PhysicalPrinter &printer : *this)
    {
        bool is_equal = true;
        for (const char *opt : legacy_print_host_options)
            if (is_equal && printer.config.opt_string(opt) != config.opt_string(opt))
                is_equal = false;

        if (is_equal)
            return find_printer(printer.name);
    }
    return nullptr;
}

// Generate a file path from a profile name. Add the ".ini" suffix if it is missing.
std::string PhysicalPrinterCollection::path_from_name(const std::string &new_name) const
{
    std::string file_name = boost::iends_with(new_name, ".ini") ? new_name : (new_name + ".ini");
    return (boost::filesystem::path(m_dir_path) / file_name).make_preferred().string();
}

void PhysicalPrinterCollection::save_printer(PhysicalPrinter &edited_printer, const std::string &renamed_from /* = ""*/)
{
    // controll and update preset_names in edited_printer config
    edited_printer.update_preset_names_in_config();

    std::string name = renamed_from.empty() ? edited_printer.name : renamed_from;
    // 1) Find the printer with a new_name or create a new one,
    // initialize it with the edited config.
    auto it = this->find_printer_internal(name);
    if (it != m_printers.end() && it->name == name)
    {
        // Printer with the same name found.
        // Overwriting an existing preset. A printer of this collection passed as its own edit is
        // already stored: moving its config onto itself would empty it.
        if (&*it != &edited_printer)
        {
            it->config = std::move(edited_printer.config);
            it->name = edited_printer.name;
            it->preset_names = edited_printer.preset_names;
        }
        // sort printers and get new it
        std::sort(m_printers.begin(), m_printers.end());
        it = this->find_printer_internal(edited_printer.name);
    }
    else
    {
        // Creating a new printer.
        it = m_printers.emplace(it, edited_printer);
    }
    assert(it != m_printers.end());

    // 2) Save printer
    PhysicalPrinter &printer = *it;
    if (printer.file.empty())
        printer.file = this->path_from_name(printer.name);

    if (printer.file == this->path_from_name(printer.name))
        printer.save();
    else
        // if printer was renamed, we should rename a file and than save the config
        printer.save(printer.file, this->path_from_name(printer.name));

    // update idx_selected
    m_idx_selected = it - m_printers.begin();
}

bool PhysicalPrinterCollection::delete_printer(const std::string &name)
{
    auto it = this->find_printer_internal(name);
    if (it == m_printers.end())
        return false;

    const PhysicalPrinter &printer = *it;
    // Erase the preset file.
    boost::nowide::remove(printer.file.c_str());
    m_printers.erase(it);
    return true;
}

bool PhysicalPrinterCollection::delete_selected_printer()
{
    if (!has_selection())
        return false;
    const PhysicalPrinter &printer = this->get_selected_printer();

    // Erase the preset file.
    boost::nowide::remove(printer.file.c_str());
    // Remove the preset from the list.
    m_printers.erase(m_printers.begin() + m_idx_selected);
    // unselect all printers
    unselect_printer();

    return true;
}

bool PhysicalPrinterCollection::delete_preset_from_printers(const std::string &preset_name)
{
    std::vector<std::string> printers_for_delete;
    for (PhysicalPrinter &printer : m_printers)
    {
        if (printer.preset_names.size() == 1 && *printer.preset_names.begin() == preset_name)
            printers_for_delete.emplace_back(printer.name);
        else if (printer.delete_preset(preset_name))
        {
            // Saved where it is: save_printer() stores an edited copy into the collection
            printer.update_preset_names_in_config();
            printer.save();
        }
    }

    if (!printers_for_delete.empty())
        for (const std::string &printer_name : printers_for_delete)
            delete_printer(printer_name);

    unselect_printer();
    return true;
}

void PhysicalPrinterCollection::rename_preset_in_printers(const std::string &old_preset_name,
                                                          const std::string &new_preset_name)
{
    for (PhysicalPrinter &printer : m_printers)
        if (printer.delete_preset(old_preset_name))
        {
            printer.add_preset(new_preset_name);
            printer.update_preset_names_in_config();
            printer.save();
        }
}

// Get list of printers which have more than one preset and "preset_names" preset is one of them
std::vector<std::string> PhysicalPrinterCollection::get_printers_with_preset(const std::string &preset_name,
                                                                             bool respect_only_preset /*= true*/)
{
    std::vector<std::string> printers;

    for (auto printer : m_printers)
    {
        if (!respect_only_preset && printer.preset_names.size() == 1)
            continue;
        if (printer.preset_names.find(preset_name) != printer.preset_names.end())
            printers.emplace_back(printer.name);
    }

    return printers;
}

// Get list of printers which has only "preset_names" preset
std::vector<std::string> PhysicalPrinterCollection::get_printers_with_only_preset(const std::string &preset_name)
{
    std::vector<std::string> printers;

    for (const PhysicalPrinter &printer : m_printers)
        if (printer.preset_names.size() == 1 && *printer.preset_names.begin() == preset_name)
            printers.emplace_back(printer.name);

    return printers;
}

std::string PhysicalPrinterCollection::get_selected_full_printer_name() const
{
    return (m_idx_selected == size_t(-1)) ? std::string()
                                          : this->get_selected_printer().get_full_name(m_selected_preset);
}

void PhysicalPrinterCollection::select_printer(const std::string &full_name)
{
    std::string printer_name = PhysicalPrinter::get_short_name(full_name);
    auto it = this->find_printer_internal(printer_name);
    if (it == m_printers.end())
    {
        unselect_printer();
        return;
    }

    // update idx_selected
    m_idx_selected = it - m_printers.begin();

    // update name of the currently selected preset
    if (printer_name == full_name)
        // use first preset in the list
        m_selected_preset = *it->preset_names.begin();
    else
        m_selected_preset = it->get_preset_name(full_name);

    // Check if selected preset wasn't renamed and replace it with new name
    if (const std::string *new_name = m_preset_bundle_owner->printers.get_preset_name_renamed(m_selected_preset))
        m_selected_preset = *new_name;
}

void PhysicalPrinterCollection::select_printer(const std::string &printer_name, const std::string &preset_name)
{
    if (preset_name.empty())
        return select_printer(printer_name);
    return select_printer(printer_name + PhysicalPrinter::separator() + preset_name);
}

void PhysicalPrinterCollection::select_printer(const PhysicalPrinter &printer)
{
    return select_printer(printer.name);
}

bool PhysicalPrinterCollection::has_selection() const
{
    return m_idx_selected != size_t(-1);
}

void PhysicalPrinterCollection::unselect_printer()
{
    m_idx_selected = size_t(-1);
    m_selected_preset.clear();
}

bool PhysicalPrinterCollection::is_selected(PhysicalPrinterCollection::ConstIterator it,
                                            const std::string &preset_name) const
{
    return m_idx_selected == size_t(it - m_printers.begin()) && m_selected_preset == preset_name;
}

ExtruderFilaments::ExtruderFilaments(PresetCollection *filaments_collection, size_t extruder_id,
                                     std::string selected_name /* = std::string()*/)
    : m_filaments(filaments_collection), m_extruder_id(extruder_id)
{
    const std::deque<Preset> &presets = m_filaments->get_presets();
    for (size_t id = 0; id < presets.size(); id++)
        m_extr_filaments.emplace_back(&(presets[id]));

    select_filament(selected_name.empty() ? m_filaments->get_selected_preset_name() : selected_name);
}

const std::string &ExtruderFilaments::get_preset_name_by_alias(const std::string &alias) const
{
    const auto &aliases_map = m_filaments->map_alias_to_profile_name();
    for (
        // Find the 1st profile name with the alias.
        auto it = Luminary::lower_bound_by_predicate(aliases_map.begin(), aliases_map.end(),
                                                     [&alias](auto &l) { return l.first < alias; });
        // Continue over all profile names with the same alias.
        it != aliases_map.end() && it->first == alias; ++it)
        if (auto it_filament = find_filament_internal(it->second);
            it_filament != m_extr_filaments.end() && it_filament->preset->name == it->second &&
            it_filament->preset->is_visible &&
            (it_filament->is_compatible || size_t(it_filament - m_extr_filaments.begin()) == m_idx_selected))
            return it_filament->preset->name;
    return alias;
}

void ExtruderFilaments::select_filament(size_t idx)
{
    assert(idx == size_t(-1) || idx < m_extr_filaments.size());
    // Check idx befor saving it's value to m_idx_selected.
    // Invalidate m_idx_selected, if idx is out of range m_extr_filaments
    m_idx_selected = (idx == size_t(-1) || idx < m_extr_filaments.size()) ? idx : size_t(-1);
}

bool ExtruderFilaments::select_filament(const std::string &name_w_suffix, bool force /*= false*/)
{
    std::string name = Preset::remove_suffix_modified(name_w_suffix);
    // 1) Try to find the preset by its name.
    auto it = this->find_filament_internal(name);
    size_t idx = 0;
    if (it != m_extr_filaments.end() && it->preset->name == name && it->preset->is_visible)
        // Preset found by its name and it is visible.
        idx = it - m_extr_filaments.begin();
    else
    {
        // Find the first visible preset.
        for (size_t i = 0; i < m_extr_filaments.size(); ++i)
            if (m_extr_filaments[i].preset->is_visible /* && m_extr_filaments[i].is_compatible*/)
            {
                idx = i;
                break;
            }
        // If the first visible preset was not found, return the 0th element, which is the default preset.
    }
    // 2) Select the new preset.
    if (m_idx_selected != idx || force)
    {
        this->select_filament(idx);
        return true;
    }

    return false;
}

size_t ExtruderFilaments::update_compatible_internal(const PresetWithVendorProfile &active_printer,
                                                     const PresetWithVendorProfile *active_print,
                                                     PresetSelectCompatibleType unselect_if_incompatible)
{
    DynamicPrintConfig config;
    config.set_key_value("printer_preset", new ConfigOptionString(active_printer.preset.name));
    const ConfigOption *opt = active_printer.preset.config.option("nozzle_diameter");
    if (opt)
        config.set_key_value("num_extruders",
                             new ConfigOptionInt((int) static_cast<const ConfigOptionFloats *>(opt)->values.size()));

    // Adjust printer preset config to the first extruder from m_extruder_id
    Preset printer_preset_adjusted = active_printer.preset;
    if (m_extruder_id > 0 && !printer_preset_adjusted.config.opt_bool("single_extruder_multi_material"))
    {
        DynamicPrintConfig &active_printer_config = printer_preset_adjusted.config;
        for (const std::string &key : print_config_def.extruder_option_keys())
        {
            if (key == "default_filament_profile")
                continue; // Ignore this field, because this parameter is not related to the extruder but to whole printer.
            auto *opt = active_printer_config.option(key, false);
            if (opt != nullptr && opt->is_vector())
                static_cast<ConfigOptionVectorBase *>(opt)->set_at(opt, 0, m_extruder_id);
        }
    }
    PresetWithVendorProfile active_printer_adjusted(printer_preset_adjusted, active_printer.vendor);

    size_t num_default_presets = m_filaments->num_default_presets();
    for (size_t idx_preset = num_default_presets; idx_preset < m_extr_filaments.size(); ++idx_preset)
    {
        const bool is_selected = idx_preset == m_idx_selected;
        const Preset *preset = m_extr_filaments[idx_preset].preset;
        Filament &extr_filament = m_extr_filaments[idx_preset];

        const PresetWithVendorProfile this_preset_with_vendor_profile = m_filaments->get_preset_with_vendor_profile(
            *preset);
        bool was_compatible = extr_filament.is_compatible;
        extr_filament.is_compatible = is_compatible_with_printer(this_preset_with_vendor_profile,
                                                                 active_printer_adjusted, &config);
        if (active_print != nullptr)
            extr_filament.is_compatible &= is_compatible_with_print(this_preset_with_vendor_profile, *active_print,
                                                                    active_printer_adjusted);
        if (!extr_filament.is_compatible && is_selected &&
            (unselect_if_incompatible == PresetSelectCompatibleType::Always ||
             (unselect_if_incompatible == PresetSelectCompatibleType::OnlyIfWasCompatible && was_compatible)))
            m_idx_selected = size_t(-1);
    }

    return m_idx_selected;
}

std::vector<const PresetConfigSubstitutions *> substituted_profile_files(const PresetsConfigSubstitutions &substitutions)
{
    std::vector<const PresetConfigSubstitutions *> files;
    for (const PresetConfigSubstitutions &entry : substitutions)
    {
        if (entry.preset_source != PresetConfigSubstitutions::Source::UserFile || entry.preset_file.empty())
            continue;
        // A file named twice is taken at its first entry
        const bool taken = std::any_of(files.begin(), files.end(), [&entry](const PresetConfigSubstitutions *file)
                                       { return file->preset_file == entry.preset_file; });
        if (!taken)
            files.push_back(&entry);
    }
    return files;
}

namespace
{

// A refused replace is tried again 20 ms later, 25 tries at most: about 0.75 s on the default timer, on which a wait
// of 20 ms lasts two ticks
constexpr int profile_replace_tries = 25;
constexpr std::chrono::milliseconds profile_replace_wait{20};

// The new file's name beside the profile file is drawn this many times at most
constexpr int profile_new_name_draws = 8;

// A text read on Windows ends at this byte
constexpr char text_end_byte = '\x1A';

struct FileCloser
{
    void operator()(FILE *file) const { std::fclose(file); }
};
using FileHandle = std::unique_ptr<FILE, FileCloser>;

const char *profile_rewrite_name(ProfileRewrite outcome)
{
    switch (outcome)
    {
    case ProfileRewrite::Written:
        return "Written";
    case ProfileRewrite::Clean:
        return "Clean";
    case ProfileRewrite::Unreadable:
        return "Unreadable";
    case ProfileRewrite::Changed:
        return "Changed";
    case ProfileRewrite::NotWritten:
        return "NotWritten";
    case ProfileRewrite::Unstable:
        return "Unstable";
    case ProfileRewrite::NotReplaced:
        return "NotReplaced";
    }
    return "unknown";
}

const char *profile_store_name(ProfileStore outcome)
{
    switch (outcome)
    {
    case ProfileStore::Stored:
        return "Stored";
    case ProfileStore::NameRefused:
        return "NameRefused";
    case ProfileStore::NotWritten:
        return "NotWritten";
    case ProfileStore::NotReplaced:
        return "NotReplaced";
    }
    return "unknown";
}

// A reason from an error: its number, and the system's message after it when that is plain ASCII. A Windows that holds
// no US English messages gives them in its own code page, which is not UTF-8, so the number stands alone there.
std::string error_reason(const std::error_code &error)
{
    std::string reason = "error " + std::to_string(error.value());
    const std::string message = error.message();
    const bool plain =
        std::all_of(message.begin(), message.end(), [](char c)
                    { return static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) <= 0x7E; });
    if (!message.empty() && plain)
        reason += ": " + message;
    return reason;
}

// Reads a file's bytes through the C runtime in binary. The read is whole when the stream ends with its end flag set
// and its error flag clear, and as many bytes were read as the file holds. A stream of the C++ library never reports
// a failed read on Windows, and a text read there ends at a byte 0x1A without an error.
bool read_whole_file(const std::string &path, std::string &bytes, std::string &reason)
{
    bytes.clear();
    FileHandle file(boost::nowide::fopen(path.c_str(), "rb"));
    if (!file)
    {
        const int error = errno;
        reason = error_reason(std::error_code(error, std::generic_category()));
        return false;
    }
    std::vector<char> buffer(65536);
    while (true)
    {
        const size_t read = std::fread(buffer.data(), 1, buffer.size(), file.get());
        if (read == 0)
            break;
        bytes.append(buffer.data(), read);
    }
    const bool at_end = std::feof(file.get()) != 0;
    const bool failed = std::ferror(file.get()) != 0;
    file.reset();
    boost::system::error_code ec;
    const boost::uintmax_t size = boost::filesystem::file_size(path, ec);
    if (!at_end || failed || ec || size != bytes.size())
    {
        reason = "the file was not read whole";
        return false;
    }
    return true;
}

// Moves the new file over the old one with one rename, which replaces the old file whole or leaves it as it was and
// never moves it aside. Every refusal of the class "permission denied" is tried again, whatever its cause; another
// handle on either file, a scanner's among them, is one cause.
std::error_code replace_profile_file(const std::string &from, const std::string &to)
{
    boost::system::error_code ec;
    for (int tries = 1;; ++tries)
    {
        boost::filesystem::rename(from, to, ec);
        if (!ec || ec != boost::system::errc::permission_denied || tries == profile_replace_tries)
            break;
        DBG_COUNT_LOAD("PROFILE_FILE_REPLACE_WAITED");
        std::this_thread::sleep_for(profile_replace_wait);
    }
    // The system's error is passed on in the system category, so its sentence is the system's own
    if (ec && ec.category() == boost::system::system_category())
        return std::error_code(ec.value(), std::system_category());
    // Read as const, the error code has one conversion to std::error_code
    const boost::system::error_code &last = ec;
    return last;
}

bool substitution_is_complete(const ConfigSubstitution &substitution)
{
    return substitution.opt_def != nullptr && substitution.new_value != nullptr;
}

// The same key, the same loaded text and the same substitute as serialized
bool same_substitution(const ConfigSubstitution &a, const ConfigSubstitution &b)
{
    return a.opt_def->opt_key == b.opt_def->opt_key && a.old_value == b.old_value &&
           a.new_value->serialize() == b.new_value->serialize();
}

// Whether the configuration holds every listed key with the text that the key's last listed substitute serializes to
bool holds_listed_substitutes(const DynamicPrintConfig &config, const ConfigSubstitutions &listed)
{
    for (const ConfigSubstitution &substitution : listed)
    {
        const std::string &key = substitution.opt_def->opt_key;
        const auto last = std::find_if(listed.rbegin(), listed.rend(), [&key](const ConfigSubstitution &other)
                                       { return other.opt_def->opt_key == key; });
        const ConfigOption *option = config.option(key);
        if (option == nullptr || option->serialize() != last->new_value->serialize())
            return false;
    }
    return true;
}

bool configs_alike(const DynamicPrintConfig &config, const DynamicPrintConfig &again, std::string &first_key);

// Whether the new file's text loads to the configuration it was saved from, key for key; otherwise the first key that
// does not, or none when the text does not load
bool loads_back_alike(const std::string &text, const DynamicPrintConfig &config, std::string &first_key)
{
    first_key.clear();
    DynamicPrintConfig again;
    ConfigSubstitutions substituted;
    try
    {
        ptree tree;
        std::istringstream in(text);
        boost::property_tree::read_ini(in, tree);
        substituted = again.load(tree, ForwardCompatibilitySubstitutionRule::Enable);
    }
    catch (...)
    {
        return false;
    }
    if (!substituted.empty())
    {
        if (substituted.front().opt_def != nullptr)
            first_key = substituted.front().opt_def->opt_key;
        return false;
    }
    return configs_alike(config, again, first_key);
}

// Whether the two configurations hold the same keys, each with the same text; otherwise the first key that differs
bool configs_alike(const DynamicPrintConfig &config, const DynamicPrintConfig &again, std::string &first_key)
{
    first_key.clear();
    t_config_option_keys keys = config.keys();
    t_config_option_keys again_keys = again.keys();
    std::sort(keys.begin(), keys.end());
    std::sort(again_keys.begin(), again_keys.end());
    if (keys != again_keys)
    {
        t_config_option_keys differing;
        std::set_symmetric_difference(keys.begin(), keys.end(), again_keys.begin(), again_keys.end(),
                                      std::back_inserter(differing));
        if (!differing.empty())
            first_key = differing.front();
        return false;
    }
    for (const std::string &key : keys)
        if (config.opt_serialize(key) != again.opt_serialize(key))
        {
            first_key = key;
            return false;
        }
    return true;
}

// Writes `bytes` to a new file beside `path`: under a name of its own that no load reads, through the C runtime in
// `open_mode`, flushed to the disk before it is closed, then on Linux and macOS given the old file's mode when there
// is an old file, then read back whole into `written`. new_file is set when the name is drawn. On a failure the reason
// is a fixed phrase, and the error is that of the C runtime call that failed; a failure that is no call's carries none.
bool write_new_file_beside(const std::string &path, const std::string &bytes, const char *open_mode,
                           std::string &new_file, std::string &written, std::string &reason, std::error_code &error)
{
    namespace fs = boost::filesystem;
    boost::system::error_code ec;

    std::string name;
    for (int draw = 0; draw < profile_new_name_draws && name.empty(); ++draw)
    {
        std::string candidate = path + "." + fs::unique_path("%%%%%%%%%%%%").string() + ".rewrite";
        if (fs::symlink_status(candidate, ec).type() == fs::file_not_found)
            name = std::move(candidate);
    }
    if (name.empty())
    {
        reason = "no free name for the new file";
        return false;
    }
    new_file = name;

    // With the error of the first call that fails
    clear_c_runtime_error();
    FILE *file = boost::nowide::fopen(new_file.c_str(), open_mode);
    if (file == nullptr)
    {
        error = c_runtime_error();
        reason = "the new file could not be written";
        return false;
    }
    clear_c_runtime_error();
    const bool all_written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    if (!all_written)
        error = c_runtime_error();
    // On the disk before the file takes the profile's name, so a power loss never leaves the name on unwritten data
    bool flushed = false;
    if (all_written)
    {
        clear_c_runtime_error();
#ifdef _WIN32
        flushed = std::fflush(file) == 0 && _commit(_fileno(file)) == 0;
#else
        flushed = std::fflush(file) == 0 && fsync(fileno(file)) == 0;
#endif
        if (!flushed)
            error = c_runtime_error();
    }
    clear_c_runtime_error();
    const bool closed = std::fclose(file) == 0;
    if (!closed && all_written && flushed)
        error = c_runtime_error();
    if (!all_written || !flushed || !closed)
    {
        reason = "the new file could not be written";
        return false;
    }

#ifndef _WIN32
    // The old file's mode, set straight after the write; until it is set the new file has the creation mask's mode,
    // for the length of the write
    const fs::file_status old_status = fs::status(path, ec);
    if (old_status.type() != fs::file_not_found)
    {
        const fs::perms old_mode = old_status.permissions() & fs::perms_mask;
        bool kept = !ec;
        if (kept)
        {
            fs::permissions(new_file, old_mode, ec);
            kept = !ec;
        }
        if (kept)
        {
            const fs::perms new_mode = fs::status(new_file, ec).permissions() & fs::perms_mask;
            kept = !ec && new_mode == old_mode;
        }
        if (!kept)
        {
            reason = "the file's permissions could not be kept";
            return false;
        }
    }
#endif

    std::string read_reason;
    if (!read_whole_file(new_file, written, read_reason))
    {
        reason = "the new file could not be read back";
        return false;
    }
    return true;
}

// Writes the new file of a profile file beside `path`, for the rewrite and for the import's store: the text save
// writes, in text mode, as write_new_file_beside writes a file
bool write_new_profile_file(const std::string &path, const DynamicPrintConfig &config, std::string &new_file,
                            std::string &written, std::string &reason, std::error_code &error)
{
    std::ostringstream text;
    config.write_ini(text);
    if (!write_new_file_beside(path, text.str(), "w", new_file, written, reason, error))
        return false;

    // A save writes one header line and one line per key, and no value holds a line end, so a file with fewer line
    // ends or without one at its end was cut short. A byte 0x1A would end the next start's read of it.
    const size_t line_ends = size_t(std::count(written.begin(), written.end(), '\n'));
    if (written.empty() || written.back() != '\n' || line_ends != config.keys().size() + 1)
    {
        reason = "the new file was not written whole";
        return false;
    }
    if (written.find(text_end_byte) != std::string::npos)
    {
        reason = "the new file holds a byte that ends a text file";
        return false;
    }
    return true;
}

// The steps of the rewrite. new_file is set when the new file's name is drawn, just before the file is written.
ProfileRewriteResult rewrite_profile_file_steps(const PresetConfigSubstitutions &listed, ProfileReplace replace,
                                                std::string &new_file)
{
    namespace fs = boost::filesystem;
    const std::string &path = listed.preset_file;

    // The name: a replace would put a plain file where a link was
    boost::system::error_code ec;
    const fs::file_status name_status = fs::symlink_status(path, ec);
    if (ec || name_status.type() == fs::file_not_found || name_status.type() == fs::status_error)
        return {ProfileRewrite::Unreadable, "there is no such file"};
    if (name_status.type() == fs::symlink_file)
        return {ProfileRewrite::NotWritten, "the file is a link"};
    if (name_status.type() != fs::regular_file)
        return {ProfileRewrite::Unreadable, "not a regular file"};

    // Read, whole. The start on Windows reads a file only up to a byte 0x1A, so such a file is never rewritten.
    std::string bytes;
    std::string reason;
    if (!read_whole_file(path, bytes, reason))
        return {ProfileRewrite::Unreadable, reason};
    if (bytes.find(text_end_byte) != std::string::npos)
        return {ProfileRewrite::Unreadable, "the file holds a byte that ends a text file"};

    // Parse and load, as a load of the file does after its open. An exception's own text is never passed on: the
    // loader's message can hold a setting's whole text.
    ptree tree;
    try
    {
        std::istringstream in(bytes);
        boost::property_tree::read_ini(in, tree);
    }
    catch (const boost::property_tree::ini_parser_error &err)
    {
        return {ProfileRewrite::Unreadable, "line " + std::to_string(err.line()) + " is not a setting"};
    }
    // Every load ignores the lines under a section header, and a rewrite would delete them
    for (const ptree::value_type &child : tree)
        if (!child.second.empty())
            return {ProfileRewrite::Unreadable, "the file holds a section"};
    DynamicPrintConfig config;
    ConfigSubstitutions loaded;
    try
    {
        loaded = config.load(tree, ForwardCompatibilitySubstitutionRule::Enable);
    }
    catch (...)
    {
        return {ProfileRewrite::Unreadable, "a setting of the file does not load"};
    }

    // The listing is the consent: nothing is written unless the load substitutes exactly what was listed
    if (!std::all_of(loaded.begin(), loaded.end(), substitution_is_complete) ||
        !std::all_of(listed.substitutions.begin(), listed.substitutions.end(), substitution_is_complete))
        return {ProfileRewrite::Changed, {}};
    if (loaded.empty())
    {
        // Clean only when the file holds the listed substitutes; an emptied file or another value is a change
        if (!holds_listed_substitutes(config, listed.substitutions))
            return {ProfileRewrite::Changed, {}};
        DBG_COUNT_LOAD("PROFILE_FILE_REWRITE_CLEAN");
        return {ProfileRewrite::Clean, {}};
    }
    if (loaded.size() != listed.substitutions.size() ||
        !std::equal(loaded.begin(), loaded.end(), listed.substitutions.begin(), same_substitution))
        return {ProfileRewrite::Changed, {}};

    // Writable: this mode neither creates nor truncates, and nothing is written through it
    if (!FileHandle(boost::nowide::fopen(path.c_str(), "r+b")))
        return {ProfileRewrite::NotWritten, "the file cannot be opened for writing"};

    // The new file, beside the old one under a name of its own that no load reads
    std::string written;
    std::error_code write_error;
    if (!write_new_profile_file(path, config, new_file, written, reason, write_error))
        return {ProfileRewrite::NotWritten, reason};
    std::string unstable_key;
    if (!loads_back_alike(written, config, unstable_key))
    {
        DBG_COUNT_LOAD("PROFILE_FILE_REWRITE_UNSTABLE");
        return {ProfileRewrite::Unstable, unstable_key};
    }

    // Replace
    if (replace == nullptr)
        return {ProfileRewrite::NotReplaced, "an error inside the rewrite"};
    if (const std::error_code error = replace(new_file, path))
        return {ProfileRewrite::NotReplaced, error_reason(error)};
    return {ProfileRewrite::Written, {}};
}

// Removes the new file on every outcome but Written, then counts and logs the outcome. A reason never holds a value.
void finish_profile_rewrite(const std::string &path, const std::string &new_file, const ProfileRewriteResult &result)
{
    if (result.outcome != ProfileRewrite::Written && !new_file.empty())
    {
        boost::system::error_code ec;
        boost::filesystem::remove(new_file, ec);
        // A new file that could not be removed stays beside the profile: counted and named
        if (ec)
        {
            DBG_COUNT_LOAD("PROFILE_FILE_REWRITE_STRAY");
            BOOST_LOG_TRIVIAL(error) << "Profile file rewrite: the new file could not be removed: " << new_file;
        }
    }
    if (result.outcome == ProfileRewrite::Written)
        DBG_COUNT_LOAD("PROFILE_FILE_REWRITTEN");
    else if (result.outcome != ProfileRewrite::Clean)
    {
        DBG_COUNT_LOAD("PROFILE_FILE_REWRITE_FAILED");
        BOOST_LOG_TRIVIAL(error) << "Profile file not rewritten: " << path << ": "
                                 << profile_rewrite_name(result.outcome) << " (" << result.reason << ")";
    }
    BOOST_LOG_TRIVIAL(info) << "Profile file rewrite: " << path << ": " << profile_rewrite_name(result.outcome);
}

} // namespace

ProfileRewriteResult rewrite_profile_file(const PresetConfigSubstitutions &listed)
{
    return rewrite_profile_file(listed, &replace_profile_file);
}

ProfileRewriteResult rewrite_profile_file(const PresetConfigSubstitutions &listed, ProfileReplace replace)
{
    std::string new_file;
    ProfileRewriteResult result{ProfileRewrite::Unreadable, {}};
    try
    {
        result = rewrite_profile_file_steps(listed, replace, new_file);
    }
    catch (...)
    {
        // Every exception of every kind; its own text is never passed on. The outcome is set first, which allocates
        // nothing, and the phrase in a try of its own, so no exception leaves the call.
        result.outcome = new_file.empty() ? ProfileRewrite::Unreadable : ProfileRewrite::NotWritten;
        result.reason.clear();
        try
        {
            result.reason = "an error inside the rewrite";
        }
        catch (...)
        {
            // Without memory for the phrase the reason stays empty
        }
    }
    try
    {
        finish_profile_rewrite(listed.preset_file, new_file, result);
    }
    catch (...)
    {
        // A count or a log line that throws leaves the outcome as it is
    }
    return result;
}

namespace
{

// A blank of a line, as the loader trims it
bool is_line_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

// Whether the new text is the old one with one occurrence of `stored` replaced by `value` and nothing else: a place up
// to which the two are alike, at which the old one holds `stored` and the new one `value`, and after which the two are
// alike to their ends
bool differs_in_one_value(const std::string &old_text, const std::string &new_text, const std::string &stored,
                          const std::string &value)
{
    if (old_text.size() < stored.size() || new_text.size() < value.size() ||
        old_text.size() - stored.size() != new_text.size() - value.size())
        return false;
    // The bytes before and after the value, together
    const size_t rest = old_text.size() - stored.size();
    size_t prefix = 0;
    while (prefix < old_text.size() && prefix < new_text.size() && old_text[prefix] == new_text[prefix])
        ++prefix;
    size_t suffix = 0;
    while (suffix < old_text.size() && suffix < new_text.size() &&
           old_text[old_text.size() - 1 - suffix] == new_text[new_text.size() - 1 - suffix])
        ++suffix;
    const size_t lowest = rest > suffix ? rest - suffix : 0;
    const size_t highest = std::min(prefix, rest);
    for (size_t place = lowest; place <= highest; ++place)
        if (old_text.compare(place, stored.size(), stored) == 0 && new_text.compare(place, value.size(), value) == 0)
            return true;
    return false;
}

// The load's quiet record of the mode, or none
const ConfigSubstitution *limits_usage_switch_record(const ConfigSubstitutionContext &context)
{
    for (const ConfigSubstitution &record : context.quiet)
        if (substitution_is_complete(record) && record.opt_def->opt_key == "machine_limits_usage")
            return &record;
    return nullptr;
}

// The steps of the save. new_file is set when the new file's name is drawn, just before the file is written.
ProfileRewriteResult save_limits_usage_switch_steps(const std::string &path, ProfileReplace replace,
                                                    ProfileValueEdit edit, std::string &new_file)
{
    namespace fs = boost::filesystem;

    // 1. The name, the whole read, the byte 0x1A, the parse and the section test, as the rewrite has them
    boost::system::error_code ec;
    const fs::file_status name_status = fs::symlink_status(path, ec);
    if (ec || name_status.type() == fs::file_not_found || name_status.type() == fs::status_error)
        return {ProfileRewrite::Unreadable, "there is no such file"};
    if (name_status.type() == fs::symlink_file)
        return {ProfileRewrite::NotWritten, "the file is a link"};
    if (name_status.type() != fs::regular_file)
        return {ProfileRewrite::Unreadable, "not a regular file"};
    std::string bytes;
    std::string reason;
    if (!read_whole_file(path, bytes, reason))
        return {ProfileRewrite::Unreadable, reason};
    if (bytes.find(text_end_byte) != std::string::npos)
        return {ProfileRewrite::Unreadable, "the file holds a byte that ends a text file"};
    ptree tree;
    try
    {
        std::istringstream in(bytes);
        boost::property_tree::read_ini(in, tree);
    }
    catch (const boost::property_tree::ini_parser_error &err)
    {
        return {ProfileRewrite::Unreadable, "line " + std::to_string(err.line()) + " is not a setting"};
    }
    for (const ptree::value_type &child : tree)
        if (!child.second.empty())
            return {ProfileRewrite::Unreadable, "the file holds a section"};

    // 2. The load. The mode was judged on the firmware the load put in, so a firmware this version does not read is
    // not judged here: the file may be a later version's, on a firmware that keeps Emit to G-code.
    DynamicPrintConfig config;
    ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Enable);
    try
    {
        config.load(tree, context);
    }
    catch (...)
    {
        return {ProfileRewrite::Unreadable, "a setting of the file does not load"};
    }
    const ConfigSubstitution *switched = limits_usage_switch_record(context);
    if (switched == nullptr)
        return {ProfileRewrite::Clean, {}};
    for (const ConfigSubstitution &substitution : context.substitutions)
        if (substitution.opt_def != nullptr && substitution.opt_def->opt_key == "gcode_flavor")
            return {ProfileRewrite::NotWritten, "the file's firmware is not one this version reads"};

    // 3. The new text: the value on the mode's line alone
    const std::string stored = switched->old_value;
    const std::string value = switched->new_value->serialize();
    std::string new_text;
    if (edit == nullptr)
        return {ProfileRewrite::NotWritten, "an error inside the save"};
    if (!edit(bytes, "machine_limits_usage", stored, value, new_text))
        return {ProfileRewrite::NotWritten, "the setting has no line of its own"};

    // 4. The proof, before anything is written: the bytes differ in that value alone, and the new text loads as the
    // old one did, without the switch
    if (!differs_in_one_value(bytes, new_text, stored, value))
        return {ProfileRewrite::Unstable, "more than the one value would change"};
    DynamicPrintConfig again;
    ConfigSubstitutionContext again_context(ForwardCompatibilitySubstitutionRule::Enable);
    try
    {
        ptree again_tree;
        std::istringstream in(new_text);
        boost::property_tree::read_ini(in, again_tree);
        again.load(again_tree, again_context);
    }
    catch (...)
    {
        return {ProfileRewrite::Unstable, {}};
    }
    if (!again_context.quiet.empty())
        return {ProfileRewrite::Unstable, again_context.quiet.front().opt_def != nullptr
                                              ? again_context.quiet.front().opt_def->opt_key
                                              : std::string("machine_limits_usage")};
    const ConfigSubstitutions &first = context.substitutions;
    const ConfigSubstitutions &second = again_context.substitutions;
    for (size_t i = 0; i < std::max(first.size(), second.size()); ++i)
    {
        const ConfigSubstitution *a = i < first.size() ? &first[i] : nullptr;
        const ConfigSubstitution *b = i < second.size() ? &second[i] : nullptr;
        if (a != nullptr && b != nullptr && substitution_is_complete(*a) && substitution_is_complete(*b) &&
            same_substitution(*a, *b))
            continue;
        const ConfigSubstitution *named = (a != nullptr && a->opt_def != nullptr) ? a : b;
        return {ProfileRewrite::Unstable,
                named != nullptr && named->opt_def != nullptr ? named->opt_def->opt_key : std::string()};
    }
    std::string differing_key;
    if (!configs_alike(config, again, differing_key))
        return {ProfileRewrite::Unstable, differing_key};

    // 5. Writable, and one name: a replace would leave a second name on the old bytes
    if (!FileHandle(boost::nowide::fopen(path.c_str(), "r+b")))
        return {ProfileRewrite::NotWritten, "the file cannot be opened for writing"};
    const boost::uintmax_t names = fs::hard_link_count(path, ec);
    if (ec || names != 1)
        return {ProfileRewrite::NotWritten, "the file has a second name"};
    // The new file beside the old one, in binary so that no line end changes
    std::string written;
    std::error_code write_error;
    if (!write_new_file_beside(path, new_text, "wb", new_file, written, reason, write_error))
        return {ProfileRewrite::NotWritten, reason};
    if (written != new_text)
        return {ProfileRewrite::NotWritten, "the new file was not written whole"};

    // 6. The old file must still be what was read, so another save in between is not put back to older bytes
    std::string bytes_now;
    std::string read_reason;
    if (!read_whole_file(path, bytes_now, read_reason) || bytes_now != bytes)
        return {ProfileRewrite::NotWritten, "the file is no longer what was read"};
    if (replace == nullptr)
        return {ProfileRewrite::NotReplaced, "an error inside the save"};
    if (const std::error_code error = replace(new_file, path))
        return {ProfileRewrite::NotReplaced, error_reason(error)};
    return {ProfileRewrite::Written, {}};
}

// Removes the new file on every outcome but Written, then counts and logs the outcome. A reason never holds a value.
void finish_limits_usage_save(const std::string &path, const std::string &new_file, const ProfileRewriteResult &result)
{
    if (result.outcome != ProfileRewrite::Written && !new_file.empty())
    {
        boost::system::error_code ec;
        boost::filesystem::remove(new_file, ec);
        // A new file that could not be removed stays beside the profile: counted and named
        if (ec)
        {
            DBG_COUNT_LOAD("PROFILE_FILE_REWRITE_STRAY");
            BOOST_LOG_TRIVIAL(error) << "Profile limits mode save: the new file could not be removed: " << new_file;
        }
    }
    if (result.outcome == ProfileRewrite::Written)
        DBG_COUNT_LOAD("PROFILE_LIMITS_SWITCH_SAVED");
    else if (result.outcome == ProfileRewrite::Clean)
        DBG_COUNT_LOAD("PROFILE_LIMITS_SWITCH_SAVE_CLEAN");
    else
    {
        if (result.outcome == ProfileRewrite::Unstable)
            DBG_COUNT_LOAD("PROFILE_LIMITS_SWITCH_SAVE_UNSTABLE");
        DBG_COUNT_LOAD("PROFILE_LIMITS_SWITCH_SAVE_FAILED");
        BOOST_LOG_TRIVIAL(warning) << "Profile limits mode not saved: " << path << ": "
                                   << profile_rewrite_name(result.outcome) << " (" << result.reason << ")";
        return;
    }
    BOOST_LOG_TRIVIAL(info) << "Profile limits mode save: " << path << ": " << profile_rewrite_name(result.outcome);
}

} // namespace

bool profile_text_with_value(const std::string &text, const std::string &key, const std::string &stored,
                             const std::string &value, std::string &edited)
{
    edited.clear();
    size_t lines_with_key = 0;
    size_t value_begin = 0;
    size_t value_end = 0;
    for (size_t start = 0; start <= text.size();)
    {
        const size_t line_feed = text.find('\n', start);
        const size_t end = line_feed == std::string::npos ? text.size() : line_feed;
        // The line trimmed of its blanks; a comment or a section header is not a setting
        size_t first = start;
        size_t last = end;
        while (first < last && is_line_blank(text[first]))
            ++first;
        while (last > first && is_line_blank(text[last - 1]))
            --last;
        if (first < last && text[first] != ';' && text[first] != '#' && text[first] != '[')
        {
            const size_t equals = text.find('=', first);
            if (equals != std::string::npos && equals < last)
            {
                size_t key_end = equals;
                while (key_end > first && is_line_blank(text[key_end - 1]))
                    --key_end;
                if (text.compare(first, key_end - first, key) == 0)
                {
                    ++lines_with_key;
                    value_begin = equals + 1;
                    while (value_begin < last && is_line_blank(text[value_begin]))
                        ++value_begin;
                    value_end = last;
                }
            }
        }
        if (line_feed == std::string::npos)
            break;
        start = line_feed + 1;
    }
    if (lines_with_key != 1 || text.compare(value_begin, value_end - value_begin, stored) != 0)
        return false;
    edited = text.substr(0, value_begin) + value + text.substr(value_end);
    return true;
}

ProfileRewriteResult save_limits_usage_switch(const std::string &file)
{
    return save_limits_usage_switch(file, &replace_profile_file, &profile_text_with_value);
}

ProfileRewriteResult save_limits_usage_switch(const std::string &file, ProfileReplace replace, ProfileValueEdit edit)
{
    std::string new_file;
    ProfileRewriteResult result{ProfileRewrite::Unreadable, {}};
    try
    {
        result = save_limits_usage_switch_steps(file, replace, edit, new_file);
    }
    catch (...)
    {
        // Every exception of every kind; its own text is never passed on. The outcome is set first, which allocates
        // nothing, and the phrase in a try of its own, so no exception leaves the call.
        result.outcome = new_file.empty() ? ProfileRewrite::Unreadable : ProfileRewrite::NotWritten;
        result.reason.clear();
        try
        {
            result.reason = "an error inside the save";
        }
        catch (...)
        {
            // Without memory for the phrase the reason stays empty
        }
    }
    try
    {
        finish_limits_usage_save(file, new_file, result);
    }
    catch (...)
    {
        // A count or a log line that throws leaves the outcome as it is
    }
    return result;
}

size_t PresetCollection::save_limits_usage_switches()
{
    const std::vector<std::string> noted = std::exchange(m_limits_usage_switched, {});
    size_t written = 0;
    for (const std::string &file : noted)
        if (save_limits_usage_switch(file).outcome == ProfileRewrite::Written)
            ++written;
    return written;
}

std::string system_error_sentence(const std::error_code &error)
{
    if (!error)
        return {};
    std::string message;
#ifdef _WIN32
    // The system's own message in the user's language; error.message() gives it in the code page, not UTF-8
    if (error.category() == std::system_category())
    {
        wchar_t *buffer = nullptr;
        const DWORD length = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                                  FORMAT_MESSAGE_IGNORE_INSERTS,
                                              nullptr, DWORD(error.value()), 0, reinterpret_cast<LPWSTR>(&buffer), 0,
                                              nullptr);
        if (length > 0 && buffer != nullptr)
            message = boost::nowide::narrow(std::wstring(buffer, length));
        if (buffer != nullptr)
            ::LocalFree(buffer);
    }
    else
#endif
        message = error.message();

    // One line: each run of line ends inside becomes a blank, and line ends and blanks at its end go
    std::string sentence;
    for (const char c : message)
    {
        if (c == '\r' || c == '\n')
        {
            if (!sentence.empty() && sentence.back() != ' ')
                sentence += ' ';
        }
        else
            sentence += c;
    }
    while (!sentence.empty() && (sentence.back() == ' ' || sentence.back() == '\t'))
        sentence.pop_back();
    if (sentence.empty())
        return {};
    // A full stop when it ends in none; the ideographic full stop counts as one
    const std::string ideographic_full_stop = "\xE3\x80\x82";
    const bool ends_in_full_stop = sentence.back() == '.' ||
                                   (sentence.size() >= ideographic_full_stop.size() &&
                                    sentence.compare(sentence.size() - ideographic_full_stop.size(),
                                                     ideographic_full_stop.size(), ideographic_full_stop) == 0);
    if (!ends_in_full_stop)
        sentence += '.';
    return sentence;
}

void clear_c_runtime_error()
{
    errno = 0;
#ifdef _WIN32
    _set_doserrno(0);
#endif
}

std::error_code c_runtime_error()
{
#ifdef _WIN32
    // The system's own error of the failed call, which the C runtime keeps beside errno
    unsigned long system_error = 0;
    if (_get_doserrno(&system_error) == 0 && system_error != 0)
        return std::error_code(int(system_error), std::system_category());
#endif
    const int error = errno;
    if (error != 0)
        return std::error_code(error, std::generic_category());
    return {};
}

ProfileStoreResult PresetCollection::store_imported(const std::string &name, DynamicPrintConfig &&config,
                                                    ProfileStoreAs as)
{
    return this->store_imported(name, std::move(config), as, &replace_profile_file);
}

ProfileStoreResult PresetCollection::store_imported(const std::string &name, DynamicPrintConfig &&config,
                                                    ProfileStoreAs as, ProfileReplace replace)
{
    namespace fs = boost::filesystem;
    ProfileStoreResult result;
    // The new file beside the profile's file, removed on every outcome but Stored
    std::string new_file;

    auto steps = [&]() -> ProfileStoreResult
    {
        ProfileStoreResult outcome;

        // The name, by what the caller said. A replaced name is not cleaned: the store writes that profile's own file,
        // where its Save writes, and a profile from an older version or another language's session can have a name
        // the cleaning would change.
        const char *refusal = nullptr;
        size_t replaced_idx = size_t(-1);
        if (as == ProfileStoreAs::New)
        {
            if (name.empty() || clean_profile_name(name).name != name)
                refusal = "name_not_clean";
            else if (this->import_name_verdict(name).state != ProfileNameState::Free)
                refusal = "name_taken";
            else
                outcome.file = (fs::path(m_dir_path) / (name + ".ini")).make_preferred().string();
        }
        else
        {
            const ProfileNameVerdict verdict = this->import_name_verdict(name);
            const auto it = this->find_preset_internal(name);
            if (verdict.state != ProfileNameState::Replaces || verdict.taken_by != name || it == m_presets.end() ||
                it->name != name)
                refusal = "nothing_to_replace";
            else if (it->file.empty())
                refusal = "profile_has_no_file";
            else
            {
                replaced_idx = size_t(it - m_presets.begin());
                outcome.file = it->file;
            }
        }
        if (refusal != nullptr)
        {
            outcome.outcome = ProfileStore::NameRefused;
            outcome.reason = refusal;
            return outcome;
        }

        // Values that cannot be saved as they are
        config.repair_for_saving(outcome.repaired);

        // What stands at the profile's file decides. A link is followed, so the file it names is written and replaced
        // and the link stays.
        std::string target = outcome.file;
        boost::system::error_code ec;
        fs::file_status status = fs::symlink_status(target, ec);
        if (!ec && status.type() == fs::symlink_file)
        {
            const fs::path linked = fs::canonical(target, ec);
            if (ec)
            {
                outcome.outcome = ProfileStore::NotWritten;
                outcome.error = std::error_code(ec.value(), std::system_category());
                outcome.reason = "the link's file cannot be found";
                return outcome;
            }
            target = linked.string();
            status = fs::status(target, ec);
        }
        if (status.type() != fs::file_not_found)
        {
            if (ec || status.type() != fs::regular_file)
            {
                outcome.outcome = ProfileStore::NotWritten;
                outcome.reason = "not a regular file";
                return outcome;
            }
            // Writable: this mode neither creates nor truncates, and nothing is written through it
            clear_c_runtime_error();
            FILE *probe = boost::nowide::fopen(target.c_str(), "r+b");
            if (probe == nullptr)
            {
                outcome.outcome = ProfileStore::NotWritten;
                outcome.error = c_runtime_error();
                outcome.reason = "the file cannot be opened for writing";
                return outcome;
            }
            std::fclose(probe);
        }

        // The new file beside it, then the replace
        std::string written;
        std::string reason;
        std::error_code error;
        if (!write_new_profile_file(target, config, new_file, written, reason, error))
        {
            outcome.outcome = ProfileStore::NotWritten;
            outcome.error = error;
            outcome.reason = reason;
            return outcome;
        }
        if (replace == nullptr)
        {
            outcome.outcome = ProfileStore::NotReplaced;
            outcome.reason = "an error inside the store";
            return outcome;
        }
        if (const std::error_code replace_error = replace(new_file, target))
        {
            outcome.outcome = ProfileStore::NotReplaced;
            outcome.error = replace_error;
            outcome.reason = "the new file could not be moved over the profile's file";
            return outcome;
        }
        new_file.clear();

        // The profile's file holds the profile now, and it is what the next start loads, so the store is Stored
        // even when putting it in the collection fails (only an allocation can)
        outcome.outcome = ProfileStore::Stored;

        // Only then the collection. A store over the selected profile loads the edited copy again.
        try
        {
            const bool replaced_selected = replaced_idx != size_t(-1) && replaced_idx == m_idx_selected;
            this->load_preset(outcome.file, name, std::move(config), false);
            if (replaced_selected)
                this->select_preset(m_idx_selected);
        }
        catch (...)
        {
            try
            {
                DBG_COUNT_LOAD("PROFILE_STORE_COLLECTION_FAILED");
                BOOST_LOG_TRIVIAL(error) << "Profile store: PROFILE_STORE_COLLECTION_FAILED file=" << outcome.file;
            }
            catch (...)
            {
                // A count or a log line that throws leaves the outcome as it is
            }
        }
        return outcome;
    };

    try
    {
        result = steps();
    }
    catch (...)
    {
        // Every exception of every kind; its own text is never passed on
        result.outcome = ProfileStore::NotWritten;
        result.error.clear();
        try
        {
            result.reason = "an error inside the store";
        }
        catch (...)
        {
            // Without memory for the phrase the reason stays empty
        }
    }

    try
    {
        if (result.outcome != ProfileStore::Stored)
        {
            if (!new_file.empty())
            {
                boost::system::error_code ec;
                fs::remove(new_file, ec);
                // A new file that could not be removed stays beside the profile: counted and named
                if (ec)
                {
                    DBG_COUNT_LOAD("PROFILE_STORE_STRAY");
                    BOOST_LOG_TRIVIAL(error) << "Profile store: PROFILE_STORE_STRAY " << new_file;
                }
            }
            DBG_COUNT_LOAD("PROFILE_STORE_FAILED");
            BOOST_LOG_TRIVIAL(error) << "Profile store: PROFILE_STORE_FAILED outcome="
                                     << profile_store_name(result.outcome) << " file=" << result.file
                                     << " reason=" << result.reason << " error=" << result.error.value();
        }
    }
    catch (...)
    {
        // A count or a log line that throws leaves the outcome as it is
    }
    return result;
}

namespace PresetUtils
{
const VendorProfile::PrinterModel *system_printer_model(const Preset &preset)
{
    const VendorProfile::PrinterModel *out = nullptr;
    if (preset.vendor != nullptr)
    {
        const auto *printer_model = preset.config.opt<ConfigOptionString>("printer_model");
        if (printer_model != nullptr && !printer_model->value.empty())
        {
            auto it = std::find_if(preset.vendor->models.begin(), preset.vendor->models.end(),
                                   [printer_model](const VendorProfile::PrinterModel &pm)
                                   { return pm.id == printer_model->value; });
            if (it != preset.vendor->models.end())
                out = &(*it);
        }
    }
    return out;
}

std::string system_printer_bed_model(const Preset &preset)
{
    std::string out;
    const VendorProfile::PrinterModel *pm = PresetUtils::system_printer_model(preset);
    if (pm != nullptr && !pm->bed_model.empty())
    {
        out = Luminary::data_dir() + "/vendor/" + preset.vendor->id + "/" + pm->bed_model;
        if (!boost::filesystem::exists(boost::filesystem::path(out)))
            out.clear();
    }
    return out;
}

std::string system_printer_bed_texture(const Preset &preset)
{
    std::string out;
    const VendorProfile::PrinterModel *pm = PresetUtils::system_printer_model(preset);
    if (pm != nullptr && !pm->bed_texture.empty())
    {
        out = Luminary::data_dir() + "/vendor/" + preset.vendor->id + "/" + pm->bed_texture;
        if (!boost::filesystem::exists(boost::filesystem::path(out)))
            out.clear();
    }
    return out;
}

bool vendor_profile_has_all_resources(const VendorProfile &vp)
{
    namespace fs = boost::filesystem;

    std::string vendor_folder = Luminary::data_dir() + "/vendor/" + vp.id + "/";
    std::string cache_folder = Luminary::data_dir() + "/cache/" + vp.id + "/";
    for (const VendorProfile::PrinterModel &model : vp.models)
    {
        for (const std::string &res : {model.bed_texture, model.bed_model, model.thumbnail})
        {
            if (!res.empty() && !fs::exists(fs::path(vendor_folder + res)) && !fs::exists(fs::path(cache_folder + res)))
                return false;
        }
    }
    return true;
}
bool compare_vendor_profile_printers(const VendorProfile &vp_old, const VendorProfile &vp_new,
                                     std::vector<std::string> &new_printers)
{
    for (const VendorProfile::PrinterModel &model : vp_new.models)
    {
        if (std::find_if(vp_old.models.begin(), vp_old.models.end(), [model](const VendorProfile::PrinterModel &pm)
                         { return pm.id == model.id; }) == vp_old.models.end())
            new_printers.push_back(model.name);
    }
    return new_printers.empty();
}
} // namespace PresetUtils

} // namespace Luminary
