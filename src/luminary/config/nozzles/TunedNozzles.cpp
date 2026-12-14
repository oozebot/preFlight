///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "TunedNozzles.hpp"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <utility>

#include <fast_float.h>

#include "LocalesUtils.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

namespace
{

unsigned char ascii_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : c;
}

// Identifiers ordered ignoring ASCII case; bytes above ASCII compare as unsigned values, so the order is the same
// whatever the signedness of char
bool identifier_less(const std::string &a, const std::string &b)
{
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
    {
        const unsigned char x = ascii_lower(static_cast<unsigned char>(a[i]));
        const unsigned char y = ascii_lower(static_cast<unsigned char>(b[i]));
        if (x != y)
            return x < y;
    }
    return a.size() < b.size();
}

// The canonical order: the exact diameter value (a NaN, which no record holds, last), then plain before high flow,
// then plain before hardened, then the identifier ignoring ASCII case. A strict weak ordering: no tolerance enters.
bool tuned_order(const Nozzle &a, const Nozzle &b)
{
    const bool a_nan = std::isnan(a.diameter);
    const bool b_nan = std::isnan(b.diameter);
    if (a_nan != b_nan)
        return b_nan;
    if (!a_nan && a.diameter != b.diameter)
        return a.diameter < b.diameter;
    if (a.high_flow != b.high_flow)
        return !a.high_flow;
    if (a.hardened != b.hardened)
        return !a.hardened;
    return identifier_less(a.identifier, b.identifier);
}

