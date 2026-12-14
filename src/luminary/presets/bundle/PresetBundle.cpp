///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Oleksandra Iushchenko @YuSanka, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral
///|/ Copyright (c) SuperSlicer 2021 Remi Durand @supermerill
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <cassert>

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "PresetBundle.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/platform/files/FileIO.hpp"
#include "luminary/platform/process/Process.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/core/format.hpp"
#include "luminary/macro/custom_parameters/CustomParametersHandling.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/presets/preset/ProfileIntake.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <fstream>
#include <unordered_set>
#include <boost/filesystem.hpp>
#include <boost/algorithm/clamp.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/property_tree/ini_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/locale.hpp>
#include <boost/log/trivial.hpp>

#include <LibBGCode/core/core.hpp>

// Define this to store the print/filament/printer presets in a "presets" subdirectory of the config dir.
// #define PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR

namespace Luminary
{

static std::vector<std::string> s_project_options{"colorprint_heights", "wiping_volumes_matrix",
                                                  "wiping_volumes_use_custom_matrix"};

const char *PresetBundle::PREFLIGHT_BUNDLE = "preFlight";

PresetBundle::PresetBundle()
    : prints(Preset::TYPE_PRINT, Preset::print_options(),
             static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    , filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    , printers(Preset::TYPE_PRINTER, Preset::printer_options(),
               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()), "- default -")
    , physical_printers(PhysicalPrinter::printer_options(), this)
{
    // The following keys are handled by the UI, they do not have a counterpart in any StaticPrintConfig derived classes,
    // therefore they need to be handled differently. As they have no counterpart in StaticPrintConfig, they are not being
    // initialized based on PrintConfigDef(), but to empty values (zeros, empty vectors, empty strings).
    //
    // "compatible_printers", "compatible_printers_condition", "inherits",
    // "print_settings_id", "filament_settings_id", "printer_settings_id", "printer_settings_id"
    // "printer_vendor", "printer_model", "printer_variant", "default_print_profile", "default_filament_profile"

    // Create the ID config keys, as they are not part of the Static print config classes.
    this->prints.default_preset().config.optptr("print_settings_id", true);
    this->prints.default_preset().compatible_printers_condition();
    this->prints.default_preset().inherits();

    this->filaments.default_preset().config.option<ConfigOptionStrings>("filament_settings_id", true)->values = {""};
    this->filaments.default_preset().compatible_printers_condition();
    this->filaments.default_preset().inherits();
    // Set all the nullable values to nils.
    this->filaments.default_preset().config.null_nullables();

    // The one default printer is FFF.
    {
        Preset &preset = this->printers.default_preset(0);
        for (const char *key :
             {"printer_settings_id", "printer_vendor", "printer_model", "printer_variant", "thumbnails",
              // The print host keys exist on the printer preset so older printer profiles still parse;
              // they are carried over to the Physical Printer profile.
              "host_type", "print_host", "printhost_apikey", "printhost_cafile"})
            preset.config.optptr(key, true);
        preset.config.optptr("default_print_profile", true);
        preset.config.option<ConfigOptionStrings>("default_filament_profile", true);
        preset.inherits();
    }

    // Re-activate the default presets, so their "edited" preset copies will be updated with the additional configuration values above.
    this->prints.select_preset(0);
    this->filaments.select_preset(0);
    this->printers.select_preset(0);

    this->project_config.apply_only(FullPrintConfig::defaults(), s_project_options);
}

PresetBundle::PresetBundle(const PresetBundle &rhs)
{
    *this = rhs;
}

PresetBundle &PresetBundle::operator=(const PresetBundle &rhs)
{
    prints = rhs.prints;
    filaments = rhs.filaments;
    printers = rhs.printers;
    physical_printers = rhs.physical_printers;

    project_config = rhs.project_config;
    vendors = rhs.vendors;
    obsolete_presets = rhs.obsolete_presets;
    m_parked_extruder_filaments = rhs.m_parked_extruder_filaments;

    // Adjust Preset::vendor pointers to point to the copied vendors map.
    prints.update_vendor_ptrs_after_copy(this->vendors);
    filaments.update_vendor_ptrs_after_copy(this->vendors);
    printers.update_vendor_ptrs_after_copy(this->vendors);

    // Copy extruders filaments
    {
        if (!extruders_filaments.empty())
            extruders_filaments.clear();
        size_t i = 0;
        // create extruders_filaments to correct pointer to the new filaments
        for (const ExtruderFilaments &rhs_filaments : rhs.extruders_filaments)
        {
            extruders_filaments.emplace_back(
                ExtruderFilaments(&filaments, i, rhs_filaments.get_selected_preset_name()));
            ExtruderFilaments &this_filaments = extruders_filaments[i];
            const size_t compat_count = std::min(this_filaments.size(), rhs_filaments.size());
            for (size_t preset_id = 0; preset_id < compat_count; preset_id++)
                this_filaments.filament(preset_id).is_compatible = rhs_filaments.filament(preset_id).is_compatible;
            i++;
        }
    }

    return *this;
}

void PresetBundle::reset(bool delete_files)
{
    // Clear the existing presets, delete their respective files.
    this->vendors.clear();
    this->prints.reset(delete_files);
    this->filaments.reset(delete_files);
    this->printers.reset(delete_files);
    this->extruders_filaments.clear();
    this->m_parked_extruder_filaments.clear();
    this->obsolete_presets.prints.clear();
    this->obsolete_presets.filaments.clear();
    this->obsolete_presets.printers.clear();
}

void PresetBundle::setup_directories()
{
    boost::filesystem::path data_dir = boost::filesystem::path(Luminary::data_dir());
    std::initializer_list<boost::filesystem::path> paths = {
        data_dir, data_dir / "vendor", data_dir / "cache", data_dir / "cache" / "vendor", data_dir / "shapes",
#ifdef PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR
        // Store the print/filament/printer presets into a "presets" directory.
        data_dir / "presets", data_dir / "presets" / "print", data_dir / "presets" / "filament",
        data_dir / "presets" / "printer", data_dir / "presets" / "physical_printer"
#else
        // Store the print/filament/printer presets directly in the config dir.
        data_dir / "print", data_dir / "filament", data_dir / "printer", data_dir / "physical_printer"
#endif
    };
    for (const boost::filesystem::path &path : paths)
    {
        boost::filesystem::path subdir = path;
        subdir.make_preferred();
        if (!boost::filesystem::is_directory(subdir) && !boost::filesystem::create_directory(subdir))
            throw Luminary::RuntimeError(std::string("preFlight was unable to create its data directory at ") +
                                         subdir.string());
    }
}

// recursively copy all files and dirs in from_dir to to_dir
static void copy_dir(const boost::filesystem::path &from_dir, const boost::filesystem::path &to_dir)
{
    if (!boost::filesystem::is_directory(from_dir))
        return;
    // i assume to_dir.parent surely exists
    if (!boost::filesystem::is_directory(to_dir))
        boost::filesystem::create_directory(to_dir);
    for (auto &dir_entry : boost::filesystem::directory_iterator(from_dir))
    {
        if (!boost::filesystem::is_directory(dir_entry.path()))
        {
            std::string em;
            CopyFileResult cfr = copy_file(dir_entry.path().string(), (to_dir / dir_entry.path().filename()).string(),
                                           em, false);
            if (cfr != SUCCESS)
            {
                BOOST_LOG_TRIVIAL(error) << "Error when copying files from " << from_dir << " to " << to_dir << ": "
                                         << em;
            }
        }
        else
        {
            copy_dir(dir_entry.path(), to_dir / dir_entry.path().filename());
        }
    }
}

// Import newer configuration from alternate preFlight configuration directory.
// AppConfig from the alternate location is already loaded.
// User profiles are being merged (old files are not being deleted),
// while old vendors and cache folders are being deleted before newer are copied.
void PresetBundle::import_newer_configs(const std::string &from)
{
    boost::filesystem::path data_dir = boost::filesystem::path(Luminary::data_dir());
    // Clean-up vendors from the target directory, as the existing vendors will not be referenced
    // by the copied preFlight.ini
    try
    {
        boost::filesystem::remove_all(data_dir / "cache");
    }
    catch (const std::exception &ex)
    {
        BOOST_LOG_TRIVIAL(error) << "Error deleting old cache " << (data_dir / "cache").string() << ": " << ex.what();
    }
    try
    {
        boost::filesystem::remove_all(data_dir / "vendor");
    }
    catch (const std::exception &ex)
    {
        BOOST_LOG_TRIVIAL(error) << "Error deleting old vendors " << (data_dir / "vendor").string() << ": "
                                 << ex.what();
    }
    // list of searched paths based on current directory system in setup_directories()
    // do not copy cache and snapshots
    boost::filesystem::path from_data_dir = boost::filesystem::path(from);
    std::initializer_list<boost::filesystem::path> from_dirs = {
        from_data_dir / "cache", from_data_dir / "vendor", from_data_dir / "shapes",
#ifdef PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR
        // Store the print/filament/printer presets into a "presets" directory.
        data_dir / "presets" / "print", data_dir / "presets" / "filament", data_dir / "presets" / "printer",
        data_dir / "presets" / "physical_printer"
#else
        // Store the print/filament/printer presets directly in the config dir.
        from_data_dir / "print", from_data_dir / "filament", from_data_dir / "printer",
        from_data_dir / "physical_printer"
#endif
    };
    // copy recursively all files
    for (const boost::filesystem::path &from_dir : from_dirs)
    {
        copy_dir(from_dir, data_dir / from_dir.filename());
    }
    // copy ArchiveRepositoryManifest.json file in main directory
    std::string em;
    CopyFileResult cfr = copy_file((from_data_dir / "ArchiveRepositoryManifest.json").string(),
                                   (data_dir / "ArchiveRepositoryManifest.json").string(), em, false);
    if (cfr != SUCCESS)
    {
        BOOST_LOG_TRIVIAL(error) << "Error when copying files from " << from_data_dir << " to " << data_dir << ": "
                                 << em;
    }
}

PresetsConfigSubstitutions PresetBundle::load_presets(
    AppConfig &config, ForwardCompatibilitySubstitutionRule substitution_rule,
    const PresetPreferences &preferred_selection /* = PresetPreferences()*/)
{
    PresetsConfigSubstitutions substitutions;
    std::string errors_cummulative;

    // Quick scan of installed printer models before loading vendor bundles.
    // Only vendors with models matching installed printers need full loading.
    std::set<std::string> installed_models;
    {
        boost::filesystem::path printer_dir =
            boost::filesystem::absolute(boost::filesystem::path(data_dir()) / "printer").make_preferred();
        if (boost::filesystem::is_directory(printer_dir))
        {
            for (auto &entry : boost::filesystem::directory_iterator(printer_dir))
            {
                if (!Luminary::is_ini_file(entry))
                    continue;
                boost::nowide::ifstream ifs(entry.path().string());
                std::string line;
                while (std::getline(ifs, line))
                {
                    boost::algorithm::trim_left(line);
                    if (line.compare(0, 14, "printer_model ") == 0 || line.compare(0, 14, "printer_model=") == 0)
                    {
                        auto eq = line.find('=');
                        if (eq != std::string::npos)
                        {
                            std::string model = line.substr(eq + 1);
                            boost::algorithm::trim(model);
                            if (!model.empty())
                                installed_models.insert(model);
                        }
                        break;
                    }
                }
            }
        }
    }

    // Load vendor bundles: full load for vendors with installed printers, VendorProfile only for others
    std::tie(substitutions, errors_cummulative) = this->load_system_presets(substitution_rule, installed_models);

    // Clear vendor-loaded printer presets - user .ini files are the sole source of truth
    this->printers.reset(false);

    const std::string &dir_user_presets = data_dir()
#ifdef PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR
                                          // Store the print/filament/printer presets into a "presets" directory.
                                          + "/presets"
#else
    // Store the print/filament/printer presets directly in the config dir.
#endif
        ;

    // Load printers first so we can filter print presets by compatibility
    try
    {
        this->printers.load_presets(dir_user_presets, "printer", substitutions, substitution_rule);
    }
    catch (const std::runtime_error &err)
    {
        errors_cummulative += err.what();
    }

    // Re-link vendor pointers on user printer presets for bed model/texture resolution.
    // The reset above cleared vendor presets, so load_presets couldn't inherit them.
    // Match via printer_model against the VendorProfile::PrinterModel entries in this->vendors.
    for (Preset &preset : this->printers)
    {
        if (preset.is_default || preset.vendor != nullptr)
            continue;
        const std::string &model_id = preset.config.opt_string("printer_model");
        if (model_id.empty())
            continue;
        for (const auto &[vendor_id, vendor_profile] : this->vendors)
        {
            auto it = std::find_if(vendor_profile.models.begin(), vendor_profile.models.end(),
                                   [&model_id](const VendorProfile::PrinterModel &pm) { return pm.id == model_id; });
            if (it != vendor_profile.models.end())
            {
                preset.vendor = &vendor_profile;
                break;
            }
        }
    }

    try
    {
        this->physical_printers.load_printers(dir_user_presets, "physical_printer", substitutions, substitution_rule);
    }
    catch (const std::runtime_error &err)
    {
        errors_cummulative += err.what();
    }

    try
    {
        this->prints.load_presets(dir_user_presets, "print", substitutions, substitution_rule);
    }
    catch (const std::runtime_error &err)
    {
        errors_cummulative += err.what();
    }

    // Filter print presets to only those compatible with at least one installed printer.
    {
        bool has_visible_printers = false;
        for (const Preset &printer : this->printers)
            if (!printer.is_default && printer.is_visible)
            {
                has_visible_printers = true;
                break;
            }

        if (has_visible_printers)
        {
            // Step 1: Filter in-memory presets to only compatible ones
            auto &presets = this->prints.m_presets;
            size_t num_defaults = this->prints.num_default_presets();
            std::deque<Preset> filtered;
            for (size_t i = 0; i < num_defaults; ++i)
                filtered.push_back(std::move(presets[i]));

            for (size_t i = num_defaults; i < presets.size(); ++i)
            {
                Preset &print_preset = presets[i];
                bool compatible_with_any = false;
                const PresetWithVendorProfile print_with_vendor = {print_preset, nullptr};

                for (const Preset &printer : this->printers)
                {
                    if (printer.is_default || !printer.is_visible)
                        continue;
                    const PresetWithVendorProfile printer_with_vendor = this->printers.get_preset_with_vendor_profile(
                        printer);
                    if (is_compatible_with_printer(print_with_vendor, printer_with_vendor))
                    {
                        compatible_with_any = true;
                        break;
                    }
                }
                if (compatible_with_any)
                    filtered.push_back(std::move(print_preset));
            }
            presets = std::move(filtered);
            this->prints.select_preset(this->prints.first_visible_idx());
        }
    }

    try
    {
        this->filaments.load_presets(dir_user_presets, "filament", substitutions, substitution_rule);
    }
    catch (const std::runtime_error &err)
    {
        errors_cummulative += err.what();
    }

    this->update_multi_material_filament_presets();
    this->update_compatible(PresetSelectCompatibleType::Never);
    if (!errors_cummulative.empty())
        throw Luminary::RuntimeError(errors_cummulative);

    this->load_selections(config, preferred_selection);

    return substitutions;
}

// Load system presets into this PresetBundle.
// For each vendor, there will be a single PresetBundle loaded.
std::pair<PresetsConfigSubstitutions, std::string> PresetBundle::load_system_presets(
    ForwardCompatibilitySubstitutionRule compatibility_rule, const std::set<std::string> &installed_models)
{
    if (compatibility_rule == ForwardCompatibilitySubstitutionRule::EnableSystemSilent)
        // Loading system presets, don't log substitutions.
        compatibility_rule = ForwardCompatibilitySubstitutionRule::EnableSilent;
    else if (compatibility_rule == ForwardCompatibilitySubstitutionRule::EnableSilentDisableSystem)
        // Loading system presets, throw on unknown option value.
        compatibility_rule = ForwardCompatibilitySubstitutionRule::Disable;

    // Here the vendor specific read only Config Bundles are stored.
    boost::filesystem::path dir = (boost::filesystem::path(data_dir()) / "vendor").make_preferred();
    PresetsConfigSubstitutions substitutions;
    std::string errors_cummulative;
    bool first = true;

    // Deferred VendorProfiles for vendors without installed printers.
    // These are inserted after the first full-load vendor's reset() to avoid being wiped.
    VendorMap deferred_vendors;

    for (auto &dir_entry : boost::filesystem::directory_iterator(dir))
        if (Luminary::is_ini_file(dir_entry))
        {
            std::string name = dir_entry.path().filename().string();
            // Remove the .ini suffix.
            name.erase(name.size() - 4);
            // Filaments.ini is a standalone filament database, not a vendor bundle
            if (name == "Filaments")
                continue;

            // Determine if this vendor has any installed printers.
            // Vendors without installed printers only need VendorProfile data (bed models, textures).
            bool vendor_has_installed_printers = installed_models.empty(); // empty = load all (wizard/first run)
            if (!vendor_has_installed_printers)
            {
                try
                {
                    boost::property_tree::ptree tree;
                    boost::property_tree::read_ini(dir_entry.path().string(), tree);
                    VendorProfile vp = VendorProfile::from_ini(tree, dir_entry.path().string());
                    for (const auto &model : vp.models)
                        if (installed_models.count(model.id))
                        {
                            vendor_has_installed_printers = true;
                            break;
                        }
                    if (!vendor_has_installed_printers)
                    {
                        deferred_vendors.insert({vp.id, std::move(vp)});
                        continue;
                    }
                }
                catch (const std::exception &err)
                {
                    errors_cummulative += err.what();
                    errors_cummulative += "\n";
                    continue;
                }
            }

            try
            {
                // Full load for vendors with installed printers
                if (first)
                {
                    // Reset this PresetBundle and load the first vendor config.
                    append(substitutions, this->load_configbundle(dir_entry.path().string(), PresetBundle::LoadSystem,
                                                                  compatibility_rule)
                                              .first);
                    first = false;
                }
                else
                {
                    // Load the other vendor configs, merge them with this PresetBundle.
                    // Report duplicate profiles.
                    PresetBundle other;
                    append(substitutions, other
                                              .load_configbundle(dir_entry.path().string(), PresetBundle::LoadSystem,
                                                                 compatibility_rule)
                                              .first);
                    std::vector<std::string> duplicates = this->merge_presets(std::move(other));
                    // Skip duplicate warnings for local profiles - overlapping names are expected
                    if (!duplicates.empty() && !boost::algorithm::iends_with(name, "_local"))
                    {
                        errors_cummulative += "Vendor configuration file " + name +
                                              " contains the following presets with names used by other vendors: ";
                        for (size_t i = 0; i < duplicates.size(); ++i)
                        {
                            if (i > 0)
                                errors_cummulative += ", ";
                            errors_cummulative += duplicates[i];
                        }
                    }
                }
            }
            catch (const std::runtime_error &err)
            {
                errors_cummulative += err.what();
                errors_cummulative += "\n";
            }
        }
    if (first)
    {
        // No config bundle loaded, reset.
        this->reset(false);
    }

    // Insert deferred VendorProfiles now that reset() has already run
    this->vendors.insert(deferred_vendors.begin(), deferred_vendors.end());

    // Make all presets editable (no locked system presets)
    for (auto &preset : this->prints)
        preset.is_system = false;
    for (auto &preset : this->filaments)
        preset.is_system = false;
    for (auto &preset : this->printers)
        preset.is_system = false;

    this->update_system_maps();
    return std::make_pair(std::move(substitutions), errors_cummulative);
}

// Merge one vendor's presets with the other vendor's presets, report duplicates.
std::vector<std::string> PresetBundle::merge_presets(PresetBundle &&other)
{
    this->vendors.insert(other.vendors.begin(), other.vendors.end());
    std::vector<std::string> duplicate_prints = this->prints.merge_presets(std::move(other.prints), this->vendors);
    std::vector<std::string> duplicate_filaments = this->filaments.merge_presets(std::move(other.filaments),
                                                                                 this->vendors);
    std::vector<std::string> duplicate_printers = this->printers.merge_presets(std::move(other.printers),
                                                                               this->vendors);
    append(this->obsolete_presets.prints, std::move(other.obsolete_presets.prints));
    append(this->obsolete_presets.filaments, std::move(other.obsolete_presets.filaments));
    append(this->obsolete_presets.printers, std::move(other.obsolete_presets.printers));
    append(duplicate_prints, std::move(duplicate_filaments));
    append(duplicate_prints, std::move(duplicate_printers));
    return duplicate_prints;
}

void PresetBundle::update_system_maps()
{
    this->prints.update_map_system_profile_renamed();
    this->filaments.update_map_system_profile_renamed();
    this->printers.update_map_system_profile_renamed();

    update_alias_maps();
}

void PresetBundle::update_alias_maps()
{
    this->prints.update_map_alias_to_profile_name();
    this->filaments.update_map_alias_to_profile_name();
}

static inline std::string remove_ini_suffix(const std::string &name)
{
    std::string out = name;
    if (boost::iends_with(out, ".ini"))
        out.erase(out.end() - 4, out.end());
    return out;
}

// Set the "enabled" flag for printer vendors, printer models and printer variants
// based on the user configuration.
// If the "vendor" section is missing, enable all models and variants of the particular vendor.
void PresetBundle::load_installed_printers(const AppConfig &config)
{
    this->update_system_maps();
    for (auto &preset : printers)
        preset.set_visible_from_appconfig(config);
}

void PresetBundle::cache_extruder_filaments_names()
{
    for (ExtruderFilaments &extr_filaments : extruders_filaments)
        extr_filaments.cache_selected_name();
}

void PresetBundle::reset_extruder_filaments()
{
    // save previously cached selected names
    std::vector<std::string> names;
    for (const ExtruderFilaments &extr_filaments : extruders_filaments)
        names.push_back(extr_filaments.get_cached_selected_name());

    // Reset extruder_filaments and set names
    this->extruders_filaments.clear();
    for (size_t id = 0; id < names.size(); ++id)
        this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments, id, names[id]));
}

