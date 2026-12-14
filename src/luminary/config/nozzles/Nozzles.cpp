///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Nozzles.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iomanip>
#include <locale>
#include <sstream>
#include <system_error>
#include <utility>

#include <boost/property_tree/ptree.hpp>
#include <fast_float.h>

#include "LocalesUtils.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/text/Json.hpp"

namespace Luminary
{

namespace
{

// The JSON type of a member value
enum class JsonKind
{
    String,
    Number,
    Literal,
    Object,
    Array
};

// The kind of every member value of the top-level object, in member order; empty when the top level
// is not an object. Boost's tree keeps a string, a number and a literal alike as text, so the kinds
// are read from the record itself. The text is valid JSON (the parser accepted it), so a colon
// outside a string at depth 1 always separates a top-level member's key from its value.
std::vector<JsonKind> top_level_member_kinds(const std::string &text)
{
    std::vector<JsonKind> kinds;
    size_t depth = 0;
    bool started = false;
    bool in_string = false;
    bool escaped = false;
    bool value_next = false;
    for (const char c : text)
    {
        if (in_string)
        {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        if (!started)
        {
            if (c != '{')
                return {};
            started = true;
        }
        if (value_next)
        {
            value_next = false;
            if (c == '"')
                kinds.push_back(JsonKind::String);
            else if (c == '{')
                kinds.push_back(JsonKind::Object);
            else if (c == '[')
                kinds.push_back(JsonKind::Array);
            else if (c == 't' || c == 'f' || c == 'n')
                kinds.push_back(JsonKind::Literal);
            else
                kinds.push_back(JsonKind::Number);
        }
        switch (c)
        {
        case '"':
            in_string = true;
            break;
        case '{':
        case '[':
            ++depth;
            break;
        case '}':
        case ']':
            if (depth > 0)
                --depth;
            break;
        case ':':
            if (depth == 1)
                value_next = true;
            break;
        default:
            break;
        }
    }
    return kinds;
}

// A strict, locale-independent number: the whole text, finite.
bool parse_finite_number(const std::string &text, double &out)
{
    if (text.empty())
        return false;
    double value = 0.;
    const char *end = text.data() + text.size();
    const auto result = fast_float::from_chars(text.data(), end, value);
    if (result.ec != std::errc() || result.ptr != end || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

// A JSON boolean as the tree keeps it; null, the other literal, is the wrong type
bool parse_flag(const std::string &text, bool &out)
{
    if (text != "true" && text != "false")
        return false;
    out = text == "true";
    return true;
}

void append_json_string(std::string &out, const std::string &text)
{
    out += '"';
    for (const char c : text)
    {
        switch (c)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            // Any other control character is escaped so the record stays valid JSON
            if (static_cast<unsigned char>(c) < 0x20)
            {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(static_cast<unsigned char>(c)));
                out += escaped;
            }
            else
                out += c;
            break;
        }
    }
    out += '"';
}

bool diameter_in_range(double diameter)
{
    return std::isfinite(diameter) && diameter >= kMinNozzleDiameter && diameter <= kMaxNozzleDiameter;
}

// Within the range, so a written record always parses back
double diameter_within_range(double diameter)
{
    if (!std::isfinite(diameter))
        diameter = Nozzle().diameter;
    return std::clamp(diameter, kMinNozzleDiameter, kMaxNozzleDiameter);
}

// The shortest decimal text that reads back to the same double, with a decimal point whatever the
// locale. A value read from text of up to six significant digits, which is how the config writes a
// float, gets the same text the config writes for it.
std::string format_diameter(double diameter)
{
    diameter = diameter_within_range(diameter);
    std::string text;
    for (int digits = 1; digits <= 17; ++digits)
    {
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << std::setprecision(digits) << diameter;
        text = stream.str();
        double read_back = 0.;
        if (parse_finite_number(text, read_back) && read_back == diameter)
            break;
    }
    return text;
}

// Up to two decimals with the trailing zeros trimmed: the diameter as the earlier form wrote it at the
// start of a nozzle's name ("0.4", "0.25", "1")
std::string legacy_name_diameter(double diameter)
{
    std::string text = float_to_string_decimal_point(diameter_within_range(diameter), 2);
    if (text.find('.') != std::string::npos)
    {
        while (!text.empty() && text.back() == '0')
            text.pop_back();
        if (!text.empty() && text.back() == '.')
            text.pop_back();
    }
    return text;
}

// The first limit characters of a UTF-8 text, a multi-byte character never split, with the spaces
// the cut leaves at the end trimmed
std::string cut_to_characters(const std::string &text, size_t limit)
{
    std::string out;
    out.reserve(text.size());
    size_t characters = 0;
    for (const char c : text)
    {
        const bool lead = (static_cast<unsigned char>(c) & 0xC0) != 0x80;
        if (lead && characters == limit)
            break;
        if (lead)
            ++characters;
        out += c;
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

// Bytes above ASCII compare as they are, so a UTF-8 identifier matches only its own spelling
bool equal_ignoring_ascii_case(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return false;
    return true;
}

// A control character counts as a space, as the scrub turns it into one
bool is_identifier_space(char c)
{
    const unsigned char byte = static_cast<unsigned char>(c);
    return byte <= 0x20 || byte == 0x7F;
}

std::string_view trim_identifier_spaces(std::string_view text)
{
    while (!text.empty() && is_identifier_space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && is_identifier_space(text.back()))
        text.remove_suffix(1);
    return text;
}

// Removes a trailing "(N)", N one or more digits, that stands alone or follows a space, and the
// spaces before it
void strip_collision_number(std::string_view &text)
{
    if (text.empty() || text.back() != ')')
        return;
    const size_t open = text.rfind('(');
    if (open == std::string_view::npos || open + 2 >= text.size())
        return;
    const std::string_view digits = text.substr(open + 1, text.size() - open - 2);
    if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return;
    const std::string_view before = text.substr(0, open);
    if (!before.empty() && !is_identifier_space(before.back()))
        return;
    text = trim_identifier_spaces(before);
}

// Removes trailing words (compared ignoring ASCII case) that stand alone or follow a space, and the
// spaces before them
void strip_trailing_words(std::string_view &text, std::string_view words)
{
    if (text.size() < words.size() || !equal_ignoring_ascii_case(text.substr(text.size() - words.size()), words))
        return;
    const std::string_view before = text.substr(0, text.size() - words.size());
    if (!before.empty() && !is_identifier_space(before.back()))
        return;
    text = trim_identifier_spaces(before);
}

} // namespace

std::string scrub_nozzle_identifier(const std::string &identifier)
{
    std::string spaced = identifier;
    for (char &c : spaced)
    {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F)
            c = ' ';
    }
    const size_t first = spaced.find_first_not_of(' ');
    if (first == std::string::npos)
        return {};
    const size_t last = spaced.find_last_not_of(' ');
    return cut_to_characters(spaced.substr(first, last - first + 1), kMaxNozzleIdentifierLength);
}

bool nozzle_identifiers_equal(std::string_view a, std::string_view b)
{
    return equal_ignoring_ascii_case(scrub_nozzle_identifier(std::string(a)), scrub_nozzle_identifier(std::string(b)));
}

bool nozzle_has_facts(const Nozzle &nozzle, double diameter, bool high_flow, bool hardened)
{
    return nozzle.high_flow == high_flow && nozzle.hardened == hardened &&
           std::abs(nozzle.diameter - diameter) <= kNozzleDiameterTolerance;
}

bool nozzle_matches(const Nozzle &nozzle, double diameter, bool high_flow, bool hardened, std::string_view identifier)
{
    return nozzle_has_facts(nozzle, diameter, high_flow, hardened) &&
           nozzle_identifiers_equal(nozzle.identifier, identifier);
}

bool same_nozzle(const Nozzle &a, const Nozzle &b)
{
    return nozzle_matches(a, b.diameter, b.high_flow, b.hardened, b.identifier);
}

const Nozzle *find_nozzle(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow, bool hardened,
                          std::string_view identifier)
{
    for (const Nozzle &nozzle : nozzles)
        if (nozzle_matches(nozzle, diameter, high_flow, hardened, identifier))
            return &nozzle;
    return nullptr;
}

const Nozzle *find_nozzle_ignoring_hardened(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow,
                                            std::string_view identifier)
{
    for (const Nozzle &nozzle : nozzles)
        if (nozzle_matches(nozzle, diameter, high_flow, nozzle.hardened, identifier))
            return &nozzle;
    return nullptr;
}

const Nozzle *find_nozzle_by_facts(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow, bool hardened)
{
    const Nozzle *first = nullptr;
    for (const Nozzle &nozzle : nozzles)
    {
        if (!nozzle_has_facts(nozzle, diameter, high_flow, hardened))
            continue;
        if (trim_identifier_spaces(nozzle.identifier).empty())
            return &nozzle;
        if (first == nullptr)
            first = &nozzle;
    }
    return first;
}

std::string legacy_nozzle_identifier(std::string_view name, double diameter, bool high_flow)
{
    std::string_view text = trim_identifier_spaces(name);
    // The prefix counts only as a whole word, so "0.4mmx" keeps it; "0.4 mm" is the same prefix
    const std::string number = legacy_name_diameter(diameter);
    for (const std::string &prefix : {number + "mm", number + " mm"})
    {
        if (text.size() < prefix.size() || !equal_ignoring_ascii_case(text.substr(0, prefix.size()), prefix))
            continue;
        const std::string_view rest = text.substr(prefix.size());
        if (!rest.empty() && !is_identifier_space(rest.front()))
            continue;
        // After the prefix: the user's words, then the suffixes the earlier form generated, a
        // collision number last
        text = trim_identifier_spaces(rest);
        strip_collision_number(text);
        if (high_flow)
            strip_trailing_words(text, "high flow");
        break;
    }
    return scrub_nozzle_identifier(std::string(text));
}

namespace
{

// A record as parse_nozzle reads it. legacy is set for a record of the earlier form, which carries
// "name" and no "identifier", and legacy_name then holds that name scrubbed.
bool read_record(const std::string &record, Nozzle &out, bool &legacy, std::string &legacy_name)
{
    boost::property_tree::ptree tree;
    try
    {
        read_json_bounded(record, tree);
    }
    catch (const std::exception &)
    {
        return false;
    }
    if (tree.empty())
        return false;
    // One kind per member of the object; an array's children have empty names and no kinds
    const std::vector<JsonKind> kinds = top_level_member_kinds(record);
    if (kinds.size() != tree.size())
        return false;

    const boost::property_tree::ptree *name = nullptr;
    const boost::property_tree::ptree *identifier = nullptr;
    const boost::property_tree::ptree *diameter = nullptr;
    const boost::property_tree::ptree *high_flow = nullptr;
    const boost::property_tree::ptree *hardened = nullptr;
    size_t index = 0;
    for (const auto &member : tree)
    {
        const std::string &key = member.first;
        const JsonKind kind = kinds[index++];
        if (key.empty())
            return false;
        // A known member given twice or with the wrong type rejects the record; other members are
        // ignored, so a record written with more fields still reads
        const boost::property_tree::ptree **slot = nullptr;
        JsonKind expected = JsonKind::String;
        if (key == "name")
            slot = &name;
        else if (key == "identifier")
            slot = &identifier;
        else if (key == "diameter")
        {
            slot = &diameter;
            expected = JsonKind::Number;
        }
        else if (key == "high_flow")
        {
            slot = &high_flow;
            expected = JsonKind::Literal;
        }
        else if (key == "hardened")
        {
            slot = &hardened;
            expected = JsonKind::Literal;
        }
        if (slot == nullptr)
            continue;
        if (*slot != nullptr || kind != expected)
            return false;
        *slot = &member.second;
    }

    Nozzle nozzle;
    if (diameter == nullptr)
        return false;
    double value = 0.;
    if (!parse_finite_number(diameter->data(), value) || !diameter_in_range(value))
        return false;
    nozzle.diameter = value;
    // The flags are optional and read false when missing
    if (high_flow != nullptr && !parse_flag(high_flow->data(), nozzle.high_flow))
        return false;
    if (hardened != nullptr && !parse_flag(hardened->data(), nozzle.hardened))
        return false;
    // Neither text is required and either may be empty; the identifier wins over a name
    bool from_name = false;
    std::string scrubbed_name;
    if (identifier != nullptr)
        nozzle.identifier = scrub_nozzle_identifier(identifier->data());
    else if (name != nullptr)
    {
        nozzle.identifier = legacy_nozzle_identifier(name->data(), nozzle.diameter, nozzle.high_flow);
        scrubbed_name = scrub_nozzle_identifier(name->data());
        from_name = true;
    }
    out = std::move(nozzle);
    legacy = from_name;
    legacy_name = std::move(scrubbed_name);
    return true;
}

} // namespace

bool parse_nozzle(const std::string &record, Nozzle &out)
{
    bool legacy = false;
    std::string legacy_name;
    return read_record(record, out, legacy, legacy_name);
}

std::string serialize_nozzle(const Nozzle &nozzle)
{
    std::string out = "{\"diameter\":";
    out += format_diameter(nozzle.diameter);
    out += ",\"high_flow\":";
    out += nozzle.high_flow ? "true" : "false";
    out += ",\"hardened\":";
    out += nozzle.hardened ? "true" : "false";
    // An empty identifier is left out, so a nozzle without one reads back the same
    if (const std::string identifier = scrub_nozzle_identifier(nozzle.identifier); !identifier.empty())
    {
        out += ",\"identifier\":";
        append_json_string(out, identifier);
    }
    out += '}';
    return out;
}

NozzleList parse_nozzles(const std::vector<std::string> &records)
{
    NozzleList list;
    for (const std::string &record : records)
    {
        Nozzle nozzle;
        bool legacy = false;
        std::string legacy_name;
        if (list.nozzles.size() == kMaxNozzles || !read_record(record, nozzle, legacy, legacy_name) ||
            std::any_of(list.nozzles.begin(), list.nozzles.end(),
                        [&nozzle](const Nozzle &kept) { return same_nozzle(kept, nozzle); }))
        {
            ++list.rejected;
            continue;
        }
        list.nozzles.push_back(std::move(nozzle));
        list.legacy_names.push_back(std::move(legacy_name));
        if (legacy)
            ++list.migrated;
    }
    return list;
}

std::vector<std::string> serialize_nozzles(const std::vector<Nozzle> &nozzles)
{
    std::vector<std::string> records;
    records.reserve(nozzles.size());
    for (const Nozzle &nozzle : nozzles)
        records.push_back(serialize_nozzle(nozzle));
    return records;
}

namespace
{

// Steps 1 to 3 of the resolution: the entry with the identity; else, for an extruder not marked
// hardened, the entry with the identity whatever its hardened flag; else, for an empty identifier,
// the entry the facts give
const Nozzle *resolve_installed(const std::vector<Nozzle> &nozzles, double diameter, bool high_flow, bool hardened,
                                const std::string &identifier)
{
    const Nozzle *found = find_nozzle(nozzles, diameter, high_flow, hardened, identifier);
    if (found == nullptr && !hardened)
        found = find_nozzle_ignoring_hardened(nozzles, diameter, high_flow, identifier);
    if (found == nullptr && trim_identifier_spaces(identifier).empty())
        found = find_nozzle_by_facts(nozzles, diameter, high_flow, hardened);
    return found;
}

} // namespace

NozzleResolution normalize_nozzles_into(DynamicPrintConfig &config, std::vector<Nozzle> *out_list)
{
    const ConfigOptionStrings *records = config.option<ConfigOptionStrings>("nozzles");
    NozzleList list = parse_nozzles(records != nullptr ? records->values : std::vector<std::string>());
    NozzleResolution result;
    result.rejected = list.rejected;

    const ConfigOptionFloats *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    if (diameters == nullptr)
    {
        if (out_list != nullptr)
            *out_list = std::move(list.nozzles);
        return result;
    }
    const ConfigOptionBools *high_flows = config.option<ConfigOptionBools>("nozzle_high_flow");
    const size_t extruders = diameters->values.size();

    // The installed identifier and hardened flag per extruder, sized to the extruders: the console never
    // resizes the per-extruder vectors, so this pass does. A short hardened vector repeats its first
    // value, as the engine reads it
    std::vector<std::string> identifiers;
    if (const ConfigOptionStrings *installed = config.option<ConfigOptionStrings>("nozzle"); installed != nullptr)
        identifiers = installed->values;
    identifiers.resize(extruders);
    std::vector<unsigned char> hardened(extruders, 0);
    if (const ConfigOptionBools *flags = config.option<ConfigOptionBools>("nozzle_hardened");
        flags != nullptr && !flags->values.empty())
        for (size_t i = 0; i < extruders; ++i)
            hardened[i] = flags->get_at(i) ? 1 : 0;

    // Entries appended to a list that started empty are its seed, which is not counted: no file
    // written before the list existed has one
    const bool seeding = list.nozzles.empty();
    const bool legacy = list.migrated > 0;
    // The records read from the file; the ones appended below come after them
    const size_t records_read = list.nozzles.size();
    bool grew = false;
    for (size_t i = 0; i < extruders; ++i)
    {
        const double diameter = diameters->values[i];
        // Read as the engine reads a per-extruder flag: a short vector repeats its first value
        const bool high_flow = high_flows != nullptr && !high_flows->values.empty() && high_flows->get_at(i);
        bool is_hardened = hardened[i] != 0;
        std::string &identifier = identifiers[i];

        // 0. A list of the earlier form was keyed by a unique name, so a name that names one of its
        // records says which nozzle the extruder had, hardened or not. A text that is the identifier
        // of a record read in the current form is kept as it is; any other name is read as the
        // earlier form wrote it
        if (legacy)
        {
            const Nozzle *named = nullptr;
            if (!trim_identifier_spaces(identifier).empty())
                for (size_t k = 0; k < list.nozzles.size() && named == nullptr; ++k)
                    if (!list.legacy_names[k].empty() && nozzle_identifiers_equal(list.legacy_names[k], identifier))
                        named = &list.nozzles[k];
            // A current identifier may start with its diameter ("0.4mm Bondtech"), which the earlier
            // form's reading would cut off
            bool current = false;
            if (named == nullptr && !trim_identifier_spaces(identifier).empty())
                for (size_t k = 0; k < records_read && !current; ++k)
                    current = list.legacy_names[k].empty() && !list.nozzles[k].identifier.empty() &&
                              nozzle_identifiers_equal(list.nozzles[k].identifier, identifier);
            if (named != nullptr)
            {
                is_hardened = named->hardened;
                identifier = named->identifier;
            }
            else if (current)
                ++result.current_kept;
            else
                identifier = legacy_nozzle_identifier(identifier, diameter, high_flow);
        }

        const Nozzle *installed = resolve_installed(list.nozzles, diameter, high_flow, is_hardened, identifier);
        if (installed == nullptr)
        {
            // 4. The identity gets an entry of its own, unless no record can hold its diameter or the
            // list is full
            if (diameter_in_range(diameter) && list.nozzles.size() < kMaxNozzles)
            {
                Nozzle added;
                added.diameter = diameter;
                added.high_flow = high_flow;
                added.hardened = is_hardened;
                added.identifier = scrub_nozzle_identifier(identifier);
                identifier = added.identifier;
                hardened[i] = is_hardened ? 1 : 0;
                list.nozzles.push_back(std::move(added));
                list.legacy_names.emplace_back();
                grew = true;
                if (!seeding)
                    ++result.added;
                continue;
            }
            if (!diameter_in_range(diameter))
                ++result.out_of_range;
            else
                ++result.full;
            // Without an entry the identifier is dropped, and the extruder takes the entry its facts
            // give, if any, as the next pass would
            identifier.clear();
            installed = resolve_installed(list.nozzles, diameter, high_flow, is_hardened, identifier);
        }
        // Spelled as the list spells it, with the entry's hardened flag
        if (installed != nullptr)
        {
            is_hardened = installed->hardened;
            identifier = installed->identifier;
        }
        hardened[i] = is_hardened ? 1 : 0;
    }

    // A list read from the earlier form is written back in the current one
    if (grew || list.migrated > 0)
        config.option<ConfigOptionStrings>("nozzles", true)->values = serialize_nozzles(list.nozzles);
    if (ConfigOptionStrings *installed = config.option<ConfigOptionStrings>("nozzle", true);
        installed->values != identifiers)
        installed->values = std::move(identifiers);
    if (ConfigOptionBools *flags = config.option<ConfigOptionBools>("nozzle_hardened", true); flags->values != hardened)
        flags->values = std::move(hardened);
    if (out_list != nullptr)
        *out_list = std::move(list.nozzles);
    return result;
}

} // namespace Luminary
