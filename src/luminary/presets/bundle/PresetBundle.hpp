///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, David Kocík @kocikdav, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/presets/preset/Preset.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/core/enum_bitmask.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"

#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <array>
#include <boost/filesystem/path.hpp>

namespace Luminary
{

// How the filament the filament collection edits relates to an extruder's slot
enum class EditedFilamentAt
{
    NoSuchExtruder, // a negative number, or no slot of that number
    SameFilament,   // the slot names the edited filament
    OtherFilament   // the slot names another filament
};

// Bundle of Print + Filament + Printer presets.
class PresetBundle
{
public:
    PresetBundle();
    PresetBundle(const PresetBundle &rhs);
    PresetBundle &operator=(const PresetBundle &rhs);

    // Remove all the presets but the "-- default --".
    // Optionally remove all the files referenced by the presets from the user profile directory.
    void reset(bool delete_files);

    void setup_directories();
    void import_newer_configs(const std::string &from);

    struct PresetPreferences
    {
        std::string printer_model_id; // name of a preferred printer model
        std::string printer_variant;  // name of a preferred printer variant
        std::string filament;         // name of a preferred filament preset
    };

    // Load ini files of all types (print, filament, printer) from Luminary::data_dir() / presets.
    // Load selections (current print, current filaments, current printer) from config.ini
    // select preferred presets, if any exist
    PresetsConfigSubstitutions load_presets(AppConfig &config, ForwardCompatibilitySubstitutionRule rule,
                                            const PresetPreferences &preferred_selection = PresetPreferences());

    // Export selections (current print, current filaments, current printer) into config.ini
    void export_selections(AppConfig &config);

    PresetCollection prints;
    PresetCollection filaments;
    PrinterPresetCollection printers;
    PhysicalPrinterCollection physical_printers;

    // Filament presets per extruder for a multi-extruder or multi-material print.
    // extruders_filaments.size() should be the same as printers.get_edited_preset().config.nozzle_diameter.size()
    std::vector<ExtruderFilaments> extruders_filaments;
    void cache_extruder_filaments_names();
    void reset_extruder_filaments();
    // A filament preset got a new name: every extruder slot whose cached name is the old one, and every parked
    // slot naming it, names the new one. Called between cache_extruder_filaments_names() and
    // reset_extruder_filaments(). Returns the number of slots changed.
    size_t rename_cached_extruder_filament(const std::string &old_name, const std::string &new_name);

    // Returns a vector of values of a given config option for all currently used filaments.
    // Modified value is returned for modified preset.
    // Must be called with the vector ConfigOption type, e.g. ConfigOptionPercents.
    template<class T>
    auto get_config_options_for_current_filaments(const t_config_option_key &key)
    {
        decltype(T::values) out;
        const Preset &edited_preset = this->filaments.get_edited_preset();
        for (const ExtruderFilaments &extr_filament : this->extruders_filaments)
        {
            const Preset &selected_preset = *extr_filament.get_selected_preset();
            const Preset &preset = edited_preset.name == selected_preset.name ? edited_preset : selected_preset;
            const T *co = preset.config.opt<T>(key);
            if (co)
            {
                assert(co->values.size() == 1);
                out.push_back(co->values.back());
            }
            else
            {
                // Key is missing or type mismatch.
            }
        }
        return out;
    }

    const PresetCollection &get_presets(Preset::Type preset_type) const;
    PresetCollection &get_presets(Preset::Type preset_type);

    // The project configuration values are kept separated from the print/filament/printer preset,
    // they are being serialized / deserialized from / to the .amf, .3mf, .config, .gcode,
    // and they are being used by slicing core.
    DynamicPrintConfig project_config;

    // There will be an entry for each system profile loaded,
    // and the system profiles will point to the VendorProfile instances owned by PresetBundle::vendors.
    VendorMap vendors;

    struct ObsoletePresets
    {
        std::vector<std::string> prints;
        std::vector<std::string> filaments;
        std::vector<std::string> printers;
    };
    ObsoletePresets obsolete_presets;

    std::set<std::string> tmp_installed_presets;

    // What the last project, config file or G-code that was laid over a printer did to that printer's installed build
    // plate. Empty when the plate is the one the printer showed before, and for a printer the file brought or made
    // visible. Every load empties it as it starts and the call empties it, so a load is told once, under its own file.
    std::optional<BedTypeInstalledByFile> take_bed_type_installed_by_file();

    bool has_defauls_only() const
    {
        return prints.has_defaults_only() && filaments.has_defaults_only() && printers.has_defaults_only();
    }