size_t PresetBundle::rename_cached_extruder_filament(const std::string &old_name, const std::string &new_name)
{
    size_t changed = 0;
    // An empty name is what a slot naming nothing holds, and an unchanged name moves no slot
    if (old_name.empty() || old_name == new_name)
        return changed;
    for (ExtruderFilaments &extr_filaments : extruders_filaments)
        if (extr_filaments.m_cached_selected_name == old_name)
        {
            extr_filaments.m_cached_selected_name = new_name;
            DBG_COUNT_LOAD("FILAMENT_RENAME_SLOTS_FOLLOWED");
            ++changed;
        }
    for (std::string &parked : m_parked_extruder_filaments)
        if (parked == old_name)
        {
            parked = new_name;
            DBG_COUNT_LOAD("FILAMENT_RENAME_SLOTS_FOLLOWED");
            ++changed;
        }
    return changed;
}

EditedFilamentAt PresetBundle::edited_filament_at(int extruder) const
{
    if (extruder < 0 || size_t(extruder) >= extruders_filaments.size())
        return EditedFilamentAt::NoSuchExtruder;
    // The same filament only for a slot that names one, and names both the selected and the edited preset
    const std::string slot_name = extruders_filaments[size_t(extruder)].get_selected_preset_name();
    if (!slot_name.empty() && slot_name == filaments.get_selected_preset_name() &&
        slot_name == filaments.get_edited_preset().name)
        return EditedFilamentAt::SameFilament;
    return EditedFilamentAt::OtherFilament;
}

int PresetBundle::realign_edited_filament(int extruder)
{
    if (extruder < 0 || size_t(extruder) < extruders_filaments.size())
        return extruder;
    if (extruders_filaments.empty())
        return -1;
    DBG_COUNT_LOAD("FILAMENT_EDITED_EXTRUDER_REMOVED");
    // A remaining extruder that holds the edited filament takes it with its unsaved edits
    for (size_t slot = 0; slot < extruders_filaments.size(); ++slot)
        if (edited_filament_at(int(slot)) == EditedFilamentAt::SameFilament)
            return int(slot);
    if (filaments.current_is_dirty())
        DBG_COUNT_LOAD("FILAMENT_EDITS_DROPPED_WITH_EXTRUDER");
    // The collection edits the first extruder's filament, visible or not, so the slice reads the settings of the
    // filament the slot names
    filaments.select_preset_by_name(extruders_filaments[0].get_selected_preset_name(), true, true);
    return 0;
}

bool PresetBundle::cut_drops_filament_edits(int extruder, size_t slot_count) const
{
    // No cut, no extruder known, or an extruder the cut keeps: nothing is dropped
    if (extruder < 0 || slot_count == 0 || slot_count >= extruders_filaments.size() || size_t(extruder) < slot_count)
        return false;
    if (!filaments.current_is_dirty())
        return false;
    // A remaining slot that names the edited filament takes it with its edits, as realign_edited_filament does
    for (size_t slot = 0; slot < slot_count; ++slot)
        if (edited_filament_at(int(slot)) == EditedFilamentAt::SameFilament)
            return false;
    return true;
}

const PresetCollection &PresetBundle::get_presets(Preset::Type type) const
{
    assert(type >= Preset::TYPE_PRINT && type <= Preset::TYPE_PRINTER);

    return type == Preset::TYPE_PRINT ? prints : type == Preset::TYPE_FILAMENT ? filaments : printers;
}

PresetCollection &PresetBundle::get_presets(Preset::Type type)
{
    return const_cast<PresetCollection &>(const_cast<const PresetBundle *>(this)->get_presets(type));
}

const std::string &PresetBundle::get_preset_name_by_alias(const Preset::Type &preset_type, const std::string &alias,
                                                          int extruder_id /*= -1*/)
{
    // there are not aliases for Printers profiles
    if (preset_type == Preset::TYPE_PRINTER || preset_type == Preset::TYPE_INVALID)
        return alias;

    if (preset_type == Preset::TYPE_FILAMENT)
        return extruders_filaments[extruder_id].get_preset_name_by_alias(alias);

    const PresetCollection &presets = get_presets(preset_type);

    return presets.get_preset_name_by_alias(alias);
}

const std::string &PresetBundle::get_preset_name_by_alias_invisible(const Preset::Type &preset_type,
                                                                    const std::string &alias) const
{
    // there are not aliases for Printers profiles
    if (preset_type == Preset::TYPE_PRINTER || preset_type == Preset::TYPE_INVALID)
        return alias;

    const PresetCollection &presets = preset_type == Preset::TYPE_PRINT ? prints : filaments;

    return presets.get_preset_name_by_alias_invisible(alias);
}

