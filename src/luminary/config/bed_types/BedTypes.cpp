///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "BedTypes.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>

#include <boost/property_tree/ptree.hpp>
#include <fast_float.h>

#include "LocalesUtils.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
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

// Fixed notation with up to three decimals, the trailing zeros trimmed, so a written record always
// parses back. A non-finite value is written as 0.
std::string format_z_offset(double z_offset)
{
    if (!std::isfinite(z_offset))
        z_offset = 0.;
    std::string text;
    // The shared formatter writes into 20 characters on Windows, enough for every value below 1e15
    // with its sign and three decimals; a larger value goes through a classic-locale stream instead
    if (std::abs(z_offset) < 1e15)
        text = float_to_string_decimal_point(z_offset, 3);
    else
    {
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << std::fixed << std::setprecision(3) << z_offset;
        text = stream.str();
    }
    if (text.find('.') != std::string::npos)
    {
        while (!text.empty() && text.back() == '0')
            text.pop_back();
        if (!text.empty() && text.back() == '.')
            text.pop_back();
    }
    if (text.empty() || text == "-0")
        text = "0";
    return text;
}

char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

std::string ascii_lowered(std::string text)
{
    for (char &c : text)
        c = ascii_lower(c);
    return text;
}

// Bytes above ASCII compare as they are, so a UTF-8 name matches only its own spelling
bool equal_ignoring_ascii_case(const std::string &a, const std::string &b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return false;
    return true;
}

BedType default_bed_type()
{
    BedType type;
    type.name = kDefaultBedTypeName;
    return type;
}

} // namespace

std::string scrub_bed_type_name(const std::string &name)
{
    std::string spaced = name;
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
    // Cut in UTF-8 code points, so a multi-byte character is never split
    std::string out;
    out.reserve(last - first + 1);
    size_t code_points = 0;
    for (size_t i = first; i <= last; ++i)
    {
        const unsigned char byte = static_cast<unsigned char>(spaced[i]);
        const bool lead = (byte & 0xC0) != 0x80;
        if (lead && code_points == kMaxBedTypeNameLength)
            break;
        if (lead)
            ++code_points;
        out += spaced[i];
    }
    // The cut can end on a space
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

bool bed_type_names_equal(std::string_view a, std::string_view b)
{
    return equal_ignoring_ascii_case(scrub_bed_type_name(std::string(a)), scrub_bed_type_name(std::string(b)));
}

bool parse_bed_type(const std::string &record, BedType &out)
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
    const boost::property_tree::ptree *z_offset = nullptr;
    size_t index = 0;
    for (const auto &[key, child] : tree)
    {
        const JsonKind kind = kinds[index++];
        if (key.empty())
            return false;
        // A known member given twice or with the wrong type rejects the record; other members are
        // ignored, so a record written with more fields still reads
        if (key == "name")
        {
            if (name != nullptr || kind != JsonKind::String)
                return false;
            name = &child;
        }
        else if (key == "z_offset")
        {
            if (z_offset != nullptr || kind != JsonKind::Number)
                return false;
            z_offset = &child;
        }
    }

    BedType type;
    if (name == nullptr)
        return false;
    type.name = scrub_bed_type_name(name->data());
    if (type.name.empty())
        return false;
    if (z_offset != nullptr)
    {
        double value = 0.;
        if (!parse_finite_number(z_offset->data(), value))
            return false;
        type.z_offset = value;
    }
    out = std::move(type);
    return true;
}

std::string serialize_bed_type(const BedType &type)
{
    std::string out = "{\"name\":";
    append_json_string(out, type.name);
    out += ",\"z_offset\":";
    out += format_z_offset(type.z_offset);
    out += '}';
    return out;
}

BedTypeList parse_bed_types(const std::vector<std::string> &records)
{
    BedTypeList list;
    // Names as keys: scrubbed at parse, so the lowered name is the comparison key
    std::set<std::string> names;
    for (const std::string &record : records)
    {
        BedType type;
        if (list.types.size() == kMaxBedTypes || !parse_bed_type(record, type) ||
            !names.insert(ascii_lowered(type.name)).second)
        {
            ++list.rejected;
            continue;
        }
        list.types.push_back(std::move(type));
    }
    // Never empty: no records, or none that read, is the one-entry list of the default name
    if (list.types.empty())
        list.types.push_back(default_bed_type());
    return list;
}

std::vector<std::string> serialize_bed_types(const std::vector<BedType> &types)
{
    std::vector<std::string> records;
    records.reserve(types.size());
    for (const BedType &type : types)
        records.push_back(serialize_bed_type(type));
    return records;
}

const BedType *find_bed_type(const std::vector<BedType> &types, std::string_view name)
{
    const std::string key = scrub_bed_type_name(std::string(name));
    for (const BedType &type : types)
        if (equal_ignoring_ascii_case(key, scrub_bed_type_name(type.name)))
            return &type;
    return nullptr;
}

