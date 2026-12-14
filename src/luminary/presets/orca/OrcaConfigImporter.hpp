///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"

#include "luminary/presets/preset/Preset.hpp"
#include "luminary/presets/preset/ProfileIntake.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

class PresetBundle;

class OrcaConfigImporter
{
public:
    // What the user chose to import.
    struct ImportOptions
    {
        bool import_printer = true;
        bool import_filaments = true;
        bool import_processes = true;
    };

    // A profile stored by the import: the name it is stored under, and the name shown after "renamed from", empty
    // when the results show no such line
    struct ImportedProfile
    {
        std::string name;
        std::string renamed_from;
    };

    // A profile the import could not save: the name it was to have, its file and the system's error
    struct ProfileNotSaved
    {
        std::string name;
        std::string file;
        std::error_code error;
    };

    // A stored profile whose OrcaSlicer parent was not found: the name it is stored under, the parent's name as the
    // bundle gives it, and the profile's type
    struct ParentNotFound
    {
        std::string name;
        std::string parent;
        Preset::Type type;
    };

    // Full result of an import operation.
    struct ImportResult
    {
        bool success = false;

        // Successfully imported profiles
        std::vector<ImportedProfile> imported_printers;
        std::vector<ImportedProfile> imported_filaments;
        std::vector<ImportedProfile> imported_prints;

        // Counts of cleanly-mapped settings per profile type
        int printer_settings_count = 0;
        int filament_settings_count = 0;
        int process_settings_count = 0;

        // Lossy mappings - imported but with data loss
        std::vector<std::string> lossy_mappings;

        // Orca keys not imported: keys with no matching preFlight setting, and keys whose value a setting refused
        std::vector<std::string> dropped_keys;

        // GCode placeholders that couldn't be fully translated
        std::vector<std::string> gcode_warnings;

        // Fatal errors (corrupt ZIP, invalid JSON, etc.)
        std::vector<std::string> errors;

        // Stored profiles whose OrcaSlicer parent was not found, each imported over preFlight's defaults
        std::vector<ParentNotFound> parents_not_found;

        // Stored filaments whose own file sets every build plate temperature it states to 0, imported with the build
        // plate not heated, each by the name it is stored under
        std::vector<std::string> bed_not_heated;

        // Profiles whose file could not be saved; they are not in the collection
        std::vector<ProfileNotSaved> not_saved;

        // The numbers each stored profile could not keep, listed for the notice of substituted values
        PresetsConfigSubstitutions substitutions;
    };

    // Parsed manifest from bundle_structure.json
    struct BundleManifest
    {
        std::string bundle_id;
        std::string bundle_type;
        std::vector<std::string> printer_configs;
        std::vector<std::string> filament_configs;
        std::vector<std::string> process_configs;
        std::string printer_preset_name;
        std::string version;
    };

    // Import from .orca_printer or .orca_filament file. The intake decides each profile's name, asking the user
    // when a name is already a profile's, before anything is stored.
    ImportResult import_bundle(const std::string &zip_path, PresetBundle &preset_bundle, const ImportOptions &options,
                               ProfileIntake &intake);

    // Parse a manifest from raw JSON (useful for preview before import).
    static BundleManifest parse_manifest(const std::string &json_content);

    // Translate GCode placeholders from Orca [bracket] to preFlight {brace} syntax.
    // Populates warnings vector with untranslatable placeholders.
    static std::string translate_gcode(const std::string &orca_gcode, const std::string &profile_name,
                                       const std::string &field_name, std::vector<std::string> &warnings);

    // A profile's type and its name in the bundle, and the name it is stored under
    using StoredProfileNames = std::map<std::pair<Preset::Type, std::string>, std::string>;

    // Changes the bundle's profile names in a printer's default print and filament profiles and in a filament's
    // compatible prints to the names those profiles are stored under. Each name is looked up once, by the text the
    // bundle gave; a name that is not in `stored` stays.
    static void point_to_stored_names(DynamicPrintConfig &config, Preset::Type type, const StoredProfileNames &stored);

    // parent_of holds each profile's name and the name it inherits, empty for none. Returns the names in the map's
    // order, each moved after its parent when the parent is in the map. A chain of parents that comes back to
    // itself keeps the map's order.
    static std::vector<std::string> resolution_order(const std::map<std::string, std::string> &parent_of);

private:
    // Read a file from the ZIP archive into a string. Returns empty on failure.
    static std::string read_zip_entry(void *zip_archive, const std::string &entry_name);

    // Parse one JSON profile and produce a DynamicPrintConfig with preFlight keys.
    // Returns the number of cleanly-mapped settings.
    // bed_not_heated, when given, is set when the profile's own plate temperatures leave the build plate not heated.
    int parse_and_map_profile(const std::string &json_content, Preset::Type preset_type, DynamicPrintConfig &out_config,
                              const std::string &profile_name, ImportResult &result, bool *bed_not_heated = nullptr);

    // Folds a filament's plate temperatures for one layer kind into one build plate temperature: the first plate above
    // 0 in a fixed order. Returns true when every plate the profile states is at 0, which is written as 0.
    bool map_bed_temperatures(const nlohmann::json &j, DynamicPrintConfig &config, bool is_initial_layer,
                              const std::string &profile_name, ImportResult &result);

    // Applies the parent's values to the keys the child did not set itself. Returns false when the parent is found
    // nowhere: not among the bundle's profiles, not among the user's and not usable from the bundled table of
    // OrcaSlicer's built-in profiles. profile_name names the profile in the log lines.
    bool resolve_inheritance(DynamicPrintConfig &config, const std::string &inherits, Preset::Type preset_type,
                             PresetBundle &bundle, const std::set<std::string> *explicit_keys,
                             const std::string &profile_name);

    // Looks the parent up in the bundled table of OrcaSlicer's built-in profiles, for a profile of any type. Only an
    // entry of the profile's own type is used, and only when its chain of parents within the table is whole: every
    // name in the table with that type, none met twice, at most table_chain_max_names of them. Returns true when the
    // chain's values were applied to the keys the child did not set itself. profile_name names the profile in the log
    // lines.
    bool load_orca_system_defaults(const std::string &parent_name, Preset::Type type, DynamicPrintConfig &config,
                                   const std::set<std::string> *explicit_keys, const std::string &profile_name);

    // Saves a single mapped profile into the preset bundle under the decision's name, over the user's profile only when
    // the decision replaces it. A new name the store refuses is numbered once through the intake and stored again,
    // and the decision takes that name. A profile that is not stored is listed in not_saved.
    ProfileStore save_preset(DynamicPrintConfig &config, ProfileIntakeDecision &decision,
                             const std::string &outside_name, Preset::Type preset_type, PresetBundle &bundle,
                             ProfileIntake &intake, ImportResult &result);

    // Profiles loaded from this bundle, keyed by name (for intra-bundle inheritance).
    std::map<std::string, DynamicPrintConfig> m_pending_profiles;
    // Track which pending profiles are which type.
    std::map<std::string, Preset::Type> m_pending_types;
    // The keys each pending profile's own file stored, which its parent never replaces.
    std::map<std::string, std::set<std::string>> m_pending_explicit_keys;
    // Pending filaments whose own plate temperatures leave the build plate not heated
    std::set<std::string> m_pending_bed_not_heated;

    // The most names a chain of parents in the bundled table may hold, the parent included
    static constexpr size_t table_chain_max_names = 16;

    // Cached Orca system profiles JSON (loaded lazily from resources).
    nlohmann::json m_orca_system_profiles;
    bool m_orca_system_loaded = false;
};

} // namespace Luminary