bool PresetBundle::revert_unselected_options(Preset::Type type, std::vector<std::string> unselected_options)
{
    PresetCollection &presets = get_presets(type);
    bool restored = false;

    // "extruders_count" names no option: for a printer the saved count comes back, and every returning extruder
    // takes its saved values (a plain resize would repeat the first extruder's)
    if (auto count_it = std::find(unselected_options.begin(), unselected_options.end(), "extruders_count");
        count_it != unselected_options.end())
    {
        unselected_options.erase(count_it);
        DynamicPrintConfig &edited = presets.get_edited_preset().config;
        const DynamicPrintConfig &saved = presets.get_selected_preset().config;
        const auto *edited_nozzles = edited.option<ConfigOptionFloats>("nozzle_diameter");
        const auto *saved_nozzles = saved.option<ConfigOptionFloats>("nozzle_diameter");
        if (type == Preset::TYPE_PRINTER && edited_nozzles != nullptr && saved_nozzles != nullptr &&
            edited_nozzles->size() != saved_nozzles->size())
        {
            const size_t edited_count = edited_nozzles->size();
            const size_t saved_count = saved_nozzles->size();
            for (const std::string &key : print_config_def.extruder_option_keys())
            {
                if (key == "default_filament_profile")
                    continue;
                ConfigOption *edited_option = edited.option(key);
                const ConfigOption *saved_option = saved.option(key);
                if (edited_option == nullptr || saved_option == nullptr || !edited_option->is_vector() ||
                    !saved_option->is_vector())
                    continue;
                auto *edited_vector = static_cast<ConfigOptionVectorBase *>(edited_option);
                edited_vector->resize(saved_count, saved_option);
                for (size_t i = edited_count; i < saved_count; ++i)
                    edited_vector->set_at(saved_option, i, i);
            }
            DBG_COUNT_LOAD("PRESET_SAVE_EXTRUDER_COUNT_KEPT");
            restored = true;
        }
    }

    // A key naming no defined option is skipped, so the copy below cannot throw
    for (auto it = unselected_options.begin(); it != unselected_options.end();)
    {
        if (presets.get_edited_preset().config.def()->get(PresetCollection::option_of_key(*it)) == nullptr)
        {
            DBG_COUNT_LOAD("PRESET_SAVE_UNDEFINED_OPTION_SKIPPED");
            it = unselected_options.erase(it);
        }
        else
            ++it;
    }

    // revert unselected options to the old values
    if (!unselected_options.empty())
        PresetCollection::apply_listed_options(presets.get_edited_preset().config, presets.get_selected_preset().config,
                                               unselected_options);
    return restored;
}

void PresetBundle::save_changes_for_preset(const std::string &new_name, Preset::Type type,
                                           const std::vector<std::string> &unselected_options, size_t filament_extruder)
{
    PresetCollection &presets = get_presets(type);

    const bool restored = revert_unselected_options(type, unselected_options);

    if (type == Preset::TYPE_PRINTER)
        copy_bed_model_and_texture_if_needed(presets.get_edited_preset().config);

    // The filament the collection edits and the filament of every slot, read before the save renames or
    // rebuilds the slots
    std::string edited_filament;
    std::vector<std::string> slot_filaments;
    if (type == Preset::TYPE_FILAMENT)
    {
        edited_filament = filaments.get_selected_preset_name();
        for (const ExtruderFilaments &extr_filaments : extruders_filaments)
            slot_filaments.push_back(extr_filaments.get_selected_preset_name());
        cache_extruder_filaments_names();
    }
    // Save the preset into Luminary::data_dir / presets / section_name / preset_name.ini
    if (presets.save_current_preset(new_name) && type == Preset::TYPE_FILAMENT)
        reset_extruder_filaments();
    // Mark the print & filament enabled if they are compatible with the currently selected preset.
    // If saving the preset changes compatibility with other presets, keep the now incompatible dependent presets selected, however with a "red flag" icon showing that they are no more compatible.
    update_compatible(PresetSelectCompatibleType::Never);

    // A restored extruder count gets one filament slot per nozzle again
    if (restored)
        update_multi_material_filament_presets();

    // The saved filament goes on the slot of the extruder it was edited for, when that slot held it
    if (type == Preset::TYPE_FILAMENT)
    {
        if (filament_extruder >= extruders_filaments.size())
            DBG_COUNT_LOAD("PRESET_SAVE_FILAMENT_EXTRUDER_OUT_OF_RANGE");
        else if (filament_extruder >= slot_filaments.size() || slot_filaments[filament_extruder] != edited_filament)
            DBG_COUNT_LOAD("PRESET_SAVE_FILAMENT_NOT_ON_EXTRUDER");
        else
            set_filament_preset(filament_extruder, filaments.get_selected_preset_name());
    }
}

bool PresetBundle::transfer_and_save(Preset::Type type, const std::string &preset_from_name,
                                     const std::string &preset_to_name, const std::string &preset_new_name,
                                     const std::vector<std::string> &options)
{
    if (options.empty())
        return false;

    PresetCollection &presets = get_presets(type);

    const Preset *preset_to = presets.find_preset(preset_to_name, false, false);
    if (!preset_to)
        return false;

    // Find the preset with a new_name or create a new one,
    // initialize it with the preset_to config.
    Preset &preset = presets.get_preset_with_name(preset_new_name, preset_to);
    if (preset.is_default || preset.is_external || preset.is_system)
        // Cannot overwrite the default preset.
        return false;

    // Apply options from the preset_from_name.
    const Preset *preset_from = presets.find_preset(preset_from_name, false, false);
    if (!preset_from)
        return false;
    PresetCollection::apply_listed_options(preset.config, preset_from->config, options);

    if (type == Preset::TYPE_FILAMENT)
        cache_extruder_filaments_names();

    // Store new_name preset to disk.
    preset.save();

    // Mark the print & filament enabled if they are compatible with the currently selected preset.
    // If saving the preset changes compatibility with other presets, keep the now incompatible dependent presets selected, however with a "red flag" icon showing that they are no more compatible.
    update_compatible(PresetSelectCompatibleType::Never);

    if (type == Preset::TYPE_PRINTER)
        copy_bed_model_and_texture_if_needed(preset.config);

    if (type == Preset::TYPE_FILAMENT)
    {
        reset_extruder_filaments();
    }

    return true;
}

void PresetBundle::load_installed_filaments(AppConfig &config)
{
    if (!config.has_section(AppConfig::SECTION_FILAMENTS))
    {
        // Compatibility with older versions where the filament profiles were not installable yet.
        // Find all filament profiles, which are compatible with installed printers, and act as if these filament profiles
        // were installed.
        std::unordered_set<const Preset *> compatible_filaments;
        for (const Preset &printer : printers)
            if (printer.is_visible && printer.printer_technology() == ptFFF)
            {
                const PresetWithVendorProfile printer_with_vendor_profile = printers.get_preset_with_vendor_profile(
                    printer);
                for (const Preset &filament : filaments)
                    if (filament.is_system &&
                        is_compatible_with_printer(filaments.get_preset_with_vendor_profile(filament),
                                                   printer_with_vendor_profile))
                        compatible_filaments.insert(&filament);
            }
        // and mark these filaments as installed, therefore this code will not be executed at the next start of the application.
        for (const auto &filament : compatible_filaments)
            config.set(AppConfig::SECTION_FILAMENTS, filament->name, "1");
    }

    for (auto &preset : filaments)
        preset.set_visible_from_appconfig(config);
}

// Load selections (current print, current filaments, current printer) from config.ini
// This is done on application start up or after updates are applied.
void PresetBundle::load_selections(AppConfig &config,
                                   const PresetPreferences &preferred_selection /* = PresetPreferences()*/)
{
    // Update visibility of presets based on application vendor / model / variant configuration.
    this->load_installed_printers(config);

    // Update visibility of filament presets
    this->load_installed_filaments(config);

    // Parse the initial print / filament / printer profile names.
    std::string initial_print_profile_name = remove_ini_suffix(config.get("presets", "print"));
    std::string initial_filament_profile_name = remove_ini_suffix(config.get("presets", "filament"));
    std::string initial_printer_profile_name = remove_ini_suffix(config.get("presets", "printer"));

    // Activate print / filament / printer profiles from either the config,
    // or from the preferred_model_id suggestion passed in by ConfigWizard.
    // If the printer profile enumerated by the config are not visible, select an alternate preset.
    // Do not select alternate profiles for the print / filament profiles as those presets
    // will be selected by the following call of this->update_compatible(PresetSelectCompatibleType::Always).

    const Preset *initial_printer = printers.find_preset(initial_printer_profile_name);
    // If executed due to a Config Wizard update, preferred_printer contains the first newly installed printer, otherwise nullptr.
    const Preset *preferred_printer = printers.find_system_preset_by_model_and_variant(
        preferred_selection.printer_model_id, preferred_selection.printer_variant);
    printers.select_preset_by_name(preferred_printer ? preferred_printer->name : initial_printer_profile_name, true);

    // Selects the profile, leaves it to -1 if the initial profile name is empty or if it was not found.
    prints.select_preset_by_name_strict(initial_print_profile_name);
    filaments.select_preset_by_name_strict(initial_filament_profile_name);

    // Load the names of the other filament profiles selected for a multi-material printer.
    // The possibly excessive filament names will be later removed with this->update_multi_material_filament_presets().
    this->extruders_filaments.clear();
    this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments));
    for (unsigned int i = 1; i < 1000; ++i)
    {
        char name[64];
        sprintf(name, "filament_%u", i);
        if (!config.has("presets", name))
            break;
        this->extruders_filaments.emplace_back(
            ExtruderFilaments(&filaments, i, remove_ini_suffix(config.get("presets", name))));
    }

    // ! update MM filaments presets before update compatibility
    this->update_multi_material_filament_presets();
    // Update visibility of presets based on their compatibility with the active printer.
    // Always try to select a compatible print and filament preset to the current printer preset,
    // as the application may have been closed with an active "external" preset, which does not
    // exist.
    this->update_compatible(PresetSelectCompatibleType::Always);

    if (initial_printer != nullptr && (preferred_printer == nullptr || initial_printer == preferred_printer))
    {
        // Don't run the following code, as we want to activate default filament profiles when installing and selecting a new printer.
        // Only run this code if just a filament was installed by Config Wizard for an active Printer.
        if (!preferred_selection.filament.empty())
        {
            const std::string &preferred_preset_name = get_preset_name_by_alias(Preset::Type::TYPE_FILAMENT,
                                                                                preferred_selection.filament, 0);
            ExtruderFilaments &extruder_frst = this->extruders_filaments.front();
            if (auto it = extruder_frst.find_filament_internal(preferred_preset_name);
                it != extruder_frst.end() && it->preset->is_visible && it->is_compatible)
            {
                if (extruder_frst.select_filament(preferred_preset_name))
                    filaments.select_preset_by_name_strict(preferred_preset_name);
            }
        }
    }

    // Parse the initial physical printer name.
    std::string initial_physical_printer_name = remove_ini_suffix(config.get("presets", "physical_printer"));

    // Activate physical printer from the config
    if (!initial_physical_printer_name.empty())
        physical_printers.select_printer(initial_physical_printer_name);
}

// Export selections (current print, current filaments, current printer) into config.ini
void PresetBundle::export_selections(AppConfig &config)
{
    assert(this->printers.get_edited_preset().printer_technology() != ptFFF || extruders_filaments.size() >= 1);
    // All filament selections are saved in extruder_filaments, for single and multi material printers
    // alike, so filaments and extruders_filaments need no cross check here.
    config.clear_section("presets");
    config.set("presets", "print", prints.get_selected_preset_name());
    if (!extruders_filaments.empty())
        config.set("presets", "filament", extruders_filaments.front().get_selected_preset_name());
    for (unsigned i = 1; i < extruders_filaments.size(); ++i)
    {
        char name[64];
        sprintf(name, "filament_%u", i);
        config.set("presets", name, extruders_filaments[i].get_selected_preset_name());
    }

    config.set("presets", "printer", printers.get_selected_preset_name());
    config.set("presets", "physical_printer", physical_printers.get_selected_full_printer_name());
}

DynamicPrintConfig PresetBundle::full_config() const
{
    return this->full_fff_config();
}

DynamicPrintConfig PresetBundle::full_config_secure() const
{
    DynamicPrintConfig config = this->full_config();
    // Drop the print host credentials carried by older printer profiles.
    config.erase("print_host");
    config.erase("printhost_apikey");
    config.erase("printhost_cafile");
    return config;
}

