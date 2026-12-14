///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

class ConfigBase;
class DynamicPrintConfig;
class PrintConfig;

// One bed type of a printer: a removable build plate the printer owns. The record lives in the
// printer preset's "bed_types" list as one JSON object per entry, in the order the user keeps the
// list; "bed_type" names the installed one. The name is the key: unique within a printer's list
// (compared case-insensitively, trimmed), and what a project, the G-code header and custom G-code
// carry.
struct BedType
{
    std::string name;
    double z_offset{0.}; // mm, added to every Z height when this bed type is installed
};

// The first entry of a list is the default bed type: the fallback when the installed name is not
// in the list. A list is never empty; a printer with no list has one entry of this name.
// Preset::normalize moves the printer-wide Z offset of a printer with no list into it, so a printer
// whose plates were never edited slices as it did.
inline constexpr const char *kDefaultBedTypeName = "Default build plate";

// Limits applied at parse: a list longer than this is cut (the rest counted as rejected) and a name is
// cut to this many characters. A Z offset has no limit: any finite number reads.
inline constexpr size_t kMaxBedTypes = 64;
inline constexpr size_t kMaxBedTypeNameLength = 64;

// A name as stored: control characters become spaces, the ends are trimmed, and it is cut to the
// length limit. Names reach the G-code header and custom G-code, so a line break never survives.
std::string scrub_bed_type_name(const std::string &name);

// Two names are the same key when they are equal after the scrub, ignoring ASCII case.
bool bed_type_names_equal(std::string_view a, std::string_view b);

// One record: a flat JSON object {"name":..,"z_offset":..}. parse returns false on a record it
// cannot read: malformed JSON, a name that is missing, not a string or empty after the scrub, a
// z_offset that is not a finite number, or a field of the wrong type. serialize writes the compact
// canonical form, the Z offset with up to three decimals.
bool parse_bed_type(const std::string &record, BedType &out);
std::string serialize_bed_type(const BedType &type);

// The list as read from a printer preset, in record order. An empty record list is the one-entry
// list of the default name. A record that fails to parse, repeats an earlier name or comes after
// the first kMaxBedTypes entries is skipped and counted in rejected. The function counts nothing
// itself; the loaders fire the counter from the field.
struct BedTypeList
{
    std::vector<BedType> types;
    size_t rejected{0};
};
BedTypeList parse_bed_types(const std::vector<std::string> &records);
std::vector<std::string> serialize_bed_types(const std::vector<BedType> &types);

// The entry with the name, or nullptr.
const BedType *find_bed_type(const std::vector<BedType> &types, std::string_view name);

// The installed bed type: the entry with the name, else the first entry (the default), with
// fell_back set when a non-empty name was not found. An empty name is the first entry without
// fell_back. types must be non-empty.
const BedType &resolve_bed_type(const std::vector<BedType> &types, std::string_view installed, bool *fell_back);

// The resolution step every engine config passes after its last apply: reads "bed_types" and
// "bed_type", writes "bed_type" back as the installed entry's name (so a missing name reads as the
// default it resolved to) and "bed_type_z_offset" as its offset, overwriting whatever the config
// carried. A config without the keys resolves to the default. With count_issues, fires
// BED_TYPE_MISSING when the installed name fell back and BED_TYPES_RECORD_REJECTED per skipped
// record; the GUI's full config, which is rebuilt on every change, passes false, and the console's
// finalize passes true, so a counter counts loads and never calls. A z_offset that is not 0 beside a
// list is set to 0 and counted as Z_OFFSET_BESIDE_LIST_DROPPED whatever count_issues says, so the
// engine never adds it to the plate's offset. Returns the resolved entry.
BedType resolve_bed_type_into(DynamicPrintConfig &config, bool count_issues);

// mm: how far a file's z_offset may lie from the installed plate's offset and still be its copy. Half the last
// decimal a record keeps.
inline constexpr double kZOffsetCopyTolerance = 0.0005;

// Whether the config has a build plate list: at least one record of its bed_types reads. A missing key, an empty
// list and a list whose records are all rejected are no list.
bool has_bed_type_list(const DynamicPrintConfig &config);

// The Z offset a version without build plate lists must read from this config's file: the installed plate's. Empty
// when the config has no list; its own z_offset is then written as it is.
std::optional<double> z_offset_copy(const DynamicPrintConfig &config);

// What zero_z_offset_beside_list found and did
struct ZOffsetBesideList
{
    bool has_list{false};          // the config has a build plate list
    bool zeroed{false};            // its z_offset was not 0 and is 0 now
    bool not_the_copy{false};      // its z_offset was farther than the tolerance from the installed plate's offset
    bool installed_missing{false}; // the list has no plate of the installed name, so the first plate's was compared
};

// Beside a build plate list z_offset is never added, so it is set to 0. installed names the installed plate. A
// config with no list, or with no z_offset key, is left as it is. Counts nothing; the callers count.
ZOffsetBesideList zero_z_offset_beside_list(DynamicPrintConfig &config, std::string_view installed);

// For the console, called after layer has been applied over assembled. When layer has a z_offset and no bed_types
// key, and assembled has a build plate list, the plate assembled installs takes that offset, the list is written
// back and assembled's z_offset is set to 0. Returns true when it did; in every other case nothing changes.
bool apply_z_offset_layer(DynamicPrintConfig &assembled, const ConfigBase &layer);

// The Z offset the engine adds to every Z height, as a setting's text: the config's z_offset plus the offset of its
// installed build plate. A preprocessing script reads it as z_offset, and the z_offset placeholder of custom G-code
// gives the same number. Beside a build plate list z_offset is 0, so this is the installed plate's offset. A sum that
// is not finite throws, as every number's text does.
std::string total_z_offset_text(const PrintConfig &config);

// The build plate a loaded file installed on a printer, and the plate that printer showed before
struct BedTypeInstalledByFile
{
    std::string file;     // the file's name, as the load was given it
    std::string printer;  // the name of the printer preset the plate was installed on
    BedType installed;    // the plate the file installed, with the Z offset the printer prints at now
    std::string replaced; // the name of the plate that printer showed as installed before the load
};

} // namespace Luminary
