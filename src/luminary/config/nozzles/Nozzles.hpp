///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

class DynamicPrintConfig;

// One nozzle of a printer: a kind of nozzle the user owns, not a physical part, so two extruders may
// install the same one. The record lives in the printer preset's "nozzles" list, one JSON object per
// entry in the user's order. Its identity is its three facts plus its identifier: the diameter, the
// high-flow flag and the hardened flag (safe for abrasive filament: hardened steel, tungsten carbide,
// a ruby or diamond tip), and a free-text identifier the user may leave empty ("Bondtech", "Slice"),
// which tells apart two nozzles with the same facts. The installed nozzle of an extruder is written as
// those same four values per extruder: nozzle_diameter, nozzle_high_flow, nozzle_hardened and nozzle
// (the identifier), which everything downstream reads.
struct Nozzle
{
    double diameter{0.4}; // mm, stored exactly as the extruder's fact
    bool high_flow{false};
    bool hardened{false};
    std::string identifier; // optional, scrubbed; compared ignoring ASCII case
};

// Limits applied at parse: a list longer than this is cut (the rest counted as rejected), an
// identifier is cut to this many characters, and a diameter outside the range rejects its record.
inline constexpr size_t kMaxNozzles = 64;
inline constexpr size_t kMaxNozzleIdentifierLength = 64;
inline constexpr double kMinNozzleDiameter = 0.1;
inline constexpr double kMaxNozzleDiameter = 2.0;

// Two diameters are the same fact when they agree within this tolerance (the print profile's pin
// compares at the same resolution).
inline constexpr double kNozzleDiameterTolerance = 1e-3;

// An identifier as stored: control characters become spaces, runs of spaces stay, the ends are
// trimmed, cut to the limit (a multi-byte UTF-8 character is never split).
std::string scrub_nozzle_identifier(const std::string &identifier);
bool nozzle_identifiers_equal(std::string_view a, std::string_view b); // ASCII case-insensitive, trimmed

// The facts: the diameter within the tolerance and both flags equal.
bool nozzle_has_facts(const Nozzle &nozzle, double diameter, bool high_flow, bool hardened);
// The identity: the facts and the identifier.
bool nozzle_matches(const Nozzle &nozzle, double diameter, bool high_flow, bool hardened, std::string_view identifier);
bool same_nozzle(const Nozzle &a, const Nozzle &b);

// The entry with exactly this identity, or nullptr.
const Nozzle *find_nozzle(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow, bool hardened,
                          std::string_view identifier);
// The entry with this diameter, high-flow flag and identifier whatever its hardened flag, or nullptr
// (how an extruder written before nozzle_hardened was stored finds its entry).
const Nozzle *find_nozzle_ignoring_hardened(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow,
                                            std::string_view identifier);
// Among the entries with these facts: the one with no identifier, else the first; nullptr when none
// has the facts.
const Nozzle *find_nozzle_by_facts(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow, bool hardened);

// A name written by an earlier version ("0.4mm", "0.4 mm hardened", "0.6mm high flow", "0.4mm (2)")
// read as an identifier: the diameter prefix in either form and the space after it are removed when
// the name starts with the prefix of the given diameter, a trailing "high flow" that the flag
// generated is removed, a trailing " (N)" collision suffix is removed, and the rest is scrubbed. A
// name that starts with no such prefix is returned scrubbed and whole ("Bondtech" stays "Bondtech").
std::string legacy_nozzle_identifier(std::string_view name, double diameter, bool high_flow);

// One record: {"diameter":N,"high_flow":true|false,"hardened":true|false,"identifier":".."}. parse
// returns false on malformed JSON, a diameter that is missing, not a finite number or out of range, or
// any known member of the wrong type. high_flow and hardened are optional and read false when missing.
// identifier is optional and reads empty when missing; a record of the earlier form carries "name"
// instead, which is read through legacy_nozzle_identifier (when both are present, identifier wins).
// serialize writes the compact canonical form: both flags, the diameter in the shortest form that
// reads back to the same double (as the config serializes a float), and identifier only when it is
// not empty; it never writes "name".
bool parse_nozzle(const std::string &record, Nozzle &out);
std::string serialize_nozzle(const Nozzle &nozzle);