DynamicPrintConfig PresetBundle::full_fff_config() const
{
    DynamicPrintConfig out;
    out.apply(FullPrintConfig::defaults());
    out.apply(this->prints.get_edited_preset().config);
    // Add the default filament preset to have the "filament_preset_id" defined.
    out.apply(this->filaments.default_preset().config);
    out.apply(this->printers.get_edited_preset().config);
    out.apply(this->project_config);
    // The installed bed type's name and Z offset. This config is rebuilt on every change, so it counts
    // nothing; the console's loader counts.
    resolve_bed_type_into(out, false);
    // The nozzle list and each extruder's installed nozzle agree, counted by the loaders only, as above
    normalize_nozzles_into(out);

    auto *nozzle_diameter = dynamic_cast<const ConfigOptionFloats *>(out.option("nozzle_diameter"));
    size_t num_extruders = nozzle_diameter->values.size();
    // Collect the "compatible_printers_condition" and "inherits" values over all presets (print, filaments, printers) into a single vector.
    std::vector<std::string> compatible_printers_condition;
    std::vector<std::string> compatible_prints_condition;
    std::vector<std::string> inherits;
    compatible_printers_condition.emplace_back(this->prints.get_edited_preset().compatible_printers_condition());
    inherits.emplace_back(this->prints.get_edited_preset().inherits());

    if (num_extruders <= 1)
    {
        out.apply(this->filaments.get_edited_preset().config);
        compatible_printers_condition.emplace_back(this->filaments.get_edited_preset().compatible_printers_condition());
        compatible_prints_condition.emplace_back(this->filaments.get_edited_preset().compatible_prints_condition());
        inherits.emplace_back(this->filaments.get_edited_preset().inherits());
    }
    else
    {
        // Retrieve filament presets and build a single config object for them.
        // First collect the filament configurations based on the user selection of this->filament_presets.
        // Here this->filaments.find_preset() and this->filaments.first_visible() return the edited copy of the preset if active.
        std::vector<const DynamicPrintConfig *> filament_configs;
        for (const auto &extr_filaments : this->extruders_filaments)
            filament_configs.emplace_back(
                &this->filaments.find_preset(extr_filaments.get_selected_preset_name(), true)->config);
        while (filament_configs.size() < num_extruders)
            filament_configs.emplace_back(&this->filaments.first_visible().config);
        for (const DynamicPrintConfig *cfg : filament_configs)
        {
            // The compatible_prints/printers_condition() returns a reference to configuration key, which may not yet exist.
            DynamicPrintConfig &cfg_rw = *const_cast<DynamicPrintConfig *>(cfg);
            compatible_printers_condition.emplace_back(Preset::compatible_printers_condition(cfg_rw));
            compatible_prints_condition.emplace_back(Preset::compatible_prints_condition(cfg_rw));
            inherits.emplace_back(Preset::inherits(cfg_rw));
        }
        // Option values to set a ConfigOptionVector from.
        std::vector<const ConfigOption *> filament_opts(num_extruders, nullptr);
        // loop through options and apply them to the resulting config.
        for (const t_config_option_key &key : this->filaments.default_preset().config.keys())
        {
            if (key == "compatible_prints" || key == "compatible_printers")
                continue;
            // Get a destination option.
            ConfigOption *opt_dst = out.option(key, false);
            // The filament script list is one list for the print, taken from the first extruder's filament. Every
            // other list, the ramming parameters included, holds one entry per extruder from that extruder's filament.
            if (opt_dst->is_scalar() || key == "preprocessing_scripts_filament")
            {
                // Get an option, do not create if it does not exist.
                const ConfigOption *opt_src = filament_configs.front()->option(key);
                if (opt_src != nullptr)
                    opt_dst->set(opt_src);
            }
            else
            {
                // Setting a vector value from all filament_configs.
                for (size_t i = 0; i < filament_opts.size(); ++i)
                    filament_opts[i] = filament_configs[i]->option(key);
                static_cast<ConfigOptionVectorBase *>(opt_dst)->set(filament_opts);
            }
        }
    }

    // Don't store the "compatible_printers_condition" for the printer profile, there is none.
    inherits.emplace_back(this->printers.get_edited_preset().inherits());

    // These value types clash between the print and filament profiles. They should be renamed.
    out.erase("compatible_prints");
    out.erase("compatible_prints_condition");
    out.erase("compatible_printers");
    out.erase("compatible_printers_condition");
    out.erase("inherits");

    static const char *keys[] = {"perimeter", "infill", "solid_infill", "support_material",
                                 "support_material_interface"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
    {
        std::string key = std::string(keys[i]) + "_extruder";
        auto *opt = dynamic_cast<ConfigOptionInt *>(out.option(key, false));
        assert(opt != nullptr);
        opt->value = boost::algorithm::clamp<int>(opt->value, 0, int(num_extruders));
    }

    out.option<ConfigOptionString>("print_settings_id", true)->value = this->prints.get_selected_preset_name();
    auto &filament_settings_id = out.option<ConfigOptionStrings>("filament_settings_id", true)->values;
    filament_settings_id.clear();
    for (const auto &extr_filaments : this->extruders_filaments)
        filament_settings_id.emplace_back(extr_filaments.get_selected_preset_name());
    out.option<ConfigOptionString>("printer_settings_id", true)->value = this->printers.get_selected_preset_name();
    out.option<ConfigOptionString>("physical_printer_settings_id", true)->value =
        this->physical_printers.get_selected_printer_name();

    // Serialize the collected "compatible_printers_condition" and "inherits" fields.
    // There will be 1 + num_exturders fields for "inherits" and 2 + num_extruders for "compatible_printers_condition" stored.
    // The vector will not be stored if all fields are empty strings.
    auto add_if_some_non_empty = [&out](std::vector<std::string> &&values, const std::string &key)
    {
        bool nonempty = false;
        for (const std::string &v : values)
            if (!v.empty())
            {
                nonempty = true;
                break;
            }
        if (nonempty)
            out.set_key_value(key, new ConfigOptionStrings(std::move(values)));
    };
    add_if_some_non_empty(std::move(compatible_printers_condition), "compatible_printers_condition_cummulative");
    add_if_some_non_empty(std::move(compatible_prints_condition), "compatible_prints_condition_cummulative");
    add_if_some_non_empty(std::move(inherits), "inherits_cummulative");

    out.option<ConfigOptionEnumGeneric>("printer_technology", true)->value = ptFFF;
    return out;
}

// Load an external config file containing the print, filament and printer presets.
// Instead of a config file, a G-code may be loaded containing the full set of parameters.
// In the future the configuration will likely be read from an AMF file as well.
// If the file is loaded successfully, its print / filament / printer profiles will be activated.
ConfigSubstitutions PresetBundle::load_config_file(const std::string &path,
                                                   ForwardCompatibilitySubstitutionRule compatibility_rule,
                                                   size_t *capped_extruders)
{
    // A config bundle never reaches load_config_file_config, so what an earlier load left is dropped here
    m_bed_type_installed_by_file.reset();
    tmp_installed_presets.clear();
    if (capped_extruders != nullptr)
        *capped_extruders = 0;
    if (is_gcode_file(path))
    {
        FILE *file = boost::nowide::fopen(path.c_str(), "rb");
        if (file == nullptr)
            throw Luminary::RuntimeError(format("Error opening file %1%", path));
        std::vector<std::byte> cs_buffer(65536);
        const bool is_binary = bgcode::core::is_valid_binary_gcode(*file, true, cs_buffer.data(), cs_buffer.size()) ==
                               bgcode::core::EResult::Success;
        fclose(file);

        // Loaded on its own first, so the composite upgrades see only the keys the file carries, then
        // laid over the full defaults.
        DynamicPrintConfig loaded;
        ConfigSubstitutions config_substitutions = is_binary
                                                       ? loaded.load_from_binary_gcode_file(path, compatibility_rule)
                                                       : loaded.load_from_gcode_file(path, compatibility_rule);
        DynamicPrintConfig config;
        config.apply(FullPrintConfig::defaults());
        config.apply(loaded);
        // A file with no build plate list leaves the plates of the printer it is laid over as they are
        this->printers.keep_bed_types_of_named_preset(config);
        if (const size_t capped = Preset::normalize(config); capped_extruders != nullptr)
            *capped_extruders = capped;
        load_config_file_config(path, true, std::move(config));
        return config_substitutions;
    }

    // 1) Try to load the config file into a boost property tree.
    boost::property_tree::ptree tree;
    try
    {
        boost::nowide::ifstream ifs(path);
        boost::property_tree::read_ini(ifs, tree);
    }
    catch (const std::ifstream::failure &err)
    {
        throw Luminary::RuntimeError(std::string("The Config Bundle cannot be loaded: ") + path +
                                     "\n\tReason: " + err.what());
    }
    catch (const boost::property_tree::file_parser_error &err)
    {
        throw Luminary::RuntimeError(format("Failed loading the Config Bundle \"%1%\": %2% at line %3%", err.filename(),
                                            err.message(), err.line()));
    }
    catch (const std::runtime_error &err)
    {
        throw Luminary::RuntimeError(std::string("Failed loading the preset file: ") + path +
                                     "\n\tReason: " + err.what());
    }

    // 2) Continue based on the type of the configuration file.
    ConfigFileType config_file_type = guess_config_file_type(tree);
    ConfigSubstitutions config_substitutions;
    try
    {
        switch (config_file_type)
        {
        case CONFIG_FILE_TYPE_UNKNOWN:
            throw Luminary::RuntimeError(std::string("Unknown configuration file type: ") + path);
        case CONFIG_FILE_TYPE_APP_CONFIG:
            throw Luminary::RuntimeError(std::string("Invalid configuration file: ") + path +
                                         ". This is an application config file.");
        case CONFIG_FILE_TYPE_CONFIG:
        {
            // Loaded on its own first, so the composite upgrades see only the keys the file carries,
            // then laid over the full defaults.
            DynamicPrintConfig loaded;
            config_substitutions = loaded.load(tree, compatibility_rule);
            DynamicPrintConfig config;
            config.apply(FullPrintConfig::defaults());
            config.apply(loaded);
            // A file with no build plate list leaves the plates of the printer it is laid over as they are
            this->printers.keep_bed_types_of_named_preset(config);
            if (const size_t capped = Preset::normalize(config); capped_extruders != nullptr)
                *capped_extruders = capped;
            load_config_file_config(path, true, std::move(config));
            return config_substitutions;
        }
        case CONFIG_FILE_TYPE_CONFIG_BUNDLE:
            return load_config_file_config_bundle(path, tree, compatibility_rule);
        }
    }
    catch (const ConfigurationError &e)
    {
        throw Luminary::RuntimeError(format("Invalid configuration file %1%: %2%", path, e.what()));
    }

    // This shall never happen. Suppres compiler warnings.
    assert(false);
    return ConfigSubstitutions{};
}

// A project carries its printer's nozzle list and the identity of the nozzle installed on each
// extruder. The project's entries whose identity the matched printer preset's list lacks are appended
// to it, in the project's order. Both copies take the union. The edited copy keeps the project's
// installed identities; the saved copy takes them only on an extruder whose diameter and high-flow
// flag are the edited copy's, so it never holds an identity its own facts do not have. Neither the
// list nor a nozzle the project installed on the same facts shows as a modification of the printer,
// and both copies keep them until the profile is next saved.
static void merge_project_nozzles(PresetCollection &printers, const DynamicPrintConfig &project)
{
    const ConfigOptionStrings *project_records = project.option<ConfigOptionStrings>("nozzles");
    if (project_records == nullptr || printers.get_selected_idx() == size_t(-1))
        return;
    Preset &saved = printers.get_selected_preset();
    Preset &edited = printers.get_edited_preset();
    if (!saved.config.has("nozzle_diameter") || !edited.config.has("nozzle_diameter"))
        return;

    const ConfigOptionStrings *preset_records = saved.config.option<ConfigOptionStrings>("nozzles");
    std::vector<Nozzle> merged =
        parse_nozzles(preset_records != nullptr ? preset_records->values : std::vector<std::string>()).nozzles;
    NozzleList from_project = parse_nozzles(project_records->values);
    for (Nozzle &entry : from_project.nozzles)
    {
        if (find_nozzle(merged, entry.diameter, entry.high_flow, entry.hardened, entry.identifier) != nullptr)
            continue;
        if (merged.size() >= kMaxNozzles)
            break;
        merged.push_back(std::move(entry));
    }

    // An extruder whose identity the union lacks gets its entry here
    edited.config.option<ConfigOptionStrings>("nozzles", true)->values = serialize_nozzles(merged);
    std::vector<Nozzle> list;
    normalize_nozzles_into(edited.config, &list);
    std::vector<std::string> records = serialize_nozzles(list);
    edited.config.option<ConfigOptionStrings>("nozzles", true)->values = records;
    saved.config.option<ConfigOptionStrings>("nozzles", true)->values = std::move(records);

    const std::vector<double> &saved_diameters = saved.config.option<ConfigOptionFloats>("nozzle_diameter")->values;
    const std::vector<double> &edited_diameters = edited.config.option<ConfigOptionFloats>("nozzle_diameter")->values;
    const ConfigOptionBools *saved_high_flow = saved.config.option<ConfigOptionBools>("nozzle_high_flow");
    const ConfigOptionBools *edited_high_flow = edited.config.option<ConfigOptionBools>("nozzle_high_flow");
    // Read as the engine reads a per-extruder flag: a short vector repeats its first value
    auto high_flow_at = [](const ConfigOptionBools *flags, size_t i)
    {
        return flags != nullptr && !flags->values.empty() && flags->get_at(i);
    };
    const std::vector<std::string> &edited_identifiers =
        edited.config.option<ConfigOptionStrings>("nozzle", true)->values;
    const std::vector<unsigned char> &edited_hardened =
        edited.config.option<ConfigOptionBools>("nozzle_hardened", true)->values;
    std::vector<std::string> &saved_identifiers = saved.config.option<ConfigOptionStrings>("nozzle", true)->values;
    std::vector<unsigned char> &saved_hardened = saved.config.option<ConfigOptionBools>("nozzle_hardened", true)->values;
    const size_t extruders = std::min({saved_diameters.size(), edited_diameters.size(), edited_identifiers.size(),
                                       edited_hardened.size(), saved_identifiers.size(), saved_hardened.size()});
    for (size_t i = 0; i < extruders; ++i)
        if (std::abs(saved_diameters[i] - edited_diameters[i]) <= kNozzleDiameterTolerance &&
            high_flow_at(saved_high_flow, i) == high_flow_at(edited_high_flow, i))
        {
            saved_identifiers[i] = edited_identifiers[i];
            saved_hardened[i] = edited_hardened[i];
        }
    printers.update_dirty();
}

// A project carries its printer's build plate list and the name of the installed plate. The matched
// printer preset keeps every entry it has, in its order, with its own spelling and Z offset: a plate's
// offset is a calibration of this printer, so opening a project never changes it. The project's
// entries whose names the printer lacks follow in the project's order with the project's offsets, up
// to the list limit. Both copies take the merged list and the project's installed plate: the modified
// flag compares the two copies whole, so they must agree for neither to show as a modification of the
// printer. A project with no list changes nothing.
// Returns, without the file's name, the plate the project installed when it is not the plate the Build
// plate row showed for that printer before the load: shown_plate when the load ends on shown_printer, the
// printer that was selected, and the stored copy's plate for any other. A printer the load made visible
// returns nothing: nobody chose or saw its plate.
static std::optional<BedTypeInstalledByFile> merge_project_bed_types(PresetCollection &printers,
                                                                     const DynamicPrintConfig &project,
                                                                     const std::string &shown_printer,
                                                                     const std::string &shown_plate, bool made_visible)
{
    if (!has_bed_type_list(project) || printers.get_selected_idx() == size_t(-1))
        return std::nullopt;
    const ConfigOptionStrings *project_records = project.option<ConfigOptionStrings>("bed_types");
    Preset &saved = printers.get_selected_preset();
    Preset &edited = printers.get_edited_preset();

    const ConfigOptionStrings *preset_records = saved.config.option<ConfigOptionStrings>("bed_types");
    const std::vector<BedType> from_preset =
        parse_bed_types(preset_records != nullptr ? preset_records->values : std::vector<std::string>()).types;
    // The plate the Build plate row showed for this printer before the load. The stored copy has not changed yet: the
    // load writes a file's keys into the edited copy only.
    std::string shown = shown_plate;
    if (saved.name != shown_printer)
    {
        const ConfigOptionString *preset_installed = saved.config.option<ConfigOptionString>("bed_type");
        const std::string_view preset_name = preset_installed != nullptr ? std::string_view(preset_installed->value)
                                                                         : std::string_view();
        shown = resolve_bed_type(from_preset, preset_name, nullptr).name;
    }
    const std::vector<BedType> from_project = parse_bed_types(project_records->values).types;

    // find_bed_type matches a name as the list keys it: trimmed, ignoring ASCII case. A plate the printer
    // already has keeps the printer's offset, and a different offset in the project is counted and dropped
    std::vector<BedType> merged = from_preset;
    for (const BedType &entry : from_preset)
    {
        const BedType *same = find_bed_type(from_project, entry.name);
        if (same != nullptr && same->z_offset != entry.z_offset)
            DBG_COUNT_LOAD("BED_TYPE_PRINTER_OFFSET_KEPT");
    }
    for (const BedType &entry : from_project)
    {
        if (find_bed_type(merged, entry.name) != nullptr)
            continue;
        if (merged.size() >= kMaxBedTypes)
            break;
        merged.push_back(entry);
    }

    const ConfigOptionString *project_installed = project.option<ConfigOptionString>("bed_type");
    const std::string_view project_name = project_installed != nullptr ? std::string_view(project_installed->value)
                                                                       : std::string_view();
    const BedType installed = resolve_bed_type(merged, project_name, nullptr);
    std::vector<std::string> records = serialize_bed_types(merged);
    edited.config.option<ConfigOptionStrings>("bed_types", true)->values = records;
    saved.config.option<ConfigOptionStrings>("bed_types", true)->values = std::move(records);
    edited.config.option<ConfigOptionString>("bed_type", true)->value = installed.name;
    saved.config.option<ConfigOptionString>("bed_type", true)->value = installed.name;
    printers.update_dirty();

    if (made_visible || bed_type_names_equal(installed.name, shown))
        return std::nullopt;
    DBG_COUNT_LOAD("BED_TYPE_INSTALLED_BY_FILE");
    BedTypeInstalledByFile record;
    record.printer = saved.name;
    record.installed = installed;
    record.replaced = shown;
    return record;
}

std::optional<BedTypeInstalledByFile> PresetBundle::take_bed_type_installed_by_file()
{
    return std::exchange(m_bed_type_installed_by_file, std::nullopt);
}

// Load a config file from a boost property_tree. This is a private method called from load_config_file.
// is_external == false on if called from ConfigWizard
void PresetBundle::load_config_file_config(const std::string &name_or_path, bool is_external,
                                           DynamicPrintConfig &&config)
{
    tmp_installed_presets.clear();
    m_bed_type_installed_by_file.reset();

    // The "compatible_printers" field should not have been exported into a config.ini or a G-code anyway,
    // but some legacy versions did.
    {
        ConfigOption *opt_compatible = config.optptr("compatible_printers");
        if (opt_compatible != nullptr)
        {
            assert(opt_compatible->type() == coStrings);
            if (opt_compatible->type() == coStrings)
                static_cast<ConfigOptionStrings *>(opt_compatible)->values.clear();
        }
    }

    size_t num_extruders = std::min(config.option<ConfigOptionFloats>("nozzle_diameter")->values.size(),
                                    config.option<ConfigOptionFloats>("filament_diameter")->values.size());
    // Make a copy of the "compatible_printers_condition_cummulative" and "inherits_cummulative" vectors, which
    // accumulate values over all presets (print, filaments, printers).
    // These values will be distributed into their particular presets when loading.
    std::vector<std::string> compatible_printers_condition_values = std::move(
        config.option<ConfigOptionStrings>("compatible_printers_condition_cummulative", true)->values);
    std::vector<std::string> compatible_prints_condition_values = std::move(
        config.option<ConfigOptionStrings>("compatible_prints_condition_cummulative", true)->values);
    std::vector<std::string> inherits_values = std::move(
        config.option<ConfigOptionStrings>("inherits_cummulative", true)->values);
    std::string &compatible_printers_condition = Preset::compatible_printers_condition(config);
    std::string &compatible_prints_condition = Preset::compatible_prints_condition(config);
    std::string &inherits = Preset::inherits(config);
    compatible_printers_condition_values.resize(num_extruders + 2, std::string());
    compatible_prints_condition_values.resize(num_extruders, std::string());
    inherits_values.resize(num_extruders + 2, std::string());
    // The "default_filament_profile" will be later extracted into the printer profile.
    config.option<ConfigOptionString>("default_print_profile", true);
    config.option<ConfigOptionStrings>("default_filament_profile", true);

    // 1) Create a name from the file name.
    // Keep the suffix (.ini, .gcode, .amf, .3mf etc) to differentiate it from the normal profiles.
    std::string name = is_external ? boost::filesystem::path(name_or_path).filename().string() : name_or_path;

    // 2) If the loading succeeded, split and load the config into print / filament / printer settings.
    // First load the print and printer presets.

    std::set<std::string> &tmp_installed_presets_ref = tmp_installed_presets;
    // Returns whether the load made a preset visible that the user did not have on screen
    auto load_preset = [&config, &inherits, &inherits_values, &compatible_printers_condition,
                        &compatible_printers_condition_values, &compatible_prints_condition,
                        &compatible_prints_condition_values, is_external, &name, &name_or_path,
                        &tmp_installed_presets_ref](PresetCollection &presets, size_t idx, const std::string &key)
    {
        // Split the "compatible_printers_condition" and "inherits" values one by one from a single vector to the print & printer profiles.
        inherits = inherits_values[idx];
        compatible_printers_condition = compatible_printers_condition_values[idx];
        if (idx > 0 && idx - 1 < compatible_prints_condition_values.size())
            compatible_prints_condition = compatible_prints_condition_values[idx - 1];
        if (is_external)
        {
            ExternalPreset ext_preset = presets.load_external_preset(name_or_path, name, config.opt_string(key, true),
                                                                     config);
            if (ext_preset.is_installed)
                tmp_installed_presets_ref.emplace(ext_preset.preset->name);
            return ext_preset.is_installed;
        }
        presets.load_preset(presets.path_from_name(name), name, config).save();
        return false;
    };

    {
        load_preset(this->prints, 0, "print_settings_id");
        // The plate the Build plate row shows before the printer's load, which rebuilds the selected printer's
        // edited copy from its stored one
        const std::string shown_printer = this->printers.get_selected_preset_name();
        std::string shown_plate;
        if (!shown_printer.empty())
        {
            const DynamicPrintConfig &shown = this->printers.get_edited_preset().config;
            const ConfigOptionStrings *shown_records = shown.option<ConfigOptionStrings>("bed_types");
            const ConfigOptionString *shown_installed = shown.option<ConfigOptionString>("bed_type");
            const BedTypeList shown_list = parse_bed_types(shown_records != nullptr ? shown_records->values
                                                                                    : std::vector<std::string>());
            const std::string_view shown_name = shown_installed != nullptr ? std::string_view(shown_installed->value)
                                                                           : std::string_view();
            shown_plate = resolve_bed_type(shown_list.types, shown_name, nullptr).name;
        }
        const bool printer_made_visible = load_preset(this->printers, num_extruders + 1, "printer_settings_id");
        if (is_external)
        {
            merge_project_nozzles(this->printers, config);
            m_bed_type_installed_by_file = merge_project_bed_types(this->printers, config, shown_printer, shown_plate,
                                                                   printer_made_visible);
            if (m_bed_type_installed_by_file)
                m_bed_type_installed_by_file->file = name;
        }

        // 3) Now load the filaments. If there are multiple filament presets, split them and load them.
        auto old_filament_profile_names = config.option<ConfigOptionStrings>("filament_settings_id", true);
        old_filament_profile_names->values.resize(num_extruders, std::string());

        this->extruders_filaments.clear();
        this->m_parked_extruder_filaments.clear();
        if (num_extruders <= 1)
        {
            // Split the "compatible_printers_condition" and "inherits" from the cummulative vectors to separate filament presets.
            inherits = inherits_values[1];
            compatible_printers_condition = compatible_printers_condition_values[1];
            compatible_prints_condition = compatible_prints_condition_values.front();
            Preset *loaded = nullptr;
            if (is_external)
            {
                ExternalPreset ext_preset = this->filaments.load_external_preset(
                    name_or_path, name, old_filament_profile_names->values.front(), config);
                loaded = ext_preset.preset;
                if (ext_preset.is_installed)
                    tmp_installed_presets.emplace(ext_preset.preset->name);
            }
            else
            {
                // called from Config Wizard.
                loaded = &this->filaments.load_preset(this->filaments.path_from_name(name), name, config);
                loaded->save();
            }
            this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments));
        }
        else
        {
            assert(is_external);
            // Split the filament presets, load each of them separately.
            std::vector<DynamicPrintConfig> configs(num_extruders, this->filaments.default_preset().config);
            // loop through options and scatter them into configs.
            for (const t_config_option_key &key : this->filaments.default_preset().config.keys())
            {
                const ConfigOption *other_opt = config.option(key);
                if (other_opt == nullptr)
                    continue;
                if (other_opt->is_scalar())
                {
                    for (size_t i = 0; i < configs.size(); ++i)
                        configs[i].option(key, false)->set(other_opt);
                }
                else if (key != "compatible_printers" && key != "compatible_prints")
                {
                    for (size_t i = 0; i < configs.size(); ++i)
                        static_cast<ConfigOptionVectorBase *>(configs[i].option(key, false))->set_at(other_opt, 0, i);
                }
            }
            // Load the configs into this->filaments and make them active.
            std::vector<std::string> extr_names = std::vector<std::string>(configs.size());
            bool any_modified = false;
            for (int i = 0; i < (int) configs.size(); i++)
            {
                DynamicPrintConfig &cfg = configs[i];
                // Split the "compatible_printers_condition" and "inherits" from the cummulative vectors to separate filament presets.
                cfg.opt_string("compatible_printers_condition", true) = compatible_printers_condition_values[i + 1];
                cfg.opt_string("compatible_prints_condition", true) = compatible_prints_condition_values[i];
                cfg.opt_string("inherits", true) = inherits_values[i + 1];
                // Load all filament presets, but only select the first one in the preset dialog.
                auto [loaded, modified, installed] = this->filaments.load_external_preset(
                    name_or_path, name,
                    (i < int(old_filament_profile_names->values.size())) ? old_filament_profile_names->values[i] : "",
                    std::move(cfg),
                    any_modified ? PresetCollection::LoadAndSelect::Never
                                 : PresetCollection::LoadAndSelect::OnlyIfModified);
                any_modified |= modified;
                extr_names[i] = loaded->name;
                if (installed)
                    tmp_installed_presets.emplace(loaded->name);
            }

            // The edited filament is the first extruder's unless load_external_preset selected a
            // modified filament for another extruder above (only one preset can carry the
            // project's modifications). load_external_preset selects an unmodified filament only
            // when inserting the new presets moved the selected index (selected and edited names
            // then differ), so the first extruder is selected by name here in every other case;
            // otherwise the filament tab keeps the preset of the previous project and the first
            // extruder follows it instead of the project.
            if (!any_modified)
            {
                if (this->filaments.get_selected_preset_name() != extr_names[0] ||
                    this->filaments.get_edited_preset().name != extr_names[0])
                    this->filaments.select_preset_by_name(extr_names[0], true, true);
            }
            else if (this->filaments.get_selected_preset_name() != this->filaments.get_edited_preset().name)
                this->filaments.select_preset_by_name(extr_names[0], true);

            // create extruders_filaments only when all filaments are loaded
            for (size_t id = 0; id < extr_names.size(); ++id)
                this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments, id, extr_names[id]));
        }

        // 4) Load the project config values (the per extruder wipe matrix etc).
        this->project_config.apply_only(config, s_project_options);
    }

    this->update_compatible(PresetSelectCompatibleType::Never);

    const std::string &physical_printer = config.option<ConfigOptionString>("physical_printer_settings_id", true)->value;
    if (this->printers.get_edited_preset().is_external || physical_printer.empty())
    {
        this->physical_printers.unselect_printer();
    }
    else
    {
        // Activate the physical printer profile if possible.
        PhysicalPrinter *pp = this->physical_printers.find_printer(physical_printer, true);
        if (pp != nullptr && std::find(pp->preset_names.begin(), pp->preset_names.end(),
                                       this->printers.get_edited_preset().name) != pp->preset_names.end())
            this->physical_printers.select_printer(pp->name, this->printers.get_edited_preset().name);
        else
            this->physical_printers.unselect_printer();
    }

    update_alias_maps();
}