std::string trim_spaces(const std::string &text)
{
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// A config vector's values as written, split on commas and trimmed, as the config's own vector reader splits them: a
// blank text has no value and a trailing comma adds none
std::vector<std::string> split_vector_text(const std::string &text)
{
    std::vector<std::string> values;
    const std::string trimmed = trim_spaces(text);
    if (trimmed.empty())
        return values;
    size_t start = 0;
    for (;;)
    {
        const size_t comma = trimmed.find(',', start);
        if (comma == std::string::npos)
        {
            values.push_back(trim_spaces(trimmed.substr(start)));
            break;
        }
        values.push_back(trim_spaces(trimmed.substr(start, comma - start)));
        start = comma + 1;
        if (start == trimmed.size())
            break;
    }
    return values;
}

// The whole text read as one finite number, with a decimal point whatever the locale
bool read_finite_number(const std::string &text, double &out)
{
    double value = 0.;
    const char *end = text.data() + text.size();
    const auto result = fast_float::from_chars(text.data(), end, value);
    if (text.empty() || result.ec != std::errc() || result.ptr != end || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

} // namespace

TunedNozzles read_tuned_nozzles(const DynamicPrintConfig &config)
{
    TunedNozzles pin;
    const ConfigOptionStrings *records = config.option<ConfigOptionStrings>("print_nozzles");
    if (records == nullptr)
        return pin;
    // The pin has no earlier form of its own, so the list's migration fields are not used
    NozzleList list = parse_nozzles(records->values);
    pin.nozzles = std::move(list.nozzles);
    pin.rejected = list.rejected;
    return pin;
}

std::vector<Nozzle> canonical_tuned_nozzles(const std::vector<Nozzle> &nozzles)
{
    // Distinct in input order first, so of two identities within the tolerance the first one stays. Each
    // identifier is kept as it is stored (scrubbed), so the order below is the order the written records read
    // back in.
    std::vector<Nozzle> out;
    out.reserve(nozzles.size());
    for (const Nozzle &nozzle : nozzles)
    {
        if (std::any_of(out.begin(), out.end(), [&nozzle](const Nozzle &kept) { return same_nozzle(kept, nozzle); }))
            continue;
        Nozzle stored = nozzle;
        stored.identifier = scrub_nozzle_identifier(nozzle.identifier);
        out.push_back(std::move(stored));
    }
    std::stable_sort(out.begin(), out.end(), tuned_order);
    if (out.size() > kMaxNozzles)
        out.resize(kMaxNozzles);
    return out;
}

LegacyPinNozzles legacy_pin_tuned_nozzles(const std::string &diameters, const std::string &high_flow)
{
    LegacyPinNozzles pin;
    const std::vector<std::string> diameter_values = split_vector_text(diameters);
    const std::vector<std::string> flag_values = split_vector_text(high_flow);
    std::vector<Nozzle> nozzles;
    for (size_t i = 0; i < diameter_values.size(); ++i)
    {
        double diameter = 0.;
        // A record outside the range would not read back, and clamping would pin a nozzle the profile never named
        if (!read_finite_number(diameter_values[i], diameter) || diameter < kMinNozzleDiameter ||
            diameter > kMaxNozzleDiameter)
        {
            ++pin.rejected;
            continue;
        }
        Nozzle record;
        record.diameter = diameter;
        if (i < flag_values.size() && (flag_values[i] == "1" || flag_values[i] == "0"))
        {
            record.high_flow = flag_values[i] == "1";
            nozzles.push_back(record);
            continue;
        }
        if (i < flag_values.size())
            ++pin.rejected;
        // No flag pinned for this extruder: either flag is accepted
        nozzles.push_back(record);
        record.high_flow = true;
        nozzles.push_back(record);
    }
    pin.nozzles = canonical_tuned_nozzles(nozzles);
    return pin;
}

Nozzle installed_nozzle_identity(const DynamicPrintConfig &config, size_t extruder)
{
    // Each key read as the engine reads a per-extruder vector: a short vector repeats its first value
    Nozzle identity;
    if (const auto *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
        diameters != nullptr && !diameters->values.empty())
        identity.diameter = diameters->get_at(extruder);
    if (const auto *high_flow = config.option<ConfigOptionBools>("nozzle_high_flow");
        high_flow != nullptr && !high_flow->values.empty())
        identity.high_flow = high_flow->get_at(extruder);
    if (const auto *hardened = config.option<ConfigOptionBools>("nozzle_hardened");
        hardened != nullptr && !hardened->values.empty())
        identity.hardened = hardened->get_at(extruder);
    if (const auto *identifiers = config.option<ConfigOptionStrings>("nozzle");
        identifiers != nullptr && !identifiers->values.empty())
        identity.identifier = identifiers->get_at(extruder);
    return identity;
}

bool tuned_nozzle_accepts(const Nozzle &record, const Nozzle &installed)
{
    // The diameter and the high-flow flag are strict both ways, the diameter compared as nozzle_has_facts compares it
    // (a NaN accepts nothing); the hardened flag and the identifier are required only when the record carries them,
    // an identifier that scrubs to nothing being none, as nozzle_identifiers_equal reads it
    return std::abs(record.diameter - installed.diameter) <= kNozzleDiameterTolerance &&
           record.high_flow == installed.high_flow && (!record.hardened || installed.hardened) &&
           (scrub_nozzle_identifier(record.identifier).empty() ||
            nozzle_identifiers_equal(record.identifier, installed.identifier));
}

std::string nozzle_text(const Nozzle &nozzle)
{
    // Two decimals; a magnitude too large for the fixed form (only a hand-edited file holds one) takes the general
    // form, which always fits the formatter's buffer
    std::string text = float_to_string_decimal_point(nozzle.diameter, std::abs(nozzle.diameter) < 1e15 ? 2 : -1) + "mm";
    if (nozzle.high_flow)
        text += ", high flow";
    if (nozzle.hardened)
        text += ", hardened";
    if (const std::string identifier = scrub_nozzle_identifier(nozzle.identifier); !identifier.empty())
        text += ", " + identifier;
    return text;
}

std::string nozzles_text(const std::vector<Nozzle> &nozzles)
{
    std::string text;
    for (const Nozzle &nozzle : nozzles)
    {
        if (!text.empty())
            text += "; ";
        text += nozzle_text(nozzle);
    }
    return text;
}

std::vector<unsigned int> tuned_nozzle_mismatch_extruders(const DynamicPrintConfig &config,
                                                          const std::vector<unsigned int> &used)
{
    std::vector<unsigned int> out;
    const ConfigOptionFloats *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    if (diameters == nullptr || diameters->values.empty())
        return out;
    const TunedNozzles pin = read_tuned_nozzles(config);
    if (pin.nozzles.empty())
        return out;
    for (const unsigned int extruder : used)
    {
        if (std::find(out.begin(), out.end(), extruder) != out.end())
            continue;
        const Nozzle installed = installed_nozzle_identity(config, extruder);
        if (std::none_of(pin.nozzles.begin(), pin.nozzles.end(),
                         [&installed](const Nozzle &record) { return tuned_nozzle_accepts(record, installed); }))
            out.push_back(extruder);
    }
    return out;
}

} // namespace Luminary