    DynamicPrintConfig full_config() const;
    // full_config() with the "printhost_apikey" and "printhost_cafile" removed.
    DynamicPrintConfig full_config_secure() const;

    // Load user configuration and store it into the user profiles.
    // This method is called by the configuration wizard.
    void load_config_from_wizard(const std::string &name, DynamicPrintConfig config)
    {
        this->load_config_file_config(name, false, std::move(config));
    }

    // Load configuration that comes from a model file containing configuration, such as 3MF et al.
    // This method is called by the Plater.
    void load_config_model(const std::string &name, DynamicPrintConfig config)
    {
        this->load_config_file_config(name, true, std::move(config));
    }

    // Load an external config file containing the print, filament and printer presets.
    // Instead of a config file, a G-code may be loaded containing the full set of parameters.
    // In the future the configuration will likely be read from an AMF file as well.
    // If the file is loaded successfully, its print / filament / printer profiles will be activated.
    // capped_extruders receives the file's original extruder count when it had more than MAX_EXTRUDERS,
    // else 0 (a config bundle's capped presets are noted in the printers collection instead).
    ConfigSubstitutions load_config_file(const std::string &path,
                                         ForwardCompatibilitySubstitutionRule compatibility_rule,
                                         size_t *capped_extruders = nullptr);

    // Load a config bundle file, into presets and store the loaded presets into separate files
    // of the local configuration directory.
    // Load settings into the provided settings instance.
    // Activate the presets stored in the config bundle.
    // Returns the number of presets loaded successfully.
    enum LoadConfigBundleAttribute
    {
        // Save the profiles, which have been loaded.
        SaveImported,
        // Delete all old config profiles before loading.
        ResetUserProfile,
        // Load a system config bundle.
        LoadSystem,
        LoadVendorOnly,
    };
    using LoadConfigBundleAttributes = enum_bitmask<LoadConfigBundleAttribute>;
    // Load the config bundle based on the flags.
    // Don't do any config substitutions when loading a system profile, perform and report substitutions otherwise.
    std::pair<PresetsConfigSubstitutions, size_t> load_configbundle(
        const std::string &path, LoadConfigBundleAttributes flags,
        ForwardCompatibilitySubstitutionRule compatibility_rule);

    // Export a config bundle file containing all the presets and the names of the active presets.
    void export_configbundle(
        const std::string &path, bool export_system_settings = false, bool export_physical_printers = false,
        std::function<bool(const std::string &, const std::string &, std::string &)> secret_callback = nullptr);

    // Enable / disable the "- default -" preset.
    void set_default_suppressed(bool default_suppressed);

    // Set the filament preset name. As the name could come from the UI selection box,
    // an optional "(modified)" suffix will be removed from the filament name.
    void set_filament_preset(size_t idx, const std::string &name);

    // Read out the number of extruders from an active printer preset,
    // update size and content of filament_presets.
    void update_multi_material_filament_presets();

    EditedFilamentAt edited_filament_at(int extruder) const;

    // Keeps the edited filament on an extruder that exists. extruder is the extruder whose filament the
    // collection edits, zero based. While its slot exists, or it is negative (not known), nothing changes
    // and it is returned. Otherwise the lowest slot that names the edited filament is returned, nothing
    // else changes and unsaved edits stay. When no slot names it, 0 is returned: the collection selects
    // slot 0's filament and the unsaved edits of the filament whose extruder is gone are dropped. With no
    // slot at all nothing changes and -1 is returned.
    int realign_edited_filament(int extruder);

    // Whether cutting the filament slots to slot_count would drop unsaved filament edits. extruder is the
    // extruder whose filament the collection edits, zero based. True only when the cut removes slots, the
    // extruder is not negative and is at or above slot_count, the edited filament has unsaved edits and no
    // slot below slot_count names it: the state in which realign_edited_filament, after the cut, selects
    // slot 0's filament. Changes nothing.
    bool cut_drops_filament_edits(int extruder, size_t slot_count) const;

    // Update the is_compatible flag of all print and filament presets depending on whether they are marked
    // as compatible with the currently selected printer (and print in case of filament presets).
    // Also updates the is_visible flag of each preset.
    // If select_other_if_incompatible is true, then the print or filament preset is switched to some compatible
    // preset if the current print or filament preset is not compatible.
    void update_compatible(PresetSelectCompatibleType select_other_print_if_incompatible,
                           PresetSelectCompatibleType select_other_filament_if_incompatible);
    void update_compatible(PresetSelectCompatibleType select_other_if_incompatible)
    {
        this->update_compatible(select_other_if_incompatible, select_other_if_incompatible);
    }