// Load the active configuration of a config bundle from a boost property_tree. This is a private method called from load_config_file.
ConfigSubstitutions PresetBundle::load_config_file_config_bundle(const std::string &path,
                                                                 const boost::property_tree::ptree &tree,
                                                                 ForwardCompatibilitySubstitutionRule compatibility_rule)
{
    // 1) Load the config bundle into a temp data.
    PresetBundle tmp_bundle;
    // Load the config bundle, but don't save the loaded presets to user profile directory, as only the presets marked as active in the loaded preset bundle
    // will be loaded into the master PresetBundle and activated.
    auto [presets_substitutions, presets_imported] = tmp_bundle.load_configbundle(path, {}, compatibility_rule);
    UNUSED(presets_imported);
    for (const std::string &name : tmp_bundle.printers.take_capped_on_load())
        this->printers.note_capped_on_load(name);

    std::string bundle_name = std::string(" - ") + boost::filesystem::path(path).filename().string();

    // 2) Extract active configs from the config bundle, copy them and activate them in this bundle.
    ConfigSubstitutions config_substitutions;
    auto load_one = [&path, &bundle_name, &presets_substitutions = presets_substitutions,
                     &config_substitutions](PresetCollection &collection_dst, PresetCollection &collection_src,
                                            const std::string &preset_name_src, bool activate) -> std::string
    {
        // If there are substitutions reported for this preset, move them to config_substitutions.
        if (auto it = std::find_if(presets_substitutions.begin(), presets_substitutions.end(),
                                   [&preset_name_src](const PresetConfigSubstitutions &subs)
                                   { return subs.preset_name == preset_name_src; });
            it != presets_substitutions.end() && !it->substitutions.empty())
            append(config_substitutions, std::move(it->substitutions));
        Preset *preset_src = collection_src.find_preset(preset_name_src, false);
        Preset *preset_dst = collection_dst.find_preset(preset_name_src, false);
        assert(preset_src != nullptr);
        std::string preset_name_dst;
        if (preset_dst != nullptr && preset_dst->is_default)
        {
            // No need to copy a default preset, it always exists in collection_dst.
            if (activate)
                collection_dst.select_preset(0);
            return preset_name_src;
        }
        else if (preset_dst != nullptr && preset_src->config == preset_dst->config)
        {
            // Don't save as the config exists in the current bundle and its content is the same.
            return preset_name_src;
        }
        else
        {
            // Generate a new unique name.
            preset_name_dst = preset_name_src + bundle_name;
            Preset *preset_dup = nullptr;
            for (size_t i = 1; (preset_dup = collection_dst.find_preset(preset_name_dst, false)) != nullptr; ++i)
            {
                if (preset_src->config == preset_dup->config)
                    // The preset has been already copied into collection_dst.
                    return preset_name_dst;
                // Try to generate another name.
                char buf[64];
                sprintf(buf, " (%d)", (int) i);
                preset_name_dst = preset_name_src + buf + bundle_name;
            }
        }
        assert(!preset_name_dst.empty());
        // Save preset_src->config into collection_dst under preset_name_dst.
        // The "compatible_printers" field should not have been exported into a config.ini or a G-code anyway,
        // but some legacy versions did.
        ConfigOption *opt_compatible = preset_src->config.optptr("compatible_printers");
        if (opt_compatible != nullptr)
        {
            assert(opt_compatible->type() == coStrings);
            if (opt_compatible->type() == coStrings)
                static_cast<ConfigOptionStrings *>(opt_compatible)->values.clear();
        }
        (collection_dst.type() == Preset::TYPE_FILAMENT
             ? collection_dst.load_preset(path, preset_name_dst, preset_src->config, activate)
             :
             // Only move the source config for non filament profiles, as single filament profile may be referenced multiple times.
             collection_dst.load_preset(path, preset_name_dst, std::move(preset_src->config), activate))
            .is_external = true;
        return preset_name_dst;
    };
    load_one(this->prints, tmp_bundle.prints, tmp_bundle.prints.get_selected_preset_name(), true);
    load_one(this->filaments, tmp_bundle.filaments, tmp_bundle.filaments.get_selected_preset_name(), true);
    load_one(this->printers, tmp_bundle.printers, tmp_bundle.printers.get_selected_preset_name(), true);

    this->extruders_filaments.clear();
    this->m_parked_extruder_filaments.clear();
    this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments));

    this->update_multi_material_filament_presets();
    for (size_t i = 1; i < std::min(tmp_bundle.extruders_filaments.size(), this->extruders_filaments.size()); ++i)
        this->extruders_filaments[i].select_filament(
            load_one(this->filaments, tmp_bundle.filaments,
                     tmp_bundle.extruders_filaments[i].get_selected_preset_name(), false));

    this->update_compatible(PresetSelectCompatibleType::Never);
    update_alias_maps();

    sort_remove_duplicates(config_substitutions);
    return config_substitutions;
}

