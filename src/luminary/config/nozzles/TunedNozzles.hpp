///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Nozzles.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace Luminary
{

class DynamicPrintConfig;

// The print profile's tuned nozzles (print_nozzles): the nozzles the profile was tuned on, one record per nozzle in
// the printer list's grammar (serialize_nozzle). A profile tuned on a 0.40 high-flow nozzle is not tuned for the
// plain 0.40, and two nozzles with the same facts are told apart by their identifier, so a record is the whole
// identity and nothing here reduces one to its facts. The check reads a record as what was ticked: the qualifiers
// it carries (an identifier, the hardened flag) are required of the installed nozzle, the ones it lacks are not
// (tuned_nozzle_accepts).
struct TunedNozzles
{
    std::vector<Nozzle> nozzles;
    size_t rejected{0}; // records skipped while reading: malformed, a repeated identity, or past kMaxNozzles
};
// The pin as stored, in record order. A missing key reads empty. Counts nothing; the caller fires the counter.
TunedNozzles read_tuned_nozzles(const DynamicPrintConfig &config);

// The one form every GUI load and every write stores: distinct by identity (same_nozzle, the first kept), ordered by
// the exact diameter value (a plain comparison, never the tolerance: a tolerance is not a strict weak ordering), then
// plain before high flow, then plain before hardened, then identifier ignoring ASCII case; cut at kMaxNozzles. Each
// identifier is written scrubbed (scrub_nozzle_identifier), so the stored form sorts as it was sorted and a second
// pass changes nothing.
std::vector<Nozzle> canonical_tuned_nozzles(const std::vector<Nozzle> &nozzles);

// The tuned nozzles a legacy pin stands for. The pin held one diameter per extruder (print_nozzle_diameters) and,
// optionally, one high-flow flag per extruder (print_high_flow_nozzle), each as the config writes a vector: values
// separated by commas, a flag written 1 or 0. Each diameter becomes a record with no identifier and the hardened flag
// clear, which accepts any identifier and a hardened nozzle. It carries the flag at its index; where the pin holds no
// flag for that index (an empty or shorter flag list: the flag was the printer's), it becomes two records, plain and
// high flow, so that flag raises no mismatch. A diameter that is not a finite number within kMinNozzleDiameter to
// kMaxNozzleDiameter makes no record, and a flag other than 1 or 0 beside a usable diameter reads as no flag; each is
// counted in rejected. A flag past the last diameter is ignored. An empty or blank diameter list makes no record. The records are in canonical form (canonical_tuned_nozzles). Counts
// nothing; the caller fires the counters.
struct LegacyPinNozzles
{
    std::vector<Nozzle> nozzles;
    size_t rejected{0};
};
LegacyPinNozzles legacy_pin_tuned_nozzles(const std::string &diameters, const std::string &high_flow);

// The extruder's installed identity as the config stores it: nozzle_diameter, nozzle_high_flow, nozzle_hardened and
// nozzle read at the extruder, a short vector repeating its first value, a missing or empty flag vector reading
// false, a missing or empty nozzle reading empty, a missing or empty nozzle_diameter reading the default 0.4 (the
// callers that care check nozzle_diameter first; get_at on an empty vector is never reached).
Nozzle installed_nozzle_identity(const DynamicPrintConfig &config, size_t extruder);

// Whether a tuned record accepts an installed nozzle: the diameter within kNozzleDiameterTolerance and the high-flow
// flag equal, both ways; the identifier required only when the record carries one (equal ignoring ASCII case, as
// nozzle_identifiers_equal reads them); the hardened flag required only when the record is hardened. So "0.40mm,
// high flow" accepts any 0.40 high-flow nozzle, a plain 0.40 record accepts a hardened 0.40 (the abrasive check is
// the hardened flag's warning), and "0.40mm, Bondtech" accepts only the Bondtech.
bool tuned_nozzle_accepts(const Nozzle &record, const Nozzle &installed);

// "0.40mm, high flow, hardened, Bondtech": the diameter with two decimals and "mm" (the general form for a magnitude
// the fixed form cannot hold), then each flag that is set and the identifier when it is not empty. English, for the
// console; the GUI prints the same shape translated (nozzle_description).
std::string nozzle_text(const Nozzle &nozzle);
// The records' texts joined by "; "; empty for an empty list.
std::string nozzles_text(const std::vector<Nozzle> &nozzles);

// The extruders of `used` whose installed identity (installed_nozzle_identity) no record of the pin accepts
// (tuned_nozzle_accepts), in the order of `used`, each at most once. An empty or missing pin means any nozzle: an
// empty result.
// A config lacking nozzle_diameter, or holding an empty one, gives an empty result. Print::validate turns a
// non-empty result into its warning token; the console prints and counts it.
std::vector<unsigned int> tuned_nozzle_mismatch_extruders(const DynamicPrintConfig &config,
                                                          const std::vector<unsigned int> &used);

} // namespace Luminary