// The list as read from a printer preset, in record order. A record that fails to parse, repeats the
// identity of an earlier record, or comes after the first kMaxNozzles entries is skipped and counted.
// An empty record list stays empty here; seeding from the extruders' facts is normalize_nozzles_into's
// job. legacy_names runs parallel to nozzles: the scrubbed "name" of a record read from the earlier
// form, empty for a current record; migrated counts those records, so a caller can write the list back
// in the current form. A name was a unique key, so an extruder written against it resolves by it first.
struct NozzleList
{
    std::vector<Nozzle> nozzles;
    std::vector<std::string> legacy_names;
    size_t rejected{0};
    size_t migrated{0};
};
NozzleList parse_nozzles(const std::vector<std::string> &records);
std::vector<std::string> serialize_nozzles(const std::vector<Nozzle> &nozzles);

// What normalization reports. The callers fire the counters; this function counts nothing.
struct NozzleResolution
{
    size_t added{0};        // entries appended for an identity the list lacked
    size_t rejected{0};     // records skipped while reading the list
    size_t full{0};         // extruders whose identity had no entry and the list was already at kMaxNozzles
    size_t out_of_range{0}; // extruders whose diameter no record can hold (outside the range, or not finite)
    size_t current_kept{0}; // extruders of a list mixing both forms whose text is a current record's identifier
};

// Makes the list and the per-extruder installed values agree. A config without nozzle_diameter (a
// print or filament preset) is left untouched. Otherwise "nozzle" and "nozzle_hardened" are sized to
// nozzle_diameter's length first (created when missing; a short "nozzle_high_flow" or
// "nozzle_hardened" reads as the engine reads it, repeating its first value). Then, for every extruder
// i, the installed entry is, in this order:
// 0. when the list was read from the earlier form (migrated > 0) and nozzle[i] equals one of its
//    legacy_names (nozzle_identifiers_equal), that record: the extruder takes its whole identity, the
//    hardened flag included (a config written before nozzle_hardened was stored carries the default
//    false; the name was the key and says which nozzle it was). After this step a legacy nozzle[i] that
//    matched no name is kept as it is when it equals the identifier of a record read in the current form
//    (counted in current_kept), and is read through legacy_nozzle_identifier otherwise; a current file's
//    nozzle[i] is verbatim.
// 1. the entry with exactly the extruder's identity (diameter, high-flow flag, hardened flag, nozzle[i]);
// 2. when the extruder's hardened flag is false, the entry with the diameter, the high-flow flag and
//    nozzle[i] whatever its hardened flag, whose flag the extruder then takes (the legacy default false
//    never outranks the entry; a true with no exact entry is a real fact and is kept);
// 3. when nozzle[i] is empty, the entry find_nozzle_by_facts gives for the facts, whose identifier the
//    extruder then takes;
// 4. else a new entry with the extruder's identity appended to the list (an identifier the list does
//    not know travels with its facts: a project's nozzle arrives whole), or, at kMaxNozzles, no entry
//    (nozzle[i] = "", counted in full).
// A missing or empty list is seeded this way from the extruders alone. Writes "nozzles" when the list
// grew or any record was read from the earlier form, "nozzle" when it changed, and "nozzle_hardened"
// always. Never touches nozzle_diameter or nozzle_high_flow. Idempotent: a second pass changes
// nothing. Returns the list as it stands after the pass through out_list when given.
NozzleResolution normalize_nozzles_into(DynamicPrintConfig &config, std::vector<Nozzle> *out_list = nullptr);

} // namespace Luminary