// Process the Config Bundle loaded as a Boost property tree.
// For each print, filament and printer preset (group defined by group_name), apply the inherited presets.
// The presets starting with '*' are considered non-terminal and they are
// removed through the flattening process by this function.
// This function will never fail, but it will produce error messages through boost::log.
// system_profiles will not be flattened, and they will be kept inside the "inherits" field
static void flatten_configbundle_hierarchy(boost::property_tree::ptree &tree, const std::string &group_name,
                                           const std::vector<std::string> &system_profiles)
{
    namespace pt = boost::property_tree;

    // 1) For the group given by group_name, initialize the presets.
    struct Prst
    {
        Prst(const std::string &name, pt::ptree *node) : name(name), node(node) {}
        // Name of this preset. If the name starts with '*', it is an intermediate preset,
        // which will not make it into the result.
        const std::string name;
        // Link to the source boost property tree node, owned by tree.
        pt::ptree *node;
        // Link to the presets, from which this preset inherits.
        std::vector<Prst *> inherits;
        // Link to the presets, for which this preset is a direct parent.
        std::vector<Prst *> parent_of;
        // When running the Kahn's Topological sorting algorithm, this counter is decreased from inherits.size() to zero.
        // A cycle is indicated, if the number does not drop to zero after the Kahn's algorithm finishes.
        size_t num_incoming_edges_left = 0;
        // Sorting by the name, to be used when inserted into std::set.
        bool operator==(const Prst &rhs) const { return this->name == rhs.name; }
        bool operator<(const Prst &rhs) const { return this->name < rhs.name; }
    };
    // Find the presets, store them into a std::map, addressed by their names.
    std::set<Prst> presets;
    std::string group_name_preset = group_name + ":";
    for (auto &section : tree)
        if (boost::starts_with(section.first, group_name_preset) && section.first.size() > group_name_preset.size())
            presets.emplace(section.first.substr(group_name_preset.size()), &section.second);
    // Fill in the "inherits" and "parent_of" members, report invalid inheritance fields.
    for (const Prst &prst : presets)
    {
        // Parse the list of comma separated values, possibly enclosed in quotes.
        std::vector<std::string> inherits_names;
        std::vector<std::string> inherits_system;
        if (Luminary::unescape_strings_cstyle(prst.node->get<std::string>("inherits", ""), inherits_names))
        {
            // Resolve the inheritance by name.
            std::vector<Prst *> &inherits_nodes = const_cast<Prst &>(prst).inherits;
            for (const std::string &node_name : inherits_names)
            {
                auto it_system = std::lower_bound(system_profiles.begin(), system_profiles.end(), node_name);
                if (it_system != system_profiles.end() && *it_system == node_name)
                {
                    // Loading a user config budnle, this preset is derived from a system profile.
                    inherits_system.emplace_back(node_name);
                }
                else
                {
                    auto it = presets.find(Prst(node_name, nullptr));
                    if (it == presets.end())
                        BOOST_LOG_TRIVIAL(error) << "flatten_configbundle_hierarchy: The preset " << prst.name
                                                 << " inherits an unknown preset \"" << node_name << "\"";
                    else
                    {
                        inherits_nodes.emplace_back(const_cast<Prst *>(&(*it)));
                        inherits_nodes.back()->parent_of.emplace_back(const_cast<Prst *>(&prst));
                    }
                }
            }
        }
        else
        {
            BOOST_LOG_TRIVIAL(error) << "flatten_configbundle_hierarchy: The preset " << prst.name
                                     << " has an invalid \"inherits\" field";
        }
        // Remove the "inherits" key, it has no meaning outside of the config bundle.
        const_cast<pt::ptree *>(prst.node)->erase("inherits");
        if (!inherits_system.empty())
        {
            // Loaded a user config bundle, where a profile inherits a system profile.
            // User profile should be derived from a single system profile only.
            assert(inherits_system.size() == 1);
            if (inherits_system.size() > 1)
                BOOST_LOG_TRIVIAL(error) << "flatten_configbundle_hierarchy: The preset " << prst.name
                                         << " inherits from more than single system preset";
            prst.node->put("inherits", Luminary::escape_string_cstyle(inherits_system.front()));
        }
    }

    // 2) Create a linear ordering for the directed acyclic graph of preset inheritance.
    // https://en.wikipedia.org/wiki/Topological_sorting
    // Kahn's algorithm.
    std::vector<Prst *> sorted;
    {
        // Initialize S with the set of all nodes with no incoming edge.
        std::deque<Prst *> S;
        for (const Prst &prst : presets)
            if (prst.inherits.empty())
                S.emplace_back(const_cast<Prst *>(&prst));
            else
                const_cast<Prst *>(&prst)->num_incoming_edges_left = prst.inherits.size();
        while (!S.empty())
        {
            Prst *n = S.front();
            S.pop_front();
            sorted.emplace_back(n);
            for (Prst *m : n->parent_of)
            {
                assert(m->num_incoming_edges_left > 0);
                if (--m->num_incoming_edges_left == 0)
                {
                    // We have visited all parents of m.
                    S.emplace_back(m);
                }
            }
        }
        if (sorted.size() < presets.size())
        {
            for (const Prst &prst : presets)
                if (prst.num_incoming_edges_left)
                    BOOST_LOG_TRIVIAL(error)
                        << "flatten_configbundle_hierarchy: The preset " << prst.name << " has cyclic dependencies";
        }
    }

    // Apply the dependencies in their topological ordering.
    for (Prst *prst : sorted)
    {
        // Merge the preset nodes in their order of application.
        // Iterate in a reverse order, so the last change will be placed first in merged.
        for (auto it_inherits = prst->inherits.rbegin(); it_inherits != prst->inherits.rend(); ++it_inherits)
            for (auto it = (*it_inherits)->node->begin(); it != (*it_inherits)->node->end(); ++it)
                if (it->first == "renamed_from")
                {
                    // Don't inherit "renamed_from" flag, it does not make sense. The "renamed_from" flag only makes sense for a concrete preset.
                    if (boost::starts_with((*it_inherits)->name, "*"))
                        BOOST_LOG_TRIVIAL(error)
                            << boost::format(
                                   "Nonpublic intermediate preset %1% contains a \"renamed_from\" field, which is ignored") %
                                   (*it_inherits)->name;
                }
                else
                {
                    if (prst->node->find(it->first) == prst->node->not_found())
                    {
                        // The child does not have this. Propagate value from parent.
                        prst->node->add_child(it->first, it->second);
                    }
                    else
                    {
                        // Child redefines this. Nothing needs to be done except for one case:
                        // custom parameter JSONs shall be merged, not replaced.
                        if (boost::starts_with(it->first, "custom_parameters_"))
                        {
                            auto &child_node = prst->node->find(it->first)->second;
                            const auto &parent_node = it->second;
                            const auto &child_value = child_node.get_value<std::string>();
                            const auto &parent_value = parent_node.get_value<std::string>();
                            child_node.put_value(merge_json(parent_value, child_value));
                        }
                    }
                }
    }

    // Remove the "internal" presets from the ptree. These presets are marked with '*'.
    group_name_preset += '*';
    for (auto it_section = tree.begin(); it_section != tree.end();)
    {
        if (boost::starts_with(it_section->first, group_name_preset) &&
            it_section->first.size() > group_name_preset.size())
            // Remove the "internal" preset from the ptree.
            it_section = tree.erase(it_section);
        else
            // Keep the preset.
            ++it_section;
    }
}

// preset_bundle is set when loading user config bundles, which must not overwrite the system profiles.
static void flatten_configbundle_hierarchy(boost::property_tree::ptree &tree, const PresetBundle *preset_bundle)
{
    flatten_configbundle_hierarchy(tree, "print",
                                   preset_bundle ? preset_bundle->prints.system_preset_names()
                                                 : std::vector<std::string>());
    flatten_configbundle_hierarchy(tree, "filament",
                                   preset_bundle ? preset_bundle->filaments.system_preset_names()
                                                 : std::vector<std::string>());
    flatten_configbundle_hierarchy(tree, "printer",
                                   preset_bundle ? preset_bundle->printers.system_preset_names()
                                                 : std::vector<std::string>());
}