    // Set the is_visible flag for printer vendors, printer models and printer variants
    // based on the user configuration.
    // If the "vendor" section is missing, enable all models and variants of the particular vendor.
    void load_installed_printers(const AppConfig &config);

    const std::string &get_preset_name_by_alias(const Preset::Type &preset_type, const std::string &alias,
                                                int extruder_id = -1);
    const std::string &get_preset_name_by_alias_invisible(const Preset::Type &preset_type,
                                                          const std::string &alias) const;

    // Reverts the options left out of a save to the saved preset's values, in the edited preset of the type. A
    // key is a comparison key (PresetCollection::dirty_options): an option, or "name#i" for one element.
    // "extruders_count" is the unsaved-changes dialog's row for a printer's extruder count and not a config key:
    // it restores the saved count, with the saved values of the extruders that come back. A key naming no
    // defined option is skipped. Returns whether the extruder count was restored; the caller then brings the
    // filament slots to the count (update_multi_material_filament_presets).
    bool revert_unselected_options(Preset::Type type, std::vector<std::string> unselected_options);

    // Saves the current preset of the type under new_name, with the unselected options reverted first.
    // filament_extruder is the extruder whose filament the filament collection is editing, zero based: the saved
    // filament goes on that extruder's slot when the slot held the edited filament, and on no slot otherwise.
    void save_changes_for_preset(const std::string &new_name, Preset::Type type,
                                 const std::vector<std::string> &unselected_options, size_t filament_extruder);
    // Transfer options form preset_from_name preset to preset_to_name preset and save preset_to_name preset as new new_name preset
    // Return false, if new preset wasn't saved
    bool transfer_and_save(Preset::Type type, const std::string &preset_from_name, const std::string &preset_to_name,
                           const std::string &new_name, const std::vector<std::string> &options);

    static const char *PREFLIGHT_BUNDLE;

    static std::array<Preset::Type, 3> types_list()
    {
        return {Preset::TYPE_PRINTER, Preset::TYPE_PRINT, Preset::TYPE_FILAMENT};
    }

private:
    // Filament names of the slots a printer switch dropped, by slot index, so a later switch to a
    // printer with more nozzles restores the project's assignment. Cleared when a project or a
    // config bundle establishes a new assignment.
    std::vector<std::string> m_parked_extruder_filaments;
    // What the last load did to a printer's installed build plate, for take_bed_type_installed_by_file. Not copied
    // with the bundle: it belongs to the load that made it.
    std::optional<BedTypeInstalledByFile> m_bed_type_installed_by_file;

    std::pair<PresetsConfigSubstitutions, std::string> load_system_presets(
        ForwardCompatibilitySubstitutionRule compatibility_rule, const std::set<std::string> &installed_models = {});
    // Merge one vendor's presets with the other vendor's presets, report duplicates.
    std::vector<std::string> merge_presets(PresetBundle &&other);
    // Update renamed_from and alias maps of system profiles.
    void update_system_maps();
    // Update alias maps
    void update_alias_maps();

    // Set the is_visible flag for filaments and sla materials,
    // apply defaults based on enabled printers when no filaments/materials are installed.
    void load_installed_filaments(AppConfig &config);

    // Load selections (current print, current filaments, current printer) from config.ini
    // This is done just once on application start up.
    void load_selections(AppConfig &config, const PresetPreferences &preferred_selection = PresetPreferences());

    // Load print, filament & printer presets from a config. If it is an external config, then the name is extracted from the external path.
    // and the external config is just referenced, not stored into user profile directory.
    // If it is not an external config, then the config will be stored into the user profile directory.
    void load_config_file_config(const std::string &name_or_path, bool is_external, DynamicPrintConfig &&config);
    ConfigSubstitutions load_config_file_config_bundle(const std::string &path, const boost::property_tree::ptree &tree,
                                                       ForwardCompatibilitySubstitutionRule compatibility_rule);

    DynamicPrintConfig full_fff_config() const;
};

ENABLE_ENUM_BITMASK_OPERATORS(PresetBundle::LoadConfigBundleAttribute)

// Copies bed texture and model files to 'data_dir()\printer' folder, if needed
// and updates the config accordingly
extern void copy_bed_model_and_texture_if_needed(DynamicPrintConfig &config);

} // namespace Luminary