const BedType &resolve_bed_type(const std::vector<BedType> &types, std::string_view installed, bool *fell_back)
{
    if (fell_back != nullptr)
        *fell_back = false;
    assert(!types.empty());
    if (types.empty())
    {
        static const BedType fallback = default_bed_type();
        return fallback;
    }
    // An empty name is the default by definition, not a missing one
    if (scrub_bed_type_name(std::string(installed)).empty())
        return types.front();
    if (const BedType *found = find_bed_type(types, installed); found != nullptr)
        return *found;
    if (fell_back != nullptr)
        *fell_back = true;
    return types.front();
}

BedType resolve_bed_type_into(DynamicPrintConfig &config, bool count_issues)
{
    const ConfigOptionStrings *records = config.option<ConfigOptionStrings>("bed_types");
    const ConfigOptionString *installed_name = config.option<ConfigOptionString>("bed_type");
    const BedTypeList list = parse_bed_types(records != nullptr ? records->values : std::vector<std::string>());
    bool fell_back = false;
    const BedType installed = resolve_bed_type(list.types,
                                               installed_name != nullptr ? std::string_view(installed_name->value)
                                                                         : std::string_view(),
                                               &fell_back);
    if (count_issues)
    {
        if (fell_back)
            DBG_COUNT_LOAD("BED_TYPE_MISSING");
        for (size_t i = 0; i < list.rejected; ++i)
            DBG_COUNT_LOAD("BED_TYPES_RECORD_REJECTED");
    }
    // Beside a list z_offset is only the copy a file holds for versions without lists. This is the last step before the
    // engine adds it to the plate's offset, so one still here is set to 0 and counted, whatever count_issues says.
    if (zero_z_offset_beside_list(config, installed.name).zeroed)
        DBG_COUNT_LOAD("Z_OFFSET_BESIDE_LIST_DROPPED");
    // Overwritten at every resolution: the name as the list spells it (the default when the installed
    // one is missing), and the offset, so a value carried in from a file never reaches the engine
    config.set_key_value("bed_type", new ConfigOptionString(installed.name));
    config.set_key_value("bed_type_z_offset", new ConfigOptionFloat(installed.z_offset));
    return installed;
}

namespace
{

// The config's own build plate list, when at least one of its records reads
std::optional<BedTypeList> read_own_list(const ConfigBase &config)
{
    const ConfigOptionStrings *records = config.option<ConfigOptionStrings>("bed_types");
    if (records == nullptr || records->values.empty())
        return std::nullopt;
    BedTypeList list = parse_bed_types(records->values);
    // Every record is either kept or counted in rejected
    if (list.rejected >= records->values.size())
        return std::nullopt;
    return list;
}

std::string_view installed_name_of(const ConfigBase &config)
{
    const ConfigOptionString *installed = config.option<ConfigOptionString>("bed_type");
    return installed != nullptr ? std::string_view(installed->value) : std::string_view();
}

} // namespace

bool has_bed_type_list(const DynamicPrintConfig &config)
{
    return read_own_list(config).has_value();
}

std::optional<double> z_offset_copy(const DynamicPrintConfig &config)
{
    const std::optional<BedTypeList> list = read_own_list(config);
    if (!list)
        return std::nullopt;
    return resolve_bed_type(list->types, installed_name_of(config), nullptr).z_offset;
}

ZOffsetBesideList zero_z_offset_beside_list(DynamicPrintConfig &config, std::string_view installed)
{
    ZOffsetBesideList result;
    const std::optional<BedTypeList> list = read_own_list(config);
    if (!list)
        return result;
    result.has_list = true;
    ConfigOptionFloat *z_offset = config.option<ConfigOptionFloat>("z_offset");
    if (z_offset == nullptr)
        return result;
    bool fell_back = false;
    const BedType &plate = resolve_bed_type(list->types, installed, &fell_back);
    result.installed_missing = fell_back;
    // A value that is not a number is never the copy
    result.not_the_copy = !(std::abs(z_offset->value - plate.z_offset) <= kZOffsetCopyTolerance);
    if (z_offset->value != 0.)
    {
        z_offset->value = 0.;
        result.zeroed = true;
    }
    return result;
}

bool apply_z_offset_layer(DynamicPrintConfig &assembled, const ConfigBase &layer)
{
    const ConfigOptionFloat *given = layer.option<ConfigOptionFloat>("z_offset");
    if (given == nullptr || layer.option("bed_types") != nullptr)
        return false;
    const std::optional<BedTypeList> list = read_own_list(assembled);
    if (!list)
        return false;
    const std::string plate = resolve_bed_type(list->types, installed_name_of(assembled), nullptr).name;
    // The record the list reads for that plate is the first one that parses under its name. Every other record,
    // one that does not read included, is kept as it is.
    for (std::string &record : assembled.option<ConfigOptionStrings>("bed_types")->values)
    {
        BedType type;
        if (parse_bed_type(record, type) && bed_type_names_equal(type.name, plate))
        {
            type.z_offset = given->value;
            record = serialize_bed_type(type);
            break;
        }
    }
    assembled.option<ConfigOptionFloat>("z_offset", true)->value = 0.;
    return true;
}

std::string total_z_offset_text(const PrintConfig &config)
{
    // The sum the engine adds to every Z height, written as every number of a settings file is
    return ConfigOptionFloat(config.z_offset.value + config.bed_type_z_offset.value).serialize();
}

} // namespace Luminary