// Load a config bundle file, into presets and store the loaded presets into separate files
// of the local configuration directory.
std::pair<PresetsConfigSubstitutions, size_t> PresetBundle::load_configbundle(
    const std::string &path, LoadConfigBundleAttributes flags, ForwardCompatibilitySubstitutionRule compatibility_rule)
{
    // Enable substitutions for user config bundle, throw an exception when loading a system profile.
    ConfigSubstitutionContext substitution_context{compatibility_rule};
    PresetsConfigSubstitutions substitutions;

    if (flags.has(LoadConfigBundleAttribute::ResetUserProfile) || flags.has(LoadConfigBundleAttribute::LoadSystem))
        // Reset this bundle, delete user profile files if SaveImported.
        this->reset(flags.has(LoadConfigBundleAttribute::SaveImported));

    // 1) Read the complete config file into a boost::property_tree.
    namespace pt = boost::property_tree;
    pt::ptree tree;
    {
        boost::nowide::ifstream ifs(path);
        try
        {
            pt::read_ini(ifs, tree);
        }
        catch (const boost::property_tree::ini_parser::ini_parser_error &err)
        {
            throw Luminary::RuntimeError(format("Failed loading config bundle \"%1%\"\nError: \"%2%\" at line %3%",
                                                path, err.message(), err.line())
                                             .c_str());
        }
    }

    const VendorProfile *vendor_profile = nullptr;
    if (flags.has(LoadConfigBundleAttribute::LoadSystem) || flags.has(LoadConfigBundleAttribute::LoadVendorOnly))
    {
        VendorProfile vp = VendorProfile::from_ini(tree, path);
        if (vp.models.size() == 0)
        {
            BOOST_LOG_TRIVIAL(error) << boost::format("Vendor bundle: `%1%`: No printer model defined.") % path;
            return std::make_pair(PresetsConfigSubstitutions{}, 0);
        }
        else if (vp.num_variants() == 0)
        {
            BOOST_LOG_TRIVIAL(error) << boost::format("Vendor bundle: `%1%`: No printer variant defined") % path;
            return std::make_pair(PresetsConfigSubstitutions{}, 0);
        }
        vendor_profile = &this->vendors.insert({vp.id, vp}).first->second;
    }

    if (flags.has(LoadConfigBundleAttribute::LoadVendorOnly))
        return std::make_pair(PresetsConfigSubstitutions{}, 0);

    // 1.5) Flatten the config bundle by applying the inheritance rules. Internal profiles (with names starting with '*') are removed.
    // If loading a user config bundle, do not flatten with the system profiles, but keep the "inherits" flag intact.
    flatten_configbundle_hierarchy(tree, flags.has(LoadConfigBundleAttribute::LoadSystem) ? nullptr : this);

    // 2) Parse the property_tree, extract the active preset names and the profiles, save them into local config files.
    // Parse the obsolete preset names, to be deleted when upgrading from the old configuration structure.
    std::vector<std::string> loaded_prints;
    std::vector<std::string> loaded_filaments;
    std::vector<std::string> loaded_printers;
    std::vector<std::string> loaded_physical_printers;
    std::string active_print;
    std::vector<std::string> active_filaments;
    std::string active_printer;
    std::string active_physical_printer;
    size_t presets_loaded = 0;
    size_t ph_printers_loaded = 0;

    for (const auto &section : tree)
    {
        PresetCollection *presets = nullptr;
        std::string preset_name;
        PhysicalPrinterCollection *ph_printers = nullptr;
        std::string ph_printer_name;
        if (boost::starts_with(section.first, "print:"))
        {
            presets = &this->prints;
            preset_name = section.first.substr(6);
        }
        else if (boost::starts_with(section.first, "filament:"))
        {
            presets = &this->filaments;
            preset_name = section.first.substr(9);
        }
        else if (boost::starts_with(section.first, "printer:"))
        {
            presets = &this->printers;
            preset_name = section.first.substr(8);
        }
        else if (boost::starts_with(section.first, "physical_printer:"))
        {
            ph_printers = &this->physical_printers;
            ph_printer_name = section.first.substr(17);
        }
        else if (section.first == "presets")
        {
            // Load the names of the active presets.
            for (auto &kvp : section.second)
            {
                if (kvp.first == "print")
                {
                    active_print = kvp.second.data();
                }
                else if (boost::starts_with(kvp.first, "filament"))
                {
                    // "filament" names the first extruder's filament and "filament_<n>" the filament of extruder n,
                    // counted from 0. An index below 0 or at or past the extruder limit is skipped, so the list is
                    // never written before its start or grown without bound.
                    long idx = -1;
                    if (kvp.first == "filament")
                        idx = 0;
                    else if (boost::starts_with(kvp.first, "filament_"))
                    {
                        const char *digits = kvp.first.c_str() + 9;
                        char *end = nullptr;
                        const long parsed = std::strtol(digits, &end, 10);
                        if (end == digits)
                            continue;
                        idx = parsed;
                    }
                    else
                        continue;
                    if (idx < 0 || idx >= long(MAX_EXTRUDERS))
                    {
                        DBG_COUNT_LOAD("CONFIG_BUNDLE_FILAMENT_INDEX_REFUSED");
                        BOOST_LOG_TRIVIAL(error) << "Config bundle import: CONFIG_BUNDLE_FILAMENT_INDEX_REFUSED reason="
                                                 << (idx < 0 ? "below_zero" : "past_extruder_limit")
                                                 << " key=" << kvp.first << " file=\"" << path << "\"";
                        continue;
                    }
                    if (active_filaments.size() <= size_t(idx))
                        active_filaments.resize(size_t(idx) + 1, std::string());
                    active_filaments[size_t(idx)] = kvp.second.data();
                }
                else if (kvp.first == "printer")
                {
                    active_printer = kvp.second.data();
                }
                else if (kvp.first == "physical_printer")
                {
                    active_physical_printer = kvp.second.data();
                }
            }
        }
        else if (section.first == "obsolete_presets")
        {
            // Parse the names of obsolete presets. These presets will be deleted from user's
            // profile directory on installation of this vendor preset.
            for (auto &kvp : section.second)
            {
                std::vector<std::string> *dst = nullptr;
                if (kvp.first == "print")
                    dst = &this->obsolete_presets.prints;
                else if (kvp.first == "filament")
                    dst = &this->obsolete_presets.filaments;
                else if (kvp.first == "printer")
                    dst = &this->obsolete_presets.printers;
                if (dst)
                    unescape_strings_cstyle(kvp.second.data(), *dst);
            }
        }
        else
            // Ignore an unknown section.
            continue;
        // A saved profile's file is named after its section, so a section whose name is not its own cleaned form is
        // skipped: a path separator or a drive would put the file outside the profile folder, and a device name would
        // open the device instead of a file
        if (flags.has(LoadConfigBundleAttribute::SaveImported) && (presets != nullptr || ph_printers != nullptr))
        {
            const std::string &name = presets != nullptr ? preset_name : ph_printer_name;
            if (name.empty() || clean_profile_name(name).name != name)
            {
                DBG_COUNT_LOAD("CONFIG_BUNDLE_NAME_REFUSED");
                BOOST_LOG_TRIVIAL(error) << "Config bundle import: CONFIG_BUNDLE_NAME_REFUSED reason="
                                         << (name.empty() ? "empty" : "not_clean") << " section=\"" << section.first
                                         << "\" file=\"" << path << "\"";
                continue;
            }
        }
        if (presets != nullptr)
        {
            // Load the print, filament or printer preset.
            const DynamicPrintConfig *default_config = nullptr;
            DynamicPrintConfig config;
            std::string alias_name;
            std::vector<std::string> renamed_from;
            try
            {
                auto parse_config_section =
                    [&section, &alias_name, &renamed_from, &substitution_context, &path](DynamicPrintConfig &config)
                {
                    substitution_context.substitutions.clear();
                    substitution_context.quiet.clear();
                    for (auto &kvp : section.second)
                    {
                        if (kvp.first == "alias")
                            alias_name = kvp.second.data();
                        else if (kvp.first == "renamed_from")
                        {
                            if (!unescape_strings_cstyle(kvp.second.data(), renamed_from))
                            {
                                BOOST_LOG_TRIVIAL(error)
                                    << "Error in a Vendor Config Bundle \"" << path << "\": The preset \""
                                    << section.first
                                    << "\" contains invalid \"renamed_from\" key, which is being ignored.";
                            }
                        }
                        // Throws on parsing error. For system presets, no substituion is being done, but an exception is thrown.
                        config.set_deserialize(kvp.first, kvp.second.data(), substitution_context);
                    }
                };
                // The section is parsed on its own and given the composite upgrades on the keys it
                // carries, then laid over the defaults.
                DynamicPrintConfig config_src;
                parse_config_section(config_src);
                PrintConfigDef::handle_legacy_composite(config_src);
                if (presets == &this->printers)
                    // Select the default config based on the printer_technology field extracted from kvp.
                    default_config = &presets->default_preset_for(config_src).config;
                else
                    default_config = &presets->default_preset().config;
                config = *default_config;
                config.apply(config_src);
                // The section is not read through a load, so the load's whole-config hold is called here
                PrintConfigDef::hold_loaded_config(config, substitution_context);
            }
            catch (const ConfigurationError &e)
            {
                throw ConfigurationError(
                    format("Invalid configuration bundle \"%1%\", section [%2%]: ", path, section.first) + e.what());
            }
            if (Preset::normalize(config) > 0)
                presets->note_capped_on_load(preset_name);
            // Report configuration fields, which are misplaced into a wrong group.
            std::string incorrect_keys = Preset::remove_invalid_keys(config, *default_config);
            if (!incorrect_keys.empty())
                BOOST_LOG_TRIVIAL(error) << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \""
                                         << section.first
                                         << "\" contains the following incorrect keys: " << incorrect_keys
                                         << ", which were removed";
            if (flags.has(LoadConfigBundleAttribute::LoadSystem) && presets == &printers)
            {
                // Filter out printer presets, which are not mentioned in the vendor profile.
                // These presets are considered not installed.
                auto printer_model = config.opt_string("printer_model");
                if (printer_model.empty())
                {
                    BOOST_LOG_TRIVIAL(error)
                        << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \"" << section.first
                        << "\" defines no printer model, it will be ignored.";
                    continue;
                }
                auto printer_variant = config.opt_string("printer_variant");
                if (printer_variant.empty())
                {
                    BOOST_LOG_TRIVIAL(error)
                        << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \"" << section.first
                        << "\" defines no printer variant, it will be ignored.";
                    continue;
                }
                auto it_model = std::find_if(vendor_profile->models.cbegin(), vendor_profile->models.cend(),
                                             [&](const VendorProfile::PrinterModel &m)
                                             { return m.id == printer_model; });
                if (it_model == vendor_profile->models.end())
                {
                    BOOST_LOG_TRIVIAL(error)
                        << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \"" << section.first
                        << "\" defines invalid printer model \"" << printer_model << "\", it will be ignored.";
                    continue;
                }
                auto it_variant = it_model->variant(printer_variant);
                if (it_variant == nullptr)
                {
                    BOOST_LOG_TRIVIAL(error)
                        << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \"" << section.first
                        << "\" defines invalid printer variant \"" << printer_variant << "\", it will be ignored.";
                    continue;
                }
                const Preset *preset_existing = presets->find_preset(section.first, false);
                if (preset_existing != nullptr)
                {
                    BOOST_LOG_TRIVIAL(error)
                        << "Error in a Vendor Config Bundle \"" << path << "\": The printer preset \"" << section.first
                        << "\" has already been loaded from another Confing Bundle.";
                    continue;
                }
            }
            else if (!flags.has(LoadConfigBundleAttribute::LoadSystem))
            {
                // This is a user config bundle.
                const Preset *existing = presets->find_preset(preset_name, false);
                if (existing != nullptr)
                {
                    if (existing->is_system)
                    {
                        assert(existing->vendor != nullptr);
                        BOOST_LOG_TRIVIAL(error)
                            << "Error in a user provided Config Bundle \"" << path << "\": The " << presets->name()
                            << " preset \"" << existing->name << "\" is a system preset of vendor "
                            << existing->vendor->name << " and it will be ignored.";
                        continue;
                    }
                    else
                    {
                        assert(existing->vendor == nullptr);
                        BOOST_LOG_TRIVIAL(trace)
                            << "A " << presets->name() << " preset \"" << existing->name
                            << "\" was overwritten with a preset from user Config Bundle \"" << path << "\"";
                    }
                }
                else
                {
                    BOOST_LOG_TRIVIAL(trace) << "A new " << presets->name() << " preset \"" << preset_name
                                             << "\" was imported from user Config Bundle \"" << path << "\"";
                }
            }
            // Decide a full path to this .ini file.
            auto file_name = boost::algorithm::iends_with(preset_name, ".ini") ? preset_name : preset_name + ".ini";
            auto file_path = (boost::filesystem::path(data_dir())
#ifdef PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR
                              // Store the print/filament/printer presets into a "presets" directory.
                              / "presets"
#else
            // Store the print/filament/printer presets directly in the config dir.
#endif
                              / presets->section_name() / file_name)
                                 .make_preferred();
            // Load the preset into the list of presets, save it to disk.
            Preset &loaded = presets->load_preset(file_path.string(), preset_name, std::move(config), false);
            if (flags.has(LoadConfigBundleAttribute::SaveImported))
                loaded.save();
            if (flags.has(LoadConfigBundleAttribute::LoadSystem))
            {
                loaded.is_system = true;
                loaded.vendor = vendor_profile;
            }

            // Derive the profile logical name aka alias from the preset name if the alias was not stated explicitely.
            if (alias_name.empty())
            {
                size_t end_pos = preset_name.find_first_of("@");
                if (end_pos != std::string::npos)
                {
                    alias_name = preset_name.substr(0, end_pos);
                    if (renamed_from.empty())
                        // Add the preset name with the '@' character removed into the "renamed_from" list.
                        renamed_from.emplace_back(alias_name + preset_name.substr(end_pos + 1));
                    boost::trim_right(alias_name);
                }
            }
            if (alias_name.empty())
                loaded.alias = preset_name;
            else
                loaded.alias = std::move(alias_name);
            loaded.renamed_from = std::move(renamed_from);
            if (!substitution_context.empty())
                substitutions.push_back({preset_name, presets->type(), PresetConfigSubstitutions::Source::ConfigBundle,
                                         std::string(), std::move(substitution_context.substitutions)});
            ++presets_loaded;
        }

        if (ph_printers != nullptr)
        {
            // Load the physical printer
            const DynamicPrintConfig &default_config = ph_printers->default_config();
            DynamicPrintConfig config = default_config;

            substitution_context.substitutions.clear();
            substitution_context.quiet.clear();
            try
            {
                for (auto &kvp : section.second)
                    config.set_deserialize(kvp.first, kvp.second.data(), substitution_context);
            }
            catch (const ConfigurationError &e)
            {
                throw ConfigurationError(
                    format("Invalid configuration bundle \"%1%\", section [%2%]: ", path, section.first) + e.what());
            }

            // Report configuration fields, which are misplaced into a wrong group.
            std::string incorrect_keys = Preset::remove_invalid_keys(config, default_config);
            if (!incorrect_keys.empty())
                BOOST_LOG_TRIVIAL(error) << "Error in a Vendor Config Bundle \"" << path
                                         << "\": The physical printer \"" << section.first
                                         << "\" contains the following incorrect keys: " << incorrect_keys
                                         << ", which were removed";

            const PhysicalPrinter *ph_printer_existing = ph_printers->find_printer(ph_printer_name, false);
            if (ph_printer_existing != nullptr)
            {
                BOOST_LOG_TRIVIAL(error) << "Error in a Vendor Config Bundle \"" << path
                                         << "\": The physical printer \"" << section.first
                                         << "\" has already been loaded from another Confing Bundle.";
                continue;
            }

            // Decide a full path to this .ini file.
            auto file_name = boost::algorithm::iends_with(ph_printer_name, ".ini") ? ph_printer_name
                                                                                   : ph_printer_name + ".ini";
            auto file_path = (boost::filesystem::path(data_dir())
#ifdef PREFLIGHT_PROFILE_USE_PRESETS_SUBDIR
                              // Store the physical printers into a "presets" directory.
                              / "presets"
#else
            // Store the physical printers directly in the config dir.
#endif
                              / "physical_printer" / file_name)
                                 .make_preferred();
            // Load the preset into the list of presets, save it to disk.
            ph_printers->load_printer(file_path.string(), ph_printer_name, std::move(config), false,
                                      flags.has(LoadConfigBundleAttribute::SaveImported));
            if (!substitution_context.empty())
                substitutions.push_back({ph_printer_name, Preset::TYPE_PHYSICAL_PRINTER,
                                         PresetConfigSubstitutions::Source::ConfigBundle, std::string(),
                                         std::move(substitution_context.substitutions)});
            ++ph_printers_loaded;
        }
    }

    // 3) Activate the presets and physical printer if any exists.
    if (!flags.has(LoadConfigBundleAttribute::LoadSystem))
    {
        if (!active_print.empty())
            prints.select_preset_by_name(active_print, true);
        if (!active_printer.empty())
            printers.select_preset_by_name(active_printer, true);
        if (!active_physical_printer.empty())
            physical_printers.select_printer(active_physical_printer, active_printer);
        // Activate the first filament preset.
        if (!active_filaments.empty() && !active_filaments.front().empty())
            filaments.select_preset_by_name(active_filaments.front(), true);

        // Extruder_filaments have to be recreated with new loaded filaments
        this->extruders_filaments.clear();
        this->m_parked_extruder_filaments.clear();
        this->extruders_filaments.emplace_back(ExtruderFilaments(&filaments));

        this->update_multi_material_filament_presets();
        for (size_t i = 0; i < std::min(this->extruders_filaments.size(), active_filaments.size()); ++i)
            this->extruders_filaments[i].select_filament(filaments.find_preset(active_filaments[i], true)->name);
        this->update_compatible(PresetSelectCompatibleType::Never);
    }

    update_alias_maps();

    return std::make_pair(std::move(substitutions), presets_loaded + ph_printers_loaded);
}

void PresetBundle::update_multi_material_filament_presets()
{
    if (printers.get_edited_preset().printer_technology() != ptFFF)
        return;

    // Verify and select the filament presets.
    auto *nozzle_diameter = static_cast<const ConfigOptionFloats *>(
        printers.get_edited_preset().config.option("nozzle_diameter"));
    size_t num_extruders = nozzle_diameter->values.size();
    // Verify validity of the current filament presets.
    for (size_t i = 0; i < std::min(this->extruders_filaments.size(), num_extruders); ++i)
        this->extruders_filaments[i].select_filament(
            this->filaments.find_preset(this->extruders_filaments[i].get_selected_preset_name(), true)->name);

    if (this->extruders_filaments.size() > num_extruders)
    {
        // Park the filaments of the slots this printer does not have, so a later switch to a printer
        // with more nozzles restores them instead of copying the neighbouring slot.
        if (m_parked_extruder_filaments.size() < this->extruders_filaments.size())
            m_parked_extruder_filaments.resize(this->extruders_filaments.size());
        for (size_t id = num_extruders; id < this->extruders_filaments.size(); ++id)
            m_parked_extruder_filaments[id] = this->extruders_filaments[id].get_selected_preset_name();
        this->extruders_filaments.resize(num_extruders);
    }
    else
        // Append the rest of filament presets: the parked filament of the slot when it still exists,
        // otherwise the neighbouring slot's.
        for (size_t id = extruders_filaments.size(); id < num_extruders; id++)
        {
            std::string name = id == 0 ? filaments.first_visible().name
                                       : extruders_filaments[id - 1].get_selected_preset_name();
            if (id < m_parked_extruder_filaments.size() && !m_parked_extruder_filaments[id].empty())
            {
                if (const Preset *parked = this->filaments.find_preset(m_parked_extruder_filaments[id]);
                    parked != nullptr && parked->is_visible)
                    name = parked->name;
                m_parked_extruder_filaments[id].clear();
            }
            extruders_filaments.emplace_back(ExtruderFilaments(&filaments, id, name));
        }

    // Now verify if wiping_volumes_matrix has proper size (it is used to deduce number of extruders in wipe tower generator):
    std::vector<double> old_matrix = this->project_config.option<ConfigOptionFloats>("wiping_volumes_matrix")->values;
    size_t old_number_of_extruders = size_t(std::sqrt(old_matrix.size()) + EPSILON);
    if (num_extruders != old_number_of_extruders)
    {
        // Extract the relevant config options, even values from possibly modified presets.
        const double default_purge = static_cast<const ConfigOptionFloat *>(
                                         this->printers.get_edited_preset().config.option("multimaterial_purging"))
                                         ->value;
        const std::vector<double> filament_purging_multipliers =
            get_config_options_for_current_filaments<ConfigOptionPercents>("filament_purge_multiplier");

        std::vector<double> new_matrix;
        for (unsigned int i = 0; i < num_extruders; ++i)
        {
            for (unsigned int j = 0; j < num_extruders; ++j)
            {
                // append the value for this pair from the old matrix (if it's there):
                if (i < old_number_of_extruders && j < old_number_of_extruders)
                    new_matrix.push_back(old_matrix[i * old_number_of_extruders + j]);
                else
                    new_matrix.push_back(i == j ? 0. : default_purge * filament_purging_multipliers[j] / 100.);
            }
        }
        this->project_config.option<ConfigOptionFloats>("wiping_volumes_matrix")->values = new_matrix;
    }
}

void PresetBundle::update_compatible(PresetSelectCompatibleType select_other_print_if_incompatible,
                                     PresetSelectCompatibleType select_other_filament_if_incompatible)
{
    // Filaments carry no printer compatibility, so the filament selection policy is not consulted.
    UNUSED(select_other_filament_if_incompatible);

    const Preset &printer_preset = this->printers.get_edited_preset();
    const PresetWithVendorProfile printer_preset_with_vendor_profile = this->printers.get_preset_with_vendor_profile(
        printer_preset);

    class PreferedProfileMatch
    {
    public:
        PreferedProfileMatch(const std::string &prefered_alias, const std::string &prefered_name)
            : m_prefered_alias(prefered_alias), m_prefered_name(prefered_name)
        {
        }

        int operator()(const Preset &preset) const
        {
            return preset.is_default || preset.is_external
                       ?
                       // Don't match any properties of the "-- default --" profile or the external profiles when switching printer profile.
                       0
                       : !m_prefered_alias.empty() && m_prefered_alias == preset.alias
                             ?
                             // Matching an alias, always take this preset with priority.
                             std::numeric_limits<int>::max()
                             :
                             // Otherwise take the prefered profile, or the first compatible.
                             preset.name == m_prefered_name;
        }

    private:
        const std::string m_prefered_alias;
        const std::string &m_prefered_name;
    };

    // Matching by the layer height in addition.
    class PreferedPrintProfileMatch : public PreferedProfileMatch
    {
    public:
        PreferedPrintProfileMatch(const Preset *preset, const std::string &prefered_name)
            : PreferedProfileMatch(preset ? preset->alias : std::string(), prefered_name)
            , m_prefered_layer_height(preset ? preset->config.opt_float("layer_height") : 0)
        {
        }

        int operator()(const Preset &preset) const
        {
            // Don't match any properties of the "-- default --" profile or the external profiles when switching printer profile.
            if (preset.is_default || preset.is_external)
                return 0;
            int match_quality = PreferedProfileMatch::operator()(preset);
            if (match_quality < std::numeric_limits<int>::max())
            {
                match_quality += 1;
                if (m_prefered_layer_height > 0. &&
                    std::abs(preset.config.opt_float("layer_height") - m_prefered_layer_height) < 0.0005)
                    match_quality *= 10;
            }
            return match_quality;
        }

    private:
        const double m_prefered_layer_height;
    };

    assert(printer_preset.config.has("default_print_profile"));
    assert(printer_preset.config.has("default_filament_profile"));

    this->prints.update_compatible(
        printer_preset_with_vendor_profile, nullptr, select_other_print_if_incompatible,
        PreferedPrintProfileMatch(this->prints.get_selected_idx() == size_t(-1) ? nullptr
                                                                                : &this->prints.get_edited_preset(),
                                  printer_preset.config.opt_string("default_print_profile")));

    // Filaments are independent of printers - no compatibility update needed
}

void PresetBundle::export_configbundle(
    const std::string &path, bool export_system_settings, bool export_physical_printers /* = false*/,
    std::function<bool(const std::string &, const std::string &, std::string &)> secret_callback)
{
    boost::nowide::ofstream c;
    c.open(path, std::ios::out | std::ios::trunc);

    // Put a comment at the first line including the time stamp and the application version.
    c << "# " << Luminary::header_generated() << std::endl;

    // Export the print, filament and printer profiles.

    for (const PresetCollection *presets :
         {(const PresetCollection *) &this->prints, (const PresetCollection *) &this->filaments,
          (const PresetCollection *) &this->printers})
    {
        for (const Preset &preset : (*presets)())
        {
            if (preset.is_default || preset.is_external || (preset.is_system && !export_system_settings))
                // Only export the common presets, not external files or the default preset.
                continue;
            c << std::endl << "[" << presets->section_name() << ":" << preset.name << "]" << std::endl;
            for (const std::string &opt_key : preset.config.keys())
                c << opt_key << " = " << preset.config.opt_saved_text(opt_key) << std::endl;
        }
    }

    if (export_physical_printers)
    {
        for (const PhysicalPrinter &ph_printer : this->physical_printers)
        {
            c << std::endl << "[physical_printer:" << ph_printer.name << "]" << std::endl;
            for (const std::string &opt_key : ph_printer.config.keys())
            {
                std::string opt_val = ph_printer.config.opt_serialize(opt_key);
                if (opt_val == "stored")
                {
                    secret_callback(ph_printer.name, opt_key, opt_val);
                }

                c << opt_key << " = " << opt_val << std::endl;
            }
        }
    }

    // Export the names of the active presets.
    c << std::endl << "[presets]" << std::endl;
    c << "print = " << this->prints.get_selected_preset_name() << std::endl;
    c << "printer = " << this->printers.get_selected_preset_name() << std::endl;
    for (size_t i = 0; i < this->extruders_filaments.size(); ++i)
    {
        char suffix[64];
        if (i > 0)
            sprintf(suffix, "_%d", (int) i);
        else
            suffix[0] = 0;
        c << "filament" << suffix << " = " << this->extruders_filaments[i].get_selected_preset_name() << std::endl;
    }

    if (export_physical_printers && this->physical_printers.get_selected_idx() >= 0)
        c << "physical_printer = " << this->physical_printers.get_selected_printer_name() << std::endl;

    c.close();
}

// Set the filament preset name. As the name could come from the UI selection box,
// an optional "(modified)" suffix will be removed from the filament name.
void PresetBundle::set_filament_preset(size_t idx, const std::string &name)
{
    if (idx >= extruders_filaments.size())
    {
        for (size_t id = extruders_filaments.size(); id < idx; id++)
            extruders_filaments.emplace_back(ExtruderFilaments(&filaments, id, filaments.default_preset().name));
    }
    extruders_filaments[idx].select_filament(Preset::remove_suffix_modified(name));
}

void PresetBundle::set_default_suppressed(bool default_suppressed)
{
    prints.set_default_suppressed(default_suppressed);
    filaments.set_default_suppressed(default_suppressed);
    printers.set_default_suppressed(default_suppressed);
}

void copy_bed_model_and_texture_if_needed(DynamicPrintConfig &config)
{
    const boost::filesystem::path user_dir =
        boost::filesystem::absolute(boost::filesystem::path(data_dir()) / "printer").make_preferred();
    const boost::filesystem::path vendor_dir =
        boost::filesystem::absolute(boost::filesystem::path(data_dir()) / "vendor").make_preferred();

    auto do_copy = [&user_dir, &vendor_dir](ConfigOptionString *cfg, const std::string &type)
    {
        if (cfg == nullptr || cfg->value.empty())
            return;

        const boost::filesystem::path src_dir =
            boost::filesystem::absolute(boost::filesystem::path(cfg->value)).make_preferred().parent_path();
        if (src_dir != user_dir && src_dir.parent_path() != vendor_dir)
        {
            const std::string dst_value = (user_dir / boost::filesystem::path(cfg->value).filename()).string();
            std::string error;
            if (copy_file_inner(cfg->value, dst_value, error) == SUCCESS)
                cfg->value = dst_value;
            else
            {
                BOOST_LOG_TRIVIAL(error) << "Copying from " << cfg->value << " to " << dst_value
                                         << " failed. Unable to set custom bed " << type << ". [" << error << "]";
                cfg->value = "";
            }
        }
    };

    do_copy(config.option<ConfigOptionString>("bed_custom_texture"), "texture");
    do_copy(config.option<ConfigOptionString>("bed_custom_model"), "model");
}

} // namespace Luminary
