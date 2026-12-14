///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationExpr.hpp"
#include "CalibrationJson.hpp"
#include "CalibrationOutline.hpp"
#include "CalibrationSchedule.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

namespace Code = CalibrationCode;

// The JSON read and the displayed strings, shared with the reader of the file
using CalibrationJson::CAP_LABEL;
using CalibrationJson::CAP_SUMMARY;
using CalibrationJson::CAP_TEXT;
using CalibrationJson::clean;
using CalibrationJson::control_at;
using CalibrationJson::item;
using CalibrationJson::Json;
using CalibrationJson::JsonRead;
using CalibrationJson::member;
using CalibrationJson::read_json;
using CalibrationJson::utf8_length;

// The reader's limits
constexpr double MAX_NUMBER = 1e9;
constexpr size_t MAX_PARAMS = 24;
constexpr size_t MAX_TEXTS = 20;
constexpr size_t MAX_SELFTEST_NAME = 120;
constexpr int MAX_OBJECT_NUMBER = 99; // the most objects one test may have in its submenu

// The compiled lists whose names a recipe writes
constexpr std::string_view CATEGORIES[] = {"filament", "print", "printer"};
constexpr std::string_view GENERATED_BODIES[] = {"tower", "chips", "paths"};
constexpr std::string_view AXES[] = {"height", "copy", "cell"};
constexpr std::string_view STATES[] = {"wall_speed", "retraction_length", "retraction_speed"};
// A flow test varies the flow of the object's walls and nothing else
constexpr std::string_view FLOWS[] = {"wall"};
constexpr std::string_view PATTERNS[] = {"pa_lines", "pa_pattern"};
constexpr std::string_view FLAVORS[] = {"klipper", "reprapfirmware", "rapid", "marlin2", "marlin"};
constexpr std::string_view BUILDS[] = {"junction_deviation", "classic_jerk"};
constexpr std::string_view LIMITS[] = {"jerk_xy", "junction_deviation", "feed_rate_xy", "acceleration"};
constexpr std::string_view READ_KINDS[] = {"pick", "height", "band"};
// rotation is the field the engine makes for every test, so no recipe may declare a parameter of that name; flow_base
// is a name every expression reads, and a parameter's id would win over it
constexpr std::string_view RESERVED_IDS[] = {"tool",       "value",    "body_height", "flow_limit",
                                             "flow_floor", "rotation", "flow_base"};
constexpr std::string_view MACHINE_LIMIT_AT_LEAST = "machine_limit_at_least";

// One field of a drawn body's pattern: a JSON number, a whole number where `whole` is set, within its bounds, both
// ends included
struct PatternField
{
    std::string_view name;
    bool whole;
    double lowest;
    double highest;
};

// The fields of each pattern, in the order the reader checks them; the tables are in the order of PATTERNS. Both start
// with layers, so a body with more than one fault is refused for its layers.
constexpr PatternField PA_LINES_FIELDS[] = {{"layers", true, double(DRAWN_MIN_LAYERS), 20.},
                                            {"line_spacing_mm", false, 1., 20.},
                                            {"slow_length_mm", false, 5., 100.},
                                            {"fast_length_mm", false, 5., 200.}};
constexpr PatternField PA_PATTERN_FIELDS[] = {{"layers", true, double(DRAWN_MIN_LAYERS), 20.},
                                              {"walls", true, 1., 10.},
                                              {"side_length_mm", false, 5., 100.},
                                              {"corner_angle_deg", false, 30., 150.},
                                              {"group_gap_mm", false, 0., 20.}};
constexpr std::span<const PatternField> PATTERN_FIELDS[] = {PA_LINES_FIELDS, PA_PATTERN_FIELDS};
static_assert(std::size(PATTERN_FIELDS) == std::size(PATTERNS), "one table of fields per pattern");

// True for a key the engine sets on a drawn body's objects, which its recipe may not override
bool pinned_by_drawn_body(std::string_view key)
{
    const std::vector<CalibrationDrawnKey> &keys = calibration_drawn_keys();
    return std::any_of(keys.begin(), keys.end(),
                       [key](const CalibrationDrawnKey &pinned) { return key == pinned.key; });
}

// The fields of a pattern listed in PATTERNS; empty for a name that is not on the list
std::span<const PatternField> pattern_fields_of(std::string_view pattern)
{
    for (size_t k = 0; k < std::size(PATTERNS); ++k)
        if (PATTERNS[k] == pattern)
            return PATTERN_FIELDS[k];
    return {};
}

// The action's entry in the command table's list of actions; null for a name that is not on it
const CalibrationActionDef *action_entry(std::string_view name)
{
    for (const CalibrationActionDef &entry : calibration_actions())
        if (entry.name == name)
            return &entry;
    return nullptr;
}

// A result setting the read-out may refer to, and the switch that must be on for it to act
struct ResultRow
{
    std::string_view key;
    std::string_view switch_key;
};

constexpr ResultRow RESULT_SETTINGS[] = {
    {"bridge_flow_ratio", ""},
    {"perimeter_speed", ""},
    {"filament_max_volumetric_flow", ""},
    {"temperature", ""},
    {"filament_pressure_advance", "filament_enable_pressure_advance"},
    {"extrusion_multiplier", ""},
    // A retraction test's result goes in the filament's override on every printer
    {"filament_retract_length", ""},
    {"filament_retract_speed", ""},
    {"top_surface_flow_reduction", ""},
};

const ResultRow *result_row(std::string_view key)
{
    for (const ResultRow &row : RESULT_SETTINGS)
        if (row.key == key)
            return &row;
    return nullptr;
}

template<size_t N>
bool one_of(std::string_view value, const std::string_view (&names)[N])
{
    return std::find(std::begin(names), std::end(names), value) != std::end(names);
}

bool lower_or_digit(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

// [a-z0-9][a-z0-9._-]{0,63}
bool is_recipe_id(const std::string &text)
{
    if (text.empty() || text.size() > 64 || !lower_or_digit(text[0]))
        return false;
    return std::all_of(text.begin(), text.end(),
                       [](char c) { return lower_or_digit(c) || c == '.' || c == '_' || c == '-'; });
}

// [a-z][a-z0-9_]{0,31}
bool is_name(const std::string &text)
{
    if (text.empty() || text.size() > 32 || text[0] < 'a' || text[0] > 'z')
        return false;
    return std::all_of(text.begin(), text.end(), [](char c) { return lower_or_digit(c) || c == '_'; });
}

// Three whole numbers joined by points, each of at most nine digits
bool three_numbers(const std::string &text, std::array<long long, 3> &numbers)
{
    size_t part = 0;
    size_t digits = 0;
    numbers = {0, 0, 0};
    for (const char c : text)
    {
        if (c == '.')
        {
            if (digits == 0 || ++part > 2)
                return false;
            digits = 0;
        }
        else if (c >= '0' && c <= '9')
        {
            if (++digits > 9)
                return false;
            numbers[part] = numbers[part] * 10 + (c - '0');
        }
        else
            return false;
    }
    return part == 2 && digits > 0;
}

// A point, one digit from 0 to 6 and f
bool is_format(const std::string &text)
{
    return text.size() == 3 && text[0] == '.' && text[1] >= '0' && text[1] <= '6' && text[2] == 'f';
}

// A literal percentage: digits, an optional fraction and a percent sign, read without the process's locale
std::optional<double> percentage(const std::string &text)
{
    if (text.size() < 2 || text.back() != '%')
        return std::nullopt;
    const size_t end = text.size() - 1;
    size_t i = 0;
    double whole = 0.;
    while (i < end && text[i] >= '0' && text[i] <= '9')
        whole = whole * 10. + (text[i++] - '0');
    if (i == 0 || i > 12)
        return std::nullopt;
    double fraction = 0.;
    double scale = 1.;
    if (i < end && text[i] == '.')
    {
        const size_t first = ++i;
        while (i < end && text[i] >= '0' && text[i] <= '9' && i - first < 9)
        {
            fraction = fraction * 10. + (text[i++] - '0');
            scale *= 10.;
        }
        if (i == first)
            return std::nullopt;
    }
    if (i != end)
        return std::nullopt;
    return whole + fraction / scale;
}

// A self-test's name: the console prints it between double quotes
bool is_selftest_name(const std::string &text)
{
    size_t characters = 0;
    for (size_t i = 0; i < text.size();)
    {
        const size_t length = std::min(text.size() - i, utf8_length(static_cast<unsigned char>(text[i])));
        if (text[i] == '"' || control_at(text, i, length) || ++characters > MAX_SELFTEST_NAME)
            return false;
        i += length;
    }
    return true;
}

bool is_integer(const Json &value)
{
    if (value.is_number_integer())
        return true;
    if (!value.is_number_float())
        return false;
    const double number = value.get<double>();
    return std::isfinite(number) && std::floor(number) == number;
}

bool numeric_option(ConfigOptionType type)
{
    return type == coFloat || type == coInt || type == coPercent;
}

bool numeric_list_option(ConfigOptionType type)
{
    return type == coFloats || type == coInts || type == coPercents;
}

const Json *find(const Json &object, std::string_view name)
{
    if (!object.is_object())
        return nullptr;
    const auto it = object.find(std::string(name));
    return it == object.end() ? nullptr : &*it;
}

// A member's text, or an empty string when the member is absent or is not a string
std::string string_member(const Json *object, std::string_view name)
{
    const Json *value = object == nullptr ? nullptr : find(*object, name);
    return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

const std::string &text_of(const Json &value)
{
    return value.get_ref<const std::string &>();
}

// A refused value as its cause carries it: true or false for a switch, a number as the JSON library writes it back (an
// integer as its digits, any other number as a text that reads back as the same number), a text as its token; an
// underscore for any other kind
std::string written_token(const Json &value)
{
    if (value.is_boolean())
        return value.get<bool>() ? "true" : "false";
    if (value.is_number())
        return calibration_token(value.dump());
    if (value.is_string())
        return calibration_token(text_of(value));
    return "_";
}

// Never a double: a Json made from one is written back with a point the file did not write
std::string written_token(double) = delete;

// ---- the recipes in force of a sweep by flavour ------------------------------------------------------------------

// Adds every name an expression reads; a literal reads none
void add_names_read(const CalibrationNumber &number, std::set<std::string> &names)
{
    if (!number.is_expression())
        return;
    for (const CalibrationExprName &name : parse_calibration_expr(number.text).names)
        names.insert(name.name);
}

void add_names_read(const std::optional<CalibrationNumber> &number, std::set<std::string> &names)
{
    if (number)
        add_names_read(*number, names);
}

// The names a recipe reads, its parameters among them: in the sweep's values, the swept action's arguments,
// display.expr, read.expr, an override, a held action, the sweep's base, first layer and band height, and a
// requirement. The bounds and the default of a parameter it reads are read too.
std::set<std::string> names_read(const CalibrationRecipe &recipe)
{
    std::set<std::string> names;
    const CalibrationSweepSpec &sweep = recipe.sweep;
    if (sweep.values && sweep.values->is_list)
        for (const CalibrationNumber &value : sweep.values->list)
            add_names_read(value, names);
    else if (sweep.values)
        for (const CalibrationNumber *value : {&sweep.values->start, &sweep.values->step, &sweep.values->count})
            add_names_read(*value, names);
    for (const CalibrationArg &arg : sweep.vary.args)
        if (!arg.ref.empty())
            names.insert(arg.ref);
    if (sweep.display)
        add_names_read(sweep.display->expr, names);
    add_names_read(recipe.read.expr, names);
    for (const CalibrationOverride &entry : recipe.overrides)
        if (entry.kind == CalibrationOverrideKind::Expression)
            add_names_read(entry.expr, names);
    for (const CalibrationHoldAction &hold : recipe.hold_actions)
        for (const CalibrationArg &arg : hold.args)
            if (!arg.ref.empty())
                names.insert(arg.ref);
    add_names_read(sweep.base, names);
    add_names_read(sweep.first_layer, names);
    add_names_read(sweep.band_height, names);
    for (const CalibrationRequirement &requirement : recipe.requirements)
        add_names_read(requirement.value, names);
    // A parameter's expressions read only the parameters declared before it, so one pass from the last parameter to
    // the first takes in what every bound and default of a parameter read reads
    for (auto param = recipe.params.rbegin(); param != recipe.params.rend(); ++param)
        if (names.count(param->id) != 0)
        {
            add_names_read(param->default_value, names);
            add_names_read(param->min, names);
            add_names_read(param->max, names);
        }
    return names;
}

// One recipe in force for each by_flavor entry, in the file's order: a copy of the recipe whose sweep is the entry's,
// with the entry's requirements after the recipe's and only the parameters the copy reads, marked as a copy. None for
// a plain sweep.
std::vector<CalibrationRecipeInForce> in_force_copies(const CalibrationRecipe &recipe)
{
    std::vector<CalibrationRecipeInForce> copies;
    if (recipe.sweep.vary.kind != CalibrationVaryKind::ByFlavor)
        return copies;
    const t_config_enum_values &flavor_values = ConfigOptionEnum<GCodeFlavor>::get_enum_values();
    for (const CalibrationFlavorEntry &entry : recipe.sweep.by_flavor)
    {
        auto copy = std::make_shared<CalibrationRecipe>(recipe);
        copy->in_force.clear();
        copy->in_force_copy = true;
        CalibrationSweepSpec &sweep = copy->sweep;
        sweep.vary = entry.vary;
        sweep.by_flavor.clear();
        // The entry's values and display where it has them, the sweep's own where it does not
        if (entry.values)
            sweep.values = entry.values;
        if (entry.display)
            sweep.display = entry.display;
        copy->requirements.insert(copy->requirements.end(), entry.requirements.begin(), entry.requirements.end());
        const std::set<std::string> read = names_read(*copy);
        std::erase_if(copy->params, [&read](const CalibrationParam &param) { return read.count(param.id) == 0; });

        CalibrationRecipeInForce made;
        // The reader holds every flavour to a name of the setting's own
        for (const std::string &flavor : entry.flavors)
            if (const auto value = flavor_values.find(flavor); value != flavor_values.end())
                made.flavors.push_back(GCodeFlavor(value->second));
        made.build = entry.build;
        made.recipe = std::move(copy);
        copies.push_back(std::move(made));
    }
    return copies;
}

enum class Kind
{
    String,
    Number,
    Integer,
    Bool,
    Object,
    Array,
    NumberOrString,
    Scalar
};

bool is_kind(const Json &value, Kind kind)
{
    switch (kind)
    {
    case Kind::String:
        return value.is_string();
    case Kind::Number:
        return value.is_number();
    case Kind::Integer:
        return is_integer(value);
    case Kind::Bool:
        return value.is_boolean();
    case Kind::Object:
        return value.is_object();
    case Kind::Array:
        return value.is_array();
    case Kind::NumberOrString:
        return value.is_number() || value.is_string();
    case Kind::Scalar:
        return value.is_boolean() || value.is_number() || value.is_string();
    }
    return false;
}

// A member an object may have, the JSON kind of its value, and whether the object must have it
struct Member
{
    std::string_view name;
    Kind kind;
    bool required;
};

// Reads one recipe in the order of the reader's tests: the schema, then the test's id, its object's number and its
// version against the table of supported files, then every member's place and JSON kind, then the values. A fault in
// the values is reported by its group, in the order names, ids, expressions, extruder keys, object keys and print
// keys, so that a file with faults in two groups is refused with the fault of the earlier group.
class RecipeReader
{
public:
    RecipeReader(const Json &root, const CalibrationSupported &supported) : m_root(root), m_supported(supported) {}

    CalibrationRecipeResult read()
    {
        CalibrationRecipeResult result;
        if (versions() && shapes() && values())
            result.recipe = m_recipe;
        else
            result.refused = m_fault;
        return result;
    }

private:
    // The groups of a fault of the values that come after the names
    enum Group
    {
        IDS,
        EXPRESSION_MALFORMED,
        EXPRESSION_UNKNOWN_NAME,
        EXTRUDER_KEY,
        OBJECT_KEY,
        PRINT_KEY,
        GROUPS
    };

    // What an expression may read: the first `visible` parameters, and `value` where it is true
    struct Scope
    {
        size_t visible = 0;
        bool value = false;
    };

    struct DeclaredParam
    {
        std::string id;
        bool choice = false;
    };

    const Json &m_root;
    const CalibrationSupported &m_supported; // the tests and the versions of each that the reader opens
    std::shared_ptr<CalibrationRecipe> m_recipe = std::make_shared<CalibrationRecipe>();
    std::optional<CalibrationCause> m_fault;
    std::array<std::optional<CalibrationCause>, GROUPS> m_deferred;
    std::vector<DeclaredParam> m_declared; // every parameter as the recipe declares it, in order

    bool fail(const char *code, std::vector<std::string> args)
    {
        m_fault = CalibrationCause{code, std::move(args)};
        return false;
    }

    bool malformed(const char *what, const std::string &field) { return fail(Code::recipe_malformed, {what, field}); }

    bool refuse_name(const std::string &field, const std::string &value)
    {
        return fail(Code::unknown_name, {field, value});
    }

    // Keeps the first fault of a later group and reads on
    bool defer(Group group, const char *code, std::vector<std::string> args)
    {
        if (!m_deferred[group])
            m_deferred[group] = CalibrationCause{code, std::move(args)};
        return true;
    }

    Scope every_param(bool value = false) const { return Scope{m_declared.size(), value}; }

    // ---- the schema, the test and its version ------------------------------------------------------------------

    bool versions()
    {
        if (!m_root.is_object())
            return malformed("type", "-");
        const Json *schema = find(m_root, "schema");
        if (schema == nullptr)
            return malformed("missing", "schema");
        if (!is_integer(*schema))
            return malformed("type", "schema");
        const double schema_number = schema->get<double>();
        if (schema_number != 1.)
            return fail(Code::schema_not_supported, {written_token(*schema)});
        m_recipe->schema = 1;

        // A test that has no row with a version in the table is refused. An id that is missing or malformed is left
        // to the tests after this one, which refuse it.
        const Json *id = find(m_root, "id");
        if (id == nullptr || !id->is_string() || !is_recipe_id(text_of(*id)))
            return true;
        const std::string &id_text = text_of(*id);
        const auto listed = [&id_text](const CalibrationSupportedTest &test)
        {
            return test.id == id_text && !test.versions.empty();
        };
        if (std::none_of(m_supported.begin(), m_supported.end(), listed))
            return fail(Code::test_not_included, {calibration_token(id_text)});

        // The file's row is the test's row of its object's number, 1 where the file has none. A number no row of the
        // test has is refused as a test this release does not include, named by the offering's id as
        // calibration_offering_id writes it. An object that is not a whole number from 1 to MAX_OBJECT_NUMBER is left
        // to the tests after this one.
        int number = 1;
        if (const Json *object = find(m_root, "object"))
        {
            if (!is_integer(*object) || object->get<double>() < 1. || object->get<double>() > MAX_OBJECT_NUMBER)
                return true;
            number = static_cast<int>(object->get<double>());
        }
        const auto row = std::find_if(m_supported.begin(), m_supported.end(),
                                      [&listed, number](const CalibrationSupportedTest &test)
                                      { return listed(test) && test.object == number; });
        if (row == m_supported.end())
            return fail(Code::test_not_included, {calibration_token(id_text + ".obj" + std::to_string(number))});

        // A version the object's row does not list is refused. The versions are compared as text, so that the G-code
        // and a run's record always have the table's spelling. A version that is missing or not three numbers is left
        // to the tests after this one.
        const Json *version = find(m_root, "version");
        if (version == nullptr || !version->is_string())
            return true;
        const std::string &version_text = text_of(*version);
        std::array<long long, 3> numbers{};
        if (!three_numbers(version_text, numbers))
            return true;
        if (std::find(row->versions.begin(), row->versions.end(), version_text) == row->versions.end())
            return fail(Code::version_not_supported,
                        {calibration_token(version_text), calibration_token(row->versions.front())});
        return true;
    }

    // ---- where each member may appear, and its JSON kind -------------------------------------------------------

    bool members(const Json &object, const std::string &path, const std::vector<Member> &list)
    {
        for (auto it = object.begin(); it != object.end(); ++it)
            if (std::none_of(list.begin(), list.end(), [&it](const Member &m) { return m.name == it.key(); }))
                return fail(Code::unknown_field, {member(path, it.key())});
        for (const Member &m : list)
        {
            const Json *value = find(object, m.name);
            if (value == nullptr)
            {
                if (m.required)
                    return malformed("missing", member(path, m.name));
                continue;
            }
            if (!is_kind(*value, m.kind))
                return malformed("type", member(path, m.name));
        }
        return true;
    }

    template<class F>
    bool each(const Json *list, const std::string &path, Kind kind, F &&check)
    {
        if (list == nullptr)
            return true;
        for (size_t i = 0; i < list->size(); ++i)
        {
            const Json &element = (*list)[i];
            const std::string at = item(path, i);
            if (!is_kind(element, kind))
                return malformed("type", at);
            if (!check(element, at))
                return false;
        }
        return true;
    }

    bool each_of_kind(const Json *list, const std::string &path, Kind kind)
    {
        return each(list, path, kind, [](const Json &, const std::string &) { return true; });
    }

    // Each member's value of the kind given
    bool values_of_kind(const Json *object, const std::string &path, Kind kind)
    {
        if (object == nullptr)
            return true;
        for (auto it = object->begin(); it != object->end(); ++it)
            if (!is_kind(it.value(), kind))
                return malformed("type", member(path, it.key()));
        return true;
    }

    // Entries of two values of the kinds given
    bool pairs_of_kind(const Json *list, const std::string &path, Kind first, Kind second)
    {
        return each(list, path, Kind::Array,
                    [this, first, second](const Json &pair, const std::string &at)
                    {
                        if (pair.size() != 2 || !is_kind(pair[0], first) || !is_kind(pair[1], second))
                            return malformed("type", at);
                        return true;
                    });
    }

    bool shapes()
    {
        const Json *read = find(m_root, "read");
        const std::string read_kind = string_member(read, "kind");
        const bool pick = read_kind == "pick";
        std::vector<Member> list = {{"schema", Kind::Integer, true},      {"id", Kind::String, true},
                                    {"version", Kind::String, true},      {"object", Kind::Integer, false},
                                    {"title", Kind::String, true},        {"summary", Kind::String, true},
                                    {"category", Kind::String, true},     {"author", Kind::String, true},
                                    {"license", Kind::String, true},      {"model_credit", Kind::Object, false},
                                    {"params", Kind::Array, false},       {"variants", Kind::Array, false},
                                    {"body", Kind::Object, true},         {"sweeps", Kind::Array, true},
                                    {"overrides", Kind::Object, false},   {"print_overrides", Kind::Object, false},
                                    {"hold_actions", Kind::Array, false}, {"requires", Kind::Array, false},
                                    {"read", Kind::Object, true},         {"instructions", Kind::Array, false},
                                    {"image", Kind::String, false},       {"selftest", Kind::Array, false}};
        // Numbers on the print go with a test read by its numbers; a kind this build does not know is refused by
        // its name
        if (pick || !one_of(read_kind, READ_KINDS))
            list.push_back({"labels", Kind::Object, pick});
        // Ridges and a size worked out from the walls' speed are a tower's or a model's, whose bodies the resolver tells
        // apart; a body kind this build does not know is refused by its name
        const std::string body_kind = string_member(find(m_root, "body"), "kind");
        if (body_kind == "tower" || body_kind == "model" || !one_of(body_kind, GENERATED_BODIES))
            list.insert(list.end(), {{"marks", Kind::Object, false}, {"sized", Kind::Object, false}});
        if (!members(m_root, "", list))
            return false;

        if (const Json *credit = find(m_root, "model_credit"))
            if (!members(*credit, "model_credit",
                         {{"title", Kind::String, true},
                          {"author", Kind::String, true},
                          {"source", Kind::String, true},
                          {"license", Kind::String, true},
                          {"changes", Kind::String, false},
                          {"source_part", Kind::String, false}}))
                return false;
        if (!each(find(m_root, "params"), "params", Kind::Object,
                  [this](const Json &param, const std::string &at) { return param_shape(param, at); }))
            return false;
        if (!each(find(m_root, "variants"), "variants", Kind::Object,
                  [this](const Json &variant, const std::string &at)
                  {
                      return members(variant, at,
                                     {{"id", Kind::String, true},
                                      {"label", Kind::String, true},
                                      {"set", Kind::Object, true}}) &&
                             values_of_kind(find(variant, "set"), member(at, "set"), Kind::Number);
                  }))
            return false;
        if (!body_shape(*find(m_root, "body")) || !sweep_shape())
            return false;
        if (!values_of_kind(find(m_root, "overrides"), "overrides", Kind::Scalar) ||
            !values_of_kind(find(m_root, "print_overrides"), "print_overrides", Kind::Scalar))
            return false;
        if (!each(find(m_root, "hold_actions"), "hold_actions", Kind::Object,
                  [this](const Json &hold, const std::string &at)
                  {
                      return members(hold, at, {{"action", Kind::String, true}, {"args", Kind::Object, true}}) &&
                             args_shape(hold, at);
                  }))
            return false;
        if (!requires_shape(find(m_root, "requires"), "requires"))
            return false;
        if (const Json *labels = find(m_root, "labels"))
            if (!labels_shape(*labels))
                return false;
        // The ridge's numbers are the engine's, so the member has no member of its own
        if (const Json *marks = find(m_root, "marks"))
            if (!members(*marks, "marks", {}))
                return false;
        // The engine works the size out from the walls' speed, so the member has no member of its own
        if (const Json *sized = find(m_root, "sized"))
            if (!members(*sized, "sized", {}))
                return false;
        if (!read_shape(*read))
            return false;
        const Json *instructions = find(m_root, "instructions");
        if (!each_of_kind(instructions, "instructions", Kind::String))
            return false;
        if (instructions != nullptr && instructions->size() > MAX_TEXTS)
            return malformed("structure", "instructions");
        return each(find(m_root, "selftest"), "selftest", Kind::Object,
                    [this](const Json &test, const std::string &at) { return selftest_shape(test, at); });
    }

    bool param_shape(const Json &param, const std::string &path)
    {
        const Json *hidden = find(param, "hidden");
        std::vector<Member> list = {{"id", Kind::String, true}, {"hidden", Kind::Bool, false}};
        if (hidden != nullptr && hidden->is_boolean() && hidden->get<bool>())
        {
            // A named constant: no field, so no type, label, unit, step or bind
            list.insert(list.end(), {{"default", Kind::NumberOrString, true},
                                     {"min", Kind::NumberOrString, false},
                                     {"max", Kind::NumberOrString, false}});
            return members(param, path, list);
        }
        const std::string type = string_member(&param, "type");
        // A bound parameter may leave out its label and then uses the setting's label
        list.insert(list.end(),
                    {{"type", Kind::String, true}, {"label", Kind::String, find(param, "bind") == nullptr}});
        if (type == "choice")
        {
            list.insert(list.end(), {{"default", Kind::String, true}, {"options", Kind::Array, true}});
            if (!members(param, path, list))
                return false;
            return each(find(param, "options"), member(path, "options"), Kind::Object,
                        [this](const Json &option, const std::string &at)
                        { return members(option, at, {{"id", Kind::String, true}, {"label", Kind::String, true}}); });
        }
        if (type == "boolean")
        {
            // A switch: a default of true or false, and no member of a number field
            list.push_back({"default", Kind::Bool, true});
            return members(param, path, list);
        }
        list.insert(list.end(), {{"bind", Kind::String, false},
                                 {"unit", Kind::String, false},
                                 {"default", Kind::NumberOrString, true},
                                 {"min", Kind::NumberOrString, false},
                                 {"max", Kind::NumberOrString, false},
                                 {"step", Kind::Number, false}});
        // A type this build does not know is refused by its name, so its options are not refused here
        if (type != "integer" && type != "number")
            list.push_back({"options", Kind::Array, false});
        return members(param, path, list);
    }

    bool size_shape(const Json &body, size_t numbers)
    {
        const Json *size = find(body, "size_mm");
        if (size == nullptr)
            return true;
        if (size->size() != numbers)
            return malformed("type", "body.size_mm");
        return each_of_kind(size, "body.size_mm", Kind::Number);
    }

    // A seam is one spot written as two numbers, or a list of one or more spots, each two numbers
    bool seam_shape(const Json &body)
    {
        const Json *seam = find(body, "seam");
        if (seam == nullptr)
            return true;
        const auto spot = [](const Json &json)
        {
            return json.is_array() && json.size() == 2 && json[0].is_number() && json[1].is_number();
        };
        if (spot(*seam))
            return true;
        if (seam->empty() || !std::all_of(seam->begin(), seam->end(), spot))
            return malformed("type", "body.seam");
        return true;
    }

    bool body_shape(const Json &body)
    {
        const std::string kind = string_member(&body, "kind");
        std::vector<Member> list = {{"kind", Kind::String, true}};
        if (kind == "model")
        {
            list.insert(list.end(), {{"object", Kind::String, false},
                                     {"base", Kind::String, false},
                                     {"per_band", Kind::String, false},
                                     {"leans", Kind::Bool, false}});
            // A seam's spot needs a box the file gives, which one fixed mesh has and a stack does not
            if (find(body, "per_band") == nullptr)
                list.push_back({"seam", Kind::Array, false});
            if (!members(body, "body", list))
                return false;
            const bool fixed = find(body, "object") != nullptr;
            const bool stacked = find(body, "per_band") != nullptr;
            // One fixed mesh or a mesh stacked per band, either with an optional base under it
            if (!fixed && !stacked)
                return malformed("missing", "body.object");
            if (fixed && stacked)
                return malformed("structure", "body");
            return seam_shape(body);
        }
        if (kind == "tower")
        {
            const std::string shape = string_member(&body, "shape");
            list.insert(list.end(), {{"shape", Kind::String, true}, {"seam", Kind::Array, false}});
            if (shape == "box")
                list.push_back({"size_mm", Kind::Array, true});
            else if (shape == "column")
                list.insert(list.end(), {{"diameter_mm", Kind::Number, true}, {"sides", Kind::Integer, true}});
            else
                list.insert(list.end(), {{"size_mm", Kind::Array, false},
                                         {"diameter_mm", Kind::Number, false},
                                         {"sides", Kind::Integer, false}});
            return members(body, "body", list) && (shape != "box" || size_shape(body, 2)) && seam_shape(body);
        }
        if (kind == "chips")
        {
            list.insert(list.end(), {{"size_mm", Kind::Array, true}, {"gap_mm", Kind::Number, true}});
            return members(body, "body", list) && size_shape(body, 3);
        }
        if (kind == "paths")
        {
            // A pattern this build does not know is refused by its name, and the body's other fields are not checked
            const std::span<const PatternField> fields = pattern_fields_of(string_member(&body, "pattern"));
            if (fields.empty())
            {
                const Json *pattern = find(body, "pattern");
                if (pattern == nullptr)
                    return malformed("missing", "body.pattern");
                if (!pattern->is_string())
                    return malformed("type", "body.pattern");
                return true;
            }
            // Besides pattern, the body may have only the pattern's own fields, each a JSON number
            list.push_back({"pattern", Kind::String, true});
            for (const PatternField &field : fields)
                list.push_back({field.name, field.whole ? Kind::Integer : Kind::Number, true});
            return members(body, "body", list);
        }
        // A kind this build does not know is refused by its name, and the body's other fields are not checked
        const Json *named = find(body, "kind");
        if (named == nullptr)
            return malformed("missing", "body.kind");
        if (!named->is_string())
            return malformed("type", "body.kind");
        return true;
    }

    const Json &sweep_json() const { return (*find(m_root, "sweeps"))[0]; }

    bool sweep_shape()
    {
        const Json &sweeps = *find(m_root, "sweeps");
        if (sweeps.size() != 1)
            return malformed("structure", "sweeps");
        const std::string path = "sweeps[0]";
        const Json &sweep = sweeps[0];
        if (!sweep.is_object())
            return malformed("type", path);
        const std::string axis = string_member(&sweep, "axis");
        const Json *vary = find(sweep, "vary");
        // Where every flavour's entry brings its own values and display, the sweep may omit them
        const bool by_flavor = vary != nullptr && find(*vary, "by_flavor") != nullptr;
        std::vector<Member> list = {{"axis", Kind::String, true},
                                    {"vary", Kind::Object, true},
                                    {"values", Kind::Object, !by_flavor},
                                    {"display", Kind::Object, !by_flavor}};
        // Every path of a sweep by cell above the first layer belongs to a cell, so that sweep has no base
        if (axis != "cell")
            list.push_back({"base", Kind::NumberOrString, false});
        if (axis != "copy" && axis != "cell")
            list.insert(list.end(), {{"band_mm", Kind::Number, axis == "height"},
                                     {"skip_mm", Kind::Number, axis == "height"},
                                     {"band_height", Kind::NumberOrString, false}});
        // The value on the object's first layer, of an action swept by height
        const bool first_layer = axis == "height" && vary != nullptr && find(*vary, "action") != nullptr;
        if (first_layer)
            list.push_back({"first_layer", Kind::NumberOrString, false});
        if (!members(sweep, path, list) || !vary_shape(*vary, member(path, "vary"), false))
            return false;
        // Not beside base, which also sets the value outside the bands, and not under bands that a skip lifts, unless a
        // base mesh under the stack fills the skip. An empty base name refers to no base mesh.
        const bool base_mesh = !string_member(find(m_root, "body"), "base").empty();
        if (first_layer && find(sweep, "first_layer") != nullptr &&
            (find(sweep, "base") != nullptr || (number_at(sweep, "skip_mm") > 0. && !base_mesh)))
            return fail(Code::unknown_field, {member(path, "first_layer")});
        if (const Json *values = find(sweep, "values"))
            if (!values_shape(*values, member(path, "values")))
                return false;
        if (const Json *display = find(sweep, "display"))
            if (!display_shape(*display, member(path, "display")))
                return false;
        return true;
    }

    // The vary of the sweep, or one by_flavor entry
    bool vary_shape(const Json &vary, const std::string &path, bool entry)
    {
        std::vector<std::string_view> forms;
        // A flow is the sweep's own vary only, never an entry of by_flavor
        for (const std::string_view form : {"action", "setting", "state", "by_flavor", "flow"})
            if ((!entry || (form != "by_flavor" && form != "flow")) && find(vary, form) != nullptr)
                forms.push_back(form);
        if (forms.size() != 1)
            return malformed("structure", path);
        const std::string_view form = forms.front();

        std::vector<Member> list;
        if (entry)
            list = {{"flavors", Kind::Array, true},
                    {"build", Kind::String, false},
                    {"values", Kind::Object, false},
                    {"display", Kind::Object, false},
                    {"requires", Kind::Array, false}};
        if (form == "action")
            list.insert(list.end(), {{"action", Kind::String, true}, {"args", Kind::Object, true}});
        else if (form == "by_flavor")
            list.push_back({"by_flavor", Kind::Array, true});
        else
            list.push_back({form, Kind::String, true});
        if (!members(vary, path, list))
            return false;
        if (form == "action" && !args_shape(vary, path))
            return false;

        if (entry)
        {
            const Json &flavors = *find(vary, "flavors");
            if (flavors.empty())
                return malformed("structure", member(path, "flavors"));
            if (!each_of_kind(&flavors, member(path, "flavors"), Kind::String))
                return false;
            // The entry in force takes its values and its display from itself, else from the sweep
            for (const std::string_view what : {"values", "display"})
                if (find(vary, what) == nullptr && find(sweep_json(), what) == nullptr)
                    return malformed("structure", path);
            if (const Json *values = find(vary, "values"))
                if (!values_shape(*values, member(path, "values")))
                    return false;
            if (const Json *display = find(vary, "display"))
                if (!display_shape(*display, member(path, "display")))
                    return false;
            return requires_shape(find(vary, "requires"), member(path, "requires"));
        }
        if (form == "by_flavor")
        {
            const Json &entries = *find(vary, "by_flavor");
            if (entries.empty())
                return malformed("structure", member(path, "by_flavor"));
            return each(&entries, member(path, "by_flavor"), Kind::Object,
                        [this](const Json &e, const std::string &at) { return vary_shape(e, at, true); });
        }
        return true;
    }

    // The arguments of an action: those of its entry in the command table, each a number or a name
    bool args_shape(const Json &owner, const std::string &path)
    {
        const CalibrationActionDef *entry = action_entry(string_member(&owner, "action"));
        const Json &args = *find(owner, "args");
        const std::string at = member(path, "args");
        for (auto it = args.begin(); it != args.end(); ++it)
        {
            if (entry != nullptr &&
                std::none_of(entry->args.begin(), entry->args.end(),
                             [&](const CalibrationActionArgDef &arg) { return it.key() == arg.name; }))
                return fail(Code::unknown_field, {member(at, it.key())});
            if (!is_kind(it.value(), Kind::NumberOrString))
                return malformed("type", member(at, it.key()));
        }
        if (entry != nullptr)
            for (const CalibrationActionArgDef &arg : entry->args)
                if (find(args, arg.name) == nullptr)
                    return malformed("missing", member(at, arg.name));
        return true;
    }

    bool values_shape(const Json &values, const std::string &path)
    {
        if (find(values, "list") != nullptr)
            return members(values, path, {{"list", Kind::Array, true}}) &&
                   each_of_kind(find(values, "list"), member(path, "list"), Kind::NumberOrString);
        return members(values, path,
                       {{"start", Kind::NumberOrString, true},
                        {"step", Kind::NumberOrString, true},
                        {"count", Kind::NumberOrString, true}});
    }

    bool display_shape(const Json &display, const std::string &path)
    {
        return members(display, path,
                       {{"format", Kind::String, true}, {"expr", Kind::String, false}, {"unit", Kind::String, false}});
    }

    // Each requirement: a name, or {name: argument}, or {name: [arguments]}
    bool requires_shape(const Json *list, const std::string &path)
    {
        if (list == nullptr)
            return true;
        for (size_t i = 0; i < list->size(); ++i)
        {
            const Json &entry = (*list)[i];
            const std::string at = item(path, i);
            if (entry.is_string())
            {
                // The one requirement of the list takes two arguments
                if (text_of(entry) == MACHINE_LIMIT_AT_LEAST)
                    return malformed("structure", at);
                continue;
            }
            if (!entry.is_object())
                return malformed("type", at);
            if (entry.size() != 1)
                return malformed("structure", at);
            const auto named = entry.begin();
            if (named.key() != MACHINE_LIMIT_AT_LEAST)
                continue;
            const Json &args = named.value();
            const std::string args_path = member(at, named.key());
            if (!args.is_array() || args.size() != 2)
                return malformed("type", args_path);
            if (!args[0].is_string())
                return malformed("type", item(args_path, 0));
            if (!is_kind(args[1], Kind::NumberOrString))
                return malformed("type", item(args_path, 1));
        }
        return true;
    }

    bool labels_shape(const Json &labels)
    {
        const Json &body = *find(m_root, "body");
        const std::string kind = string_member(&body, "kind");
        const bool model = kind == "model";
        const bool generated = one_of(kind, GENERATED_BODIES);
        std::vector<Member> list = {{"height_mm", Kind::Number, true}, {"every", Kind::Integer, false}};
        // A generated body places its own numbers; a drawn body's numbers are paths, with no depth and no mode
        if (!generated)
            list.push_back({"anchor", Kind::Object, model});
        if (kind != "paths")
            list.insert(list.end(),
                        {{"depth_mm", Kind::Number, model || generated}, {"mode", Kind::String, model || generated}});
        if (!members(labels, "labels", list))
            return false;
        const Json *anchor = find(labels, "anchor");
        if (anchor == nullptr)
            return true;
        // A number repeats upward only on one fixed mesh swept by height
        const std::string axis = string_member(&sweep_json(), "axis");
        const bool fixed = !model || find(body, "object") != nullptr;
        std::vector<Member> anchor_list = {{"object", Kind::String, true},
                                           {"face", Kind::String, true},
                                           {"at", Kind::Array, true}};
        if (fixed && (axis == "height" || !one_of(axis, AXES)))
            anchor_list.push_back({"pitch_mm", Kind::Number, false});
        if (!members(*anchor, "labels.anchor", anchor_list))
            return false;
        const Json &at = *find(*anchor, "at");
        if (at.size() != 3)
            return malformed("type", "labels.anchor.at");
        return each_of_kind(&at, "labels.anchor.at", Kind::Number);
    }

    bool read_shape(const Json &read)
    {
        const Json *belongs = find(read, "belongs_in");
        const bool listed = belongs != nullptr && belongs->is_array();
        if (!members(read, "read",
                     {{"kind", Kind::String, true},
                      {"expr", Kind::String, false},
                      {"belongs_in", listed ? Kind::Array : Kind::String, false},
                      {"text", Kind::Array, true}}))
            return false;
        if (listed && !each_of_kind(belongs, "read.belongs_in", Kind::String))
            return false;
        const Json &text = *find(read, "text");
        if (!each_of_kind(&text, "read.text", Kind::String))
            return false;
        if (text.size() > MAX_TEXTS)
            return malformed("structure", "read.text");
        return true;
    }

    bool selftest_shape(const Json &test, const std::string &path)
    {
        if (!members(test, path,
                     {{"name", Kind::String, true},
                      {"fixture", Kind::String, true},
                      {"variant", Kind::String, false},
                      {"build", Kind::String, false},
                      {"params", Kind::Object, true},
                      {"expect", Kind::Object, true}}))
            return false;
        if (!values_of_kind(find(test, "params"), member(path, "params"), Kind::NumberOrString))
            return false;
        const Json &expect = *find(test, "expect");
        const std::string at = member(path, "expect");
        if (!members(expect, at,
                     {{"count", Kind::Integer, false},
                      {"values", Kind::Array, false},
                      {"shown", Kind::Array, false},
                      {"starts_mm", Kind::Array, false},
                      {"at_height", Kind::Array, false},
                      {"at_band", Kind::Array, false},
                      {"read", Kind::Array, false},
                      {"hidden", Kind::Object, false},
                      {"fields", Kind::Array, false},
                      {"options", Kind::Object, false},
                      {"fastest_flow", Kind::Number, false},
                      {"flow_limit", Kind::Number, false},
                      {"warnings", Kind::Array, false},
                      {"refused", Kind::String, false}}))
            return false;
        if (!each_of_kind(find(expect, "values"), member(at, "values"), Kind::Number) ||
            !each_of_kind(find(expect, "starts_mm"), member(at, "starts_mm"), Kind::Number) ||
            !each_of_kind(find(expect, "shown"), member(at, "shown"), Kind::String) ||
            !each_of_kind(find(expect, "fields"), member(at, "fields"), Kind::String) ||
            !each_of_kind(find(expect, "warnings"), member(at, "warnings"), Kind::String) ||
            !pairs_of_kind(find(expect, "at_height"), member(at, "at_height"), Kind::Number, Kind::String) ||
            !pairs_of_kind(find(expect, "at_band"), member(at, "at_band"), Kind::Integer, Kind::String) ||
            !pairs_of_kind(find(expect, "read"), member(at, "read"), Kind::Number, Kind::Number) ||
            !values_of_kind(find(expect, "hidden"), member(at, "hidden"), Kind::Number) ||
            !values_of_kind(find(expect, "options"), member(at, "options"), Kind::Array))
            return false;
        if (const Json *options = find(expect, "options"))
            for (auto it = options->begin(); it != options->end(); ++it)
                if (!each_of_kind(&it.value(), member(member(at, "options"), it.key()), Kind::String))
                    return false;
        return true;
    }

    // ---- the values --------------------------------------------------------------------------------------------

    bool values()
    {
        if (!numbers_within(m_root, "") || !identity() || !param_ids() || !params() || !variants() || !body() ||
            !sweep() || !overrides() || !print_overrides() || !hold_actions() ||
            !requirements(find(m_root, "requires"), "requires", m_recipe->requirements) || !labels() || !marks() ||
            !sized() || !read_values() || !texts() || !selftests())
            return false;
        for (const std::optional<CalibrationCause> &fault : m_deferred)
            if (fault)
            {
                m_fault = fault;
                return false;
            }
        return true;
    }

    // No number of a recipe is beyond 1e9 in size
    bool numbers_within(const Json &value, const std::string &path)
    {
        if (value.is_number())
        {
            const double written = value.get<double>();
            if (!(std::fabs(written) <= MAX_NUMBER))
                return refuse_name(path, written_token(value));
        }
        else if (value.is_object())
        {
            for (auto it = value.begin(); it != value.end(); ++it)
                if (!numbers_within(it.value(), member(path, it.key())))
                    return false;
        }
        else if (value.is_array())
        {
            for (size_t i = 0; i < value.size(); ++i)
                if (!numbers_within(value[i], item(path, i)))
                    return false;
        }
        return true;
    }

    // A number of the recipe inside its bounds; outside them the cause carries the file's value as the JSON library
    // writes it back
    bool within(const Json &written, double lowest, double highest, const std::string &path)
    {
        const double number = written.get<double>();
        if (number < lowest || number > highest)
            return refuse_name(path, written_token(written));
        return true;
    }

    // Never a double: a Json made from one is written back with a point the file did not write
    bool within(double, double, double, const std::string &) = delete;

    const std::string &text(const Json &object, std::string_view name) const { return text_of(*find(object, name)); }

    double number_at(const Json &object, std::string_view name) const { return find(object, name)->get<double>(); }

    // A parameter the recipe declares; nothing for an id it does not
    const DeclaredParam *declared(const std::string &id) const
    {
        for (const DeclaredParam &param : m_declared)
            if (param.id == id)
                return &param;
        return nullptr;
    }

    const CalibrationParam *param_of(const std::string &id) const
    {
        for (const CalibrationParam &param : m_recipe->params)
            if (param.id == id)
                return &param;
        return nullptr;
    }

    // A name an expression reads is known when it has a value at that place in the recipe. A parameter's id always
    // means the parameter, never a setting of the same name.
    bool known(const CalibrationExprName &name, const Scope &scope) const
    {
        for (size_t i = 0; i < m_declared.size(); ++i)
            if (m_declared[i].id == name.name)
                return !name.indexed && i < scope.visible && !m_declared[i].choice;
        // flow_base is the flow test's smallest bead at its base speed, worked out from the presets at the test's tool
        if (name.name == "tool" || name.name == "body_height" || name.name == "flow_base")
            return !name.indexed;
        if (name.name == "value")
            return !name.indexed && scope.value;
        const ConfigOptionDef *def = print_config_def.get(name.name);
        if (def == nullptr)
            return false;
        return name.indexed ? numeric_list_option(def->type) : numeric_option(def->type);
    }

    // Parses an expression when the file loads; a fault is kept and the values read on
    void expression(const std::string &written, const std::string &path, const Scope &scope, CalibrationNumber &out)
    {
        out.literal = 0.;
        out.text = written;
        if (written.empty())
        {
            defer(EXPRESSION_MALFORMED, Code::expression_malformed, {path, "syntax"});
            return;
        }
        CalibrationExprParsed parsed = parse_calibration_expr(written);
        if (parsed.expr == nullptr)
        {
            defer(EXPRESSION_MALFORMED, Code::expression_malformed, {path, calibration_token(parsed.error)});
            return;
        }
        for (const CalibrationExprName &name : parsed.names)
            if (!known(name, scope))
            {
                defer(EXPRESSION_UNKNOWN_NAME, Code::expression_unknown_name, {path, calibration_token(name.name)});
                break;
            }
        out.expr = std::move(parsed.expr);
    }

    // A number of a recipe: a JSON number is a literal, a JSON string an expression
    CalibrationNumber number(const Json &value, const std::string &path, const Scope &scope)
    {
        CalibrationNumber out;
        if (value.is_number())
            out.literal = value.get<double>();
        else
            expression(text_of(value), path, scope, out);
        return out;
    }

    std::optional<CalibrationNumber> number_if(const Json &object, std::string_view name, const std::string &path,
                                               const Scope &scope)
    {
        const Json *value = find(object, name);
        if (value == nullptr)
            return std::nullopt;
        return number(*value, member(path, name), scope);
    }

    bool identity()
    {
        const std::string &id = text(m_root, "id");
        if (!is_recipe_id(id))
            return refuse_name("id", calibration_token(id));
        const std::string &version = text(m_root, "version");
        std::array<long long, 3> numbers{};
        if (!three_numbers(version, numbers))
            return refuse_name("version", calibration_token(version));
        // The number of the file's object in its test's submenu; the shapes have held it to a whole number
        const Json *object = find(m_root, "object");
        if (object != nullptr && !within(*object, 1., double(MAX_OBJECT_NUMBER), "object"))
            return false;
        const std::string &category = text(m_root, "category");
        if (!one_of(category, CATEGORIES))
            return refuse_name("category", calibration_token(category));
        m_recipe->id = id;
        m_recipe->version = version;
        m_recipe->object_number = object != nullptr ? static_cast<int>(object->get<double>()) : 1;
        m_recipe->category = category == "filament" ? CalibrationCategory::Filament
                             : category == "print"  ? CalibrationCategory::Print
                                                    : CalibrationCategory::Printer;
        m_recipe->title = clean(text(m_root, "title"), CAP_LABEL);
        m_recipe->summary = clean(text(m_root, "summary"), CAP_SUMMARY);
        m_recipe->author = clean(text(m_root, "author"), CAP_TEXT);
        m_recipe->license = clean(text(m_root, "license"), CAP_TEXT);
        if (const Json *credit = find(m_root, "model_credit"))
        {
            CalibrationModelCredit out;
            out.title = clean(text(*credit, "title"), CAP_TEXT);
            out.author = clean(text(*credit, "author"), CAP_TEXT);
            out.source = clean(text(*credit, "source"), CAP_TEXT);
            out.license = clean(text(*credit, "license"), CAP_TEXT);
            out.changes = clean(string_member(credit, "changes"), CAP_TEXT);
            out.source_part = clean(string_member(credit, "source_part"), CAP_TEXT);
            m_recipe->model_credit = std::move(out);
        }
        return true;
    }

    // The ids of the parameters, of their options and of the variants. Their patterns are names; their being
    // reserved or written twice is a fault of the ids.
    bool param_ids()
    {
        if (const Json *params = find(m_root, "params"))
        {
            if (params->size() > MAX_PARAMS)
                defer(IDS, Code::too_many_params, {std::to_string(params->size()), std::to_string(MAX_PARAMS)});
            std::set<std::string> seen;
            for (size_t i = 0; i < params->size(); ++i)
            {
                const Json &param = (*params)[i];
                const std::string path = item("params", i);
                const std::string &id = text(param, "id");
                if (!is_name(id))
                    return refuse_name(member(path, "id"), calibration_token(id));
                if (one_of(id, RESERVED_IDS))
                    defer(IDS, Code::reserved_id, {calibration_token(id)});
                if (!seen.insert(id).second)
                    defer(IDS, Code::duplicate_id, {"params", calibration_token(id)});
                const Json *hidden = find(param, "hidden");
                const bool is_hidden = hidden != nullptr && hidden->get<bool>();
                const bool choice = !is_hidden && string_member(&param, "type") == "choice";
                m_declared.push_back({id, choice});
                if (choice && !ids_of(*find(param, "options"), member(path, "options")))
                    return false;
            }
        }
        if (const Json *variants = find(m_root, "variants"))
            return ids_of(*variants, "variants");
        return true;
    }

    bool ids_of(const Json &list, const std::string &path)
    {
        std::set<std::string> seen;
        for (size_t i = 0; i < list.size(); ++i)
        {
            const std::string &id = text(list[i], "id");
            if (!is_name(id))
                return refuse_name(member(item(path, i), "id"), calibration_token(id));
            if (!seen.insert(id).second)
                defer(IDS, Code::duplicate_id, {path, calibration_token(id)});
        }
        return true;
    }

    bool params()
    {
        const Json *params = find(m_root, "params");
        if (params == nullptr)
            return true;
        for (size_t i = 0; i < params->size(); ++i)
        {
            const Json &json = (*params)[i];
            const std::string path = item("params", i);
            // An expression of a parameter reads the parameters declared before it
            const Scope scope{i, false};
            CalibrationParam param;
            param.id = text(json, "id");
            const Json *hidden = find(json, "hidden");
            if (hidden != nullptr && hidden->get<bool>())
                param.type = CalibrationParamType::Hidden;
            else
            {
                const std::string &type = text(json, "type");
                if (type == "integer")
                    param.type = CalibrationParamType::Integer;
                else if (type == "number")
                    param.type = CalibrationParamType::Number;
                else if (type == "choice")
                    param.type = CalibrationParamType::Choice;
                else if (type == "boolean")
                    param.type = CalibrationParamType::Boolean;
                else
                    return refuse_name(member(path, "type"), calibration_token(type));
            }
            param.label = clean(string_member(&json, "label"), CAP_LABEL);
            param.unit = clean(string_member(&json, "unit"), CAP_LABEL);
            if (const Json *bind = find(json, "bind"))
            {
                // The hint shows the bound key's value, so only a numeric key may be bound
                const std::string &key = text_of(*bind);
                const ConfigOptionDef *def = print_config_def.get(key);
                if (def == nullptr || !(numeric_option(def->type) || numeric_list_option(def->type)))
                    return refuse_name(member(path, "bind"), calibration_token(key));
                param.bind = key;
            }
            if (const Json *step = find(json, "step"))
            {
                // A step's decimals are the field's decimals: four at most
                const double value = step->get<double>();
                const double scaled = value * 1e4;
                if (!(value >= 1e-4 && value <= MAX_NUMBER) ||
                    std::fabs(scaled - std::round(scaled)) > 1e-6 * std::max(1., scaled))
                    return refuse_name(member(path, "step"), written_token(*step));
                param.step = value;
            }
            if (param.type == CalibrationParamType::Choice)
            {
                const Json &options = *find(json, "options");
                for (size_t j = 0; j < options.size(); ++j)
                    param.options.push_back({text(options[j], "id"), clean(text(options[j], "label"), CAP_LABEL)});
                const std::string &chosen = text(json, "default");
                if (std::none_of(param.options.begin(), param.options.end(),
                                 [&chosen](const CalibrationOption &option) { return option.id == chosen; }))
                    return refuse_name(member(path, "default"), calibration_token(chosen));
                param.default_option = chosen;
            }
            else if (param.type == CalibrationParamType::Boolean)
            {
                // Stored as the number an expression reads: 1 for true, 0 for false
                param.default_value.emplace();
                param.default_value->literal = find(json, "default")->get<bool>() ? 1. : 0.;
            }
            else
            {
                param.default_value = number(*find(json, "default"), member(path, "default"), scope);
                param.min = number_if(json, "min", path, scope);
                param.max = number_if(json, "max", path, scope);
            }
            m_recipe->params.push_back(std::move(param));
        }
        return true;
    }

    bool variants()
    {
        const Json *variants = find(m_root, "variants");
        if (variants == nullptr)
            return true;
        for (size_t i = 0; i < variants->size(); ++i)
        {
            const Json &json = (*variants)[i];
            const std::string path = item("variants", i);
            CalibrationVariant variant;
            variant.id = text(json, "id");
            variant.label = clean(text(json, "label"), CAP_LABEL);
            const Json &set = *find(json, "set");
            for (auto it = set.begin(); it != set.end(); ++it)
            {
                // A variant replaces the defaults of parameters whose value is a number
                const DeclaredParam *param = declared(it.key());
                if (param == nullptr || param->choice)
                    return refuse_name(member(path, "set"), calibration_token(it.key()));
                variant.set.emplace_back(it.key(), it.value().get<double>());
            }
            m_recipe->variants.push_back(std::move(variant));
        }
        return true;
    }

    bool body()
    {
        const Json &json = *find(m_root, "body");
        CalibrationBody &body = m_recipe->body;
        const std::string &kind = text(json, "kind");
        if (kind == "model")
        {
            body.kind = CalibrationBodyKind::Model;
            body.object = string_member(&json, "object");
            body.base = string_member(&json, "base");
            body.per_band = string_member(&json, "per_band");
            // The shapes have held leans to true or false
            const Json *leans = find(json, "leans");
            body.leans = leans != nullptr && leans->get<bool>();
            // The mesh's box is known once the file's reader has read the mesh, and that reader holds the spot to it
            return seam_values(json, std::nullopt);
        }
        if (kind == "tower")
        {
            body.kind = CalibrationBodyKind::Tower;
            const std::string &shape = text(json, "shape");
            if (shape == "box")
            {
                body.shape = CalibrationTowerShape::Box;
                if (!size_values(json, 2))
                    return false;
                return seam_values(json, Vec2d(0.5 * body.size_mm.x(), 0.5 * body.size_mm.y()));
            }
            if (shape != "column")
                return refuse_name("body.shape", calibration_token(shape));
            body.shape = CalibrationTowerShape::Column;
            body.diameter_mm = number_at(json, "diameter_mm");
            const double sides = number_at(json, "sides");
            if (!within(*find(json, "diameter_mm"), 1., 500., "body.diameter_mm") ||
                !within(*find(json, "sides"), 3., 360., "body.sides"))
                return false;
            body.sides = static_cast<int>(sides);
            // A column's outline has its box centred on the origin
            Vec2d lowest = Vec2d::Zero();
            Vec2d highest = Vec2d::Zero();
            for (const Vec2d &corner : calibration_column_outline(body.sides, body.diameter_mm))
            {
                lowest = lowest.cwiseMin(corner);
                highest = highest.cwiseMax(corner);
            }
            const Vec2d half = 0.5 * (highest - lowest);
            return seam_values(json, half);
        }
        if (kind == "chips")
        {
            body.kind = CalibrationBodyKind::Chips;
            body.gap_mm = number_at(json, "gap_mm");
            return size_values(json, 3) && within(*find(json, "gap_mm"), 0., 100., "body.gap_mm");
        }
        if (kind == "paths")
        {
            body.kind = CalibrationBodyKind::Paths;
            body.pattern = text(json, "pattern");
            if (!one_of(body.pattern, PATTERNS))
                return refuse_name("body.pattern", calibration_token(body.pattern));
            // Each field must be a literal within its bounds; they are checked in the order of the pattern's table
            for (const PatternField &field : pattern_fields_of(body.pattern))
            {
                const Json &written = *find(json, field.name);
                if (!within(written, field.lowest, field.highest, member("body", field.name)))
                    return false;
                body.pattern_fields[std::string(field.name)].literal = written.get<double>();
            }
            return true;
        }
        return refuse_name("body.kind", calibration_token(kind));
    }

    // The body's seam spots, where it has any, in the order written; a spot written alone is a list of one. Where half
    // is given, each spot may lie at most CAL_SEAM_PAST_BOX_MM outside the box that reaches that far to either side of
    // 0. The first spot past that is refused with the first of its numbers that is past it, as the file wrote that
    // number.
    bool seam_values(const Json &json, const std::optional<Vec2d> &half)
    {
        const Json *seam = find(json, "seam");
        if (seam == nullptr)
            return true;
        const bool alone = (*seam)[0].is_number();
        const size_t count = alone ? 1 : seam->size();
        std::vector<Vec2d> spots;
        spots.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            const Json &written = alone ? *seam : (*seam)[i];
            const Vec2d spot(written[0].get<double>(), written[1].get<double>());
            if (half)
                for (int k = 0; k < 2; ++k)
                    if (std::fabs(spot[k]) > (*half)[k] + CAL_SEAM_PAST_BOX_MM)
                        return refuse_name("body.seam", written_token(written[size_t(k)]));
            spots.push_back(spot);
        }
        m_recipe->body.seams = std::move(spots);
        return true;
    }

    bool size_values(const Json &json, size_t count)
    {
        const Json &size = *find(json, "size_mm");
        for (size_t k = 0; k < count; ++k)
        {
            const double value = size[k].get<double>();
            if (!within(size[k], 1., 500., item("body.size_mm", k)))
                return false;
            m_recipe->body.size_mm[k] = value;
        }
        return true;
    }

    bool sweep()
    {
        const Json &json = sweep_json();
        const std::string path = "sweeps[0]";
        CalibrationSweepSpec &sweep = m_recipe->sweep;
        const std::string &axis = text(json, "axis");
        if (axis == "height")
            sweep.axis = CalibrationAxis::Height;
        else if (axis == "copy")
            sweep.axis = CalibrationAxis::Copy;
        else if (axis == "cell")
            sweep.axis = CalibrationAxis::Cell;
        else
            return refuse_name(member(path, "axis"), calibration_token(axis));
        // Only a drawn body may be swept by cell, and a drawn body must be
        if ((m_recipe->body.kind == CalibrationBodyKind::Paths) != (sweep.axis == CalibrationAxis::Cell))
            return refuse_name(member(path, "axis"), calibration_token(axis));

        const Json &vary = *find(json, "vary");
        if (find(vary, "by_flavor") != nullptr)
        {
            sweep.vary.kind = CalibrationVaryKind::ByFlavor;
            const Json &entries = *find(vary, "by_flavor");
            for (size_t k = 0; k < entries.size(); ++k)
            {
                CalibrationFlavorEntry entry;
                if (!flavor_entry(entries[k], item(member(path, "vary.by_flavor"), k), entry))
                    return false;
                sweep.by_flavor.push_back(std::move(entry));
            }
            if (!flavors_covered_once(sweep.by_flavor, member(path, "vary.by_flavor")))
                return false;
        }
        else if (!vary_values(vary, member(path, "vary"), sweep.vary))
            return false;

        if (const Json *values = find(json, "values"))
            sweep.values = values_of(*values, member(path, "values"));
        if (const Json *display = find(json, "display"))
        {
            CalibrationDisplay out;
            if (!display_values(*display, member(path, "display"), out))
                return false;
            sweep.display = std::move(out);
        }
        if (sweep.axis == CalibrationAxis::Height)
        {
            sweep.band_mm = number_at(json, "band_mm");
            sweep.skip_mm = number_at(json, "skip_mm");
            // With a base mesh the skip is the base's height, which the reader checks against the mesh, and it must be
            // from 0.2 to 100 mm
            const double least_skip = m_recipe->body.base.empty() ? 0. : 0.2;
            if (!within(*find(json, "band_mm"), CAL_BAND_MM_LEAST, CAL_BAND_MM_MOST, member(path, "band_mm")) ||
                !within(*find(json, "skip_mm"), least_skip, 100., member(path, "skip_mm")))
                return false;
            // A band's height written in the file is held here to the range the resolver holds an expression's value to
            if (const Json *height = find(json, "band_height");
                height != nullptr && height->is_number() &&
                !within(*height, CAL_BAND_MM_LEAST, CAL_BAND_MM_MOST, member(path, "band_height")))
                return false;
        }
        sweep.base = number_if(json, "base", path, every_param());
        sweep.first_layer = number_if(json, "first_layer", path, every_param());
        sweep.band_height = number_if(json, "band_height", path, every_param());
        // A stack with no base mesh under it begins on the bed
        if (sweep.axis == CalibrationAxis::Height && !m_recipe->body.per_band.empty() && m_recipe->body.base.empty() &&
            !within(*find(json, "skip_mm"), 0., 0., member(path, "skip_mm")))
            return false;
        return true;
    }

    bool flavor_entry(const Json &json, const std::string &path, CalibrationFlavorEntry &entry)
    {
        const Json &flavors = *find(json, "flavors");
        for (size_t m = 0; m < flavors.size(); ++m)
        {
            const std::string &flavor = text_of(flavors[m]);
            if (!one_of(flavor, FLAVORS))
                return refuse_name(item(member(path, "flavors"), m), calibration_token(flavor));
            entry.flavors.push_back(flavor);
        }
        if (const Json *build = find(json, "build"))
        {
            entry.build = text_of(*build);
            if (!one_of(entry.build, BUILDS))
                return refuse_name(member(path, "build"), calibration_token(entry.build));
        }
        if (!vary_values(json, path, entry.vary))
            return false;
        if (const Json *values = find(json, "values"))
            entry.values = values_of(*values, member(path, "values"));
        if (const Json *display = find(json, "display"))
        {
            CalibrationDisplay out;
            if (!display_values(*display, member(path, "display"), out))
                return false;
            entry.display = std::move(out);
        }
        return requirements(find(json, "requires"), member(path, "requires"), entry.requirements);
    }

    // No two listings of a flavour cover one build; an entry with no build covers every build
    bool flavors_covered_once(const std::vector<CalibrationFlavorEntry> &entries, const std::string &path)
    {
        // Each flavour listed so far, with its entry's build
        std::vector<std::pair<std::string, std::string>> listed;
        for (const CalibrationFlavorEntry &entry : entries)
            for (const std::string &flavor : entry.flavors)
            {
                for (const auto &[earlier, build] : listed)
                    if (earlier == flavor && (build.empty() || entry.build.empty() || build == entry.build))
                        return fail(Code::duplicate_id, {path, calibration_token(flavor)});
                listed.emplace_back(flavor, entry.build);
            }
        return true;
    }

    // The form of a vary that is not by_flavor: a setting, a state, an action or a flow
    bool vary_values(const Json &json, const std::string &path, CalibrationVary &vary)
    {
        if (const Json *flow = find(json, "flow"))
        {
            vary.kind = CalibrationVaryKind::Flow;
            vary.name = text_of(*flow);
            if (!one_of(vary.name, FLOWS))
                return refuse_name(member(path, "flow"), calibration_token(vary.name));
            return true;
        }
        if (const Json *setting = find(json, "setting"))
        {
            vary.kind = CalibrationVaryKind::Setting;
            vary.name = text_of(*setting);
            swept_setting(vary.name);
            return true;
        }
        if (const Json *state = find(json, "state"))
        {
            vary.kind = CalibrationVaryKind::State;
            vary.name = text_of(*state);
            if (!one_of(vary.name, STATES))
                return refuse_name(member(path, "state"), calibration_token(vary.name));
            return true;
        }
        vary.kind = CalibrationVaryKind::Action;
        vary.name = text(json, "action");
        if (action_entry(vary.name) == nullptr)
            return refuse_name(member(path, "action"), calibration_token(vary.name));
        return args_values(*find(json, "args"), member(path, "args"), vary.args, true);
    }

    // Each argument is a number, a parameter or, in a sweep, the swept value
    bool args_values(const Json &args, const std::string &path, std::vector<CalibrationArg> &out, bool sweeping)
    {
        for (auto it = args.begin(); it != args.end(); ++it)
        {
            CalibrationArg arg;
            arg.name = it.key();
            if (it.value().is_number())
                arg.number = it.value().get<double>();
            else
            {
                arg.ref = text_of(it.value());
                if (!(sweeping && arg.ref == "value") && declared(arg.ref) == nullptr)
                    return refuse_name(member(path, it.key()), calibration_token(arg.ref));
            }
            out.push_back(std::move(arg));
        }
        return true;
    }

    CalibrationValues values_of(const Json &json, const std::string &path)
    {
        CalibrationValues values;
        if (const Json *list = find(json, "list"))
        {
            values.is_list = true;
            for (size_t j = 0; j < list->size(); ++j)
                values.list.push_back(number((*list)[j], item(member(path, "list"), j), every_param()));
            return values;
        }
        values.start = number(*find(json, "start"), member(path, "start"), every_param());
        values.step = number(*find(json, "step"), member(path, "step"), every_param());
        values.count = number(*find(json, "count"), member(path, "count"), every_param());
        return values;
    }

    bool display_values(const Json &json, const std::string &path, CalibrationDisplay &display)
    {
        // The one string of a recipe that is a format by design; it is never handed to a format call
        display.format = text(json, "format");
        if (!is_format(display.format))
            return refuse_name(member(path, "format"), calibration_token(display.format));
        if (const Json *expr = find(json, "expr"))
        {
            CalibrationNumber shown;
            expression(text_of(*expr), member(path, "expr"), every_param(true), shown);
            display.expr = std::move(shown);
        }
        display.unit = clean(string_member(&json, "unit"), CAP_LABEL);
        return true;
    }

    bool is_extruder_key(const std::string &key) const
    {
        const std::vector<std::string> &keys = calibration_extruder_keys();
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    }

    static const CalibrationObjectKey *object_row(const std::string &key)
    {
        for (const CalibrationObjectKey &row : calibration_object_keys())
            if (key == row.key)
                return &row;
        return nullptr;
    }

    // A swept setting is written on the test's objects as an override is, so it must be on the same list and be a key
    // whose value is a number or a percentage. A key on the list whose value is neither cannot be varied on the
    // sweep's axis, which is read before the vary.
    void swept_setting(const std::string &key)
    {
        if (is_extruder_key(key))
        {
            defer(EXTRUDER_KEY, Code::extruder_key, {calibration_token(key)});
            return;
        }
        const CalibrationObjectKey *row = object_row(key);
        const ConfigOptionDef *def = print_config_def.get(key);
        if (row == nullptr || row->key_class != CalibrationObjectKeyClass::Allowed || def == nullptr)
            defer(OBJECT_KEY, Code::object_key_not_allowed, {calibration_token(key)});
        // A body with a seam spot may not sweep a key that moves its wall off the seam line
        else if (!m_recipe->body.seams.empty() && calibration_moves_wall_off_seam_line(key))
            defer(OBJECT_KEY, Code::object_key_not_allowed, {calibration_token(key)});
        else if (!(numeric_option(def->type) || def->type == coFloatOrPercent))
            defer(OBJECT_KEY, Code::key_not_sweepable,
                  {calibration_token(key), calibration_axis_token(m_recipe->sweep.axis)});
    }

    bool overrides()
    {
        const Json *overrides = find(m_root, "overrides");
        if (overrides == nullptr)
            return true;
        // Spiral vase forces one perimeter, no top layers and no infill in the print only, and an object's own value
        // wins over that, so a vase test may set the three only to the values vase mode forces
        const Json *print = find(m_root, "print_overrides");
        const Json *vase = print == nullptr ? nullptr : find(*print, "spiral_vase");
        const bool spiral_vase = vase != nullptr && vase->is_boolean() && vase->get<bool>();
        for (auto it = overrides->begin(); it != overrides->end(); ++it)
        {
            CalibrationOverride entry;
            entry.key = it.key();
            if (override_value(entry, it.value(), spiral_vase))
                m_recipe->overrides.push_back(std::move(entry));
        }
        return true;
    }

    // Reads one override as the setting's type says. Returns false and keeps the fault when the key, the JSON kind of
    // its value or the value is refused. The key is checked before the value's kind, and the kind before the value.
    bool override_value(CalibrationOverride &entry, const Json &value, bool spiral_vase)
    {
        const std::string &key = entry.key;
        // A key a test may not set on its objects
        const auto refuse_key = [this, &key]()
        {
            defer(OBJECT_KEY, Code::object_key_not_allowed, {calibration_token(key)});
            return false;
        };
        // A value of a JSON kind the setting does not take
        const auto refuse_kind = [this, &key]()
        {
            defer(OBJECT_KEY, Code::recipe_malformed, {"type", member("overrides", key)});
            return false;
        };
        // A value of the right kind that the row's bounds, the setting's names or spiral vase refuse
        const auto refuse_value = [this, &key, &value]()
        {
            defer(OBJECT_KEY, Code::object_value_not_allowed, {calibration_token(key), written_token(value)});
            return false;
        };
        if (is_extruder_key(key))
        {
            defer(EXTRUDER_KEY, Code::extruder_key, {calibration_token(key)});
            return false;
        }
        const CalibrationObjectKey *row = object_row(key);
        const ConfigOptionDef *def = print_config_def.get(key);
        if (row == nullptr || row->key_class != CalibrationObjectKeyClass::Allowed || def == nullptr)
            return refuse_key();
        // The engine sets these on a drawn body's objects
        if (m_recipe->body.kind == CalibrationBodyKind::Paths && pinned_by_drawn_body(key))
            return refuse_key();
        // The engine holds these at 0 on the objects of a body with a seam spot
        if (!m_recipe->body.seams.empty() && calibration_moves_wall_off_seam_line(key))
            return refuse_key();

        switch (def->type)
        {
        case coBool:
            // A switch takes JSON true or false and nothing else
            if (!value.is_boolean())
                return refuse_kind();
            entry.kind = CalibrationOverrideKind::Switch;
            entry.on = value.get<bool>();
            if (!(row->min <= (entry.on ? 1. : 0.) && (entry.on ? 1. : 0.) <= row->max))
                return refuse_value();
            break;
        case coEnum:
        {
            // Any of the setting's own names; a choice with no names takes none
            if (!def->enum_def)
                return refuse_key();
            if (!value.is_string())
                return refuse_kind();
            const std::vector<std::string> &names = def->enum_def->values();
            if (std::find(names.begin(), names.end(), text_of(value)) == names.end())
                return refuse_value();
            entry.kind = CalibrationOverrideKind::Choice;
            entry.choice = text_of(value);
            break;
        }
        case coInt:
        case coFloat:
        case coPercent:
        case coFloatOrPercent:
            if (value.is_boolean())
                return refuse_kind();
            if (value.is_number())
            {
                entry.kind = CalibrationOverrideKind::Number;
                entry.number = value.get<double>();
                if ((def->type == coInt && std::floor(entry.number) != entry.number) || entry.number < row->min ||
                    entry.number > row->max)
                    return refuse_value();
            }
            else if (!text_of(value).empty() && text_of(value).back() == '%')
            {
                // A percentage: on a percentage key within the row's bounds, on a number-or-percentage key within
                // its percentage's bounds, and on no other key
                const std::optional<double> percent = percentage(text_of(value));
                if (!percent || def->type == coInt || def->type == coFloat)
                    return refuse_value();
                const double lowest = def->type == coPercent ? row->min : row->percent_min;
                const double highest = def->type == coPercent ? row->max : row->percent_max;
                if (lowest > highest || *percent < lowest || *percent > highest)
                    return refuse_value();
                entry.kind = CalibrationOverrideKind::Percent;
                entry.number = *percent;
            }
            else
            {
                // Its value is tested when the test is resolved
                entry.kind = CalibrationOverrideKind::Expression;
                expression(text_of(value), member("overrides", key), every_param(), entry.expr);
            }
            break;
        default:
            return refuse_key();
        }

        if (spiral_vase)
        {
            const bool literal = entry.kind == CalibrationOverrideKind::Number ||
                                 entry.kind == CalibrationOverrideKind::Percent;
            if ((key == "perimeters" && !(literal && entry.number == 1.)) ||
                (key == "top_solid_layers" && !(literal && entry.number == 0.)) ||
                (key == "fill_density" && !(literal && entry.number == 0.)))
                return refuse_value();
        }
        return true;
    }

    static const CalibrationPrintKey *print_row(const std::string &key)
    {
        for (const CalibrationPrintKey &row : calibration_print_keys())
            if (key == row.key)
                return &row;
        return nullptr;
    }

    bool print_overrides()
    {
        const Json *print = find(m_root, "print_overrides");
        if (print == nullptr)
            return true;
        for (auto it = print->begin(); it != print->end(); ++it)
        {
            const std::string &key = it.key();
            const Json &value = it.value();
            const CalibrationPrintKey *row = print_row(key);
            const ConfigOptionDef *def = print_config_def.get(key);
            const bool is_switch = def != nullptr && (def->type == coBool || def->type == coBools);
            // The key, then the value's JSON kind, then the value: a switch takes JSON true or false, every other key
            // a JSON number, and a value is never an expression
            if (row == nullptr || !row->recipe_may_write || def == nullptr)
            {
                defer(PRINT_KEY, Code::print_override_not_allowed, {calibration_token(key)});
                continue;
            }
            if (is_switch ? !value.is_boolean() : !value.is_number())
            {
                defer(PRINT_KEY, Code::recipe_malformed, {"type", member("print_overrides", key)});
                continue;
            }
            const double written = is_switch ? (value.get<bool>() ? 1. : 0.) : value.get<double>();
            if (!(row->min <= written && written <= row->max))
            {
                defer(PRINT_KEY, Code::print_override_value_not_allowed,
                      {calibration_token(key), written_token(value)});
                continue;
            }
            m_recipe->print_overrides.push_back({key, written});
        }
        return true;
    }

    bool hold_actions()
    {
        const Json *holds = find(m_root, "hold_actions");
        if (holds == nullptr)
            return true;
        for (size_t i = 0; i < holds->size(); ++i)
        {
            const Json &json = (*holds)[i];
            const std::string path = item("hold_actions", i);
            CalibrationHoldAction hold;
            hold.action = text(json, "action");
            if (action_entry(hold.action) == nullptr)
                return refuse_name(member(path, "action"), calibration_token(hold.action));
            if (!args_values(*find(json, "args"), member(path, "args"), hold.args, false))
                return false;
            m_recipe->hold_actions.push_back(std::move(hold));
        }
        return true;
    }

    bool requirements(const Json *list, const std::string &path, std::vector<CalibrationRequirement> &out)
    {
        if (list == nullptr)
            return true;
        for (size_t i = 0; i < list->size(); ++i)
        {
            const Json &entry = (*list)[i];
            const std::string at = item(path, i);
            // A bare name is not on the list, because the list's one requirement takes arguments
            if (entry.is_string())
                return refuse_name(at, calibration_token(text_of(entry)));
            const auto named = entry.begin();
            if (named.key() != MACHINE_LIMIT_AT_LEAST)
                return refuse_name(at, calibration_token(named.key()));
            const Json &args = named.value();
            const std::string args_path = member(at, named.key());
            CalibrationRequirement requirement;
            requirement.name = named.key();
            requirement.limit = text_of(args[0]);
            if (!one_of(requirement.limit, LIMITS))
                return refuse_name(args_path, calibration_token(requirement.limit));
            requirement.value = number(args[1], item(args_path, 1), every_param());
            out.push_back(std::move(requirement));
        }
        return true;
    }

    bool labels()
    {
        const Json *json = find(m_root, "labels");
        if (json == nullptr)
            return true;
        CalibrationLabels labels;
        labels.height_mm = number_at(*json, "height_mm");
        // A drawn body's numbers are 2 to 10 mm high, every other body's 1 to 50
        const bool drawn = m_recipe->body.kind == CalibrationBodyKind::Paths;
        if (!within(*find(*json, "height_mm"), drawn ? 2. : 1., drawn ? 10. : 50., "labels.height_mm"))
            return false;
        if (drawn)
            labels.mode = CalibrationLabelMode::Drawn;
        else
        {
            labels.depth_mm = number_at(*json, "depth_mm");
            if (!within(*find(*json, "depth_mm"), 0.05, 5., "labels.depth_mm"))
                return false;
            const std::string &mode = text(*json, "mode");
            if (mode == "engrave")
                labels.mode = CalibrationLabelMode::Engrave;
            else if (mode == "raise")
                labels.mode = CalibrationLabelMode::Raise;
            else
                return refuse_name("labels.mode", calibration_token(mode));
        }
        if (const Json *every = find(*json, "every"))
        {
            if (!within(*every, 1., 60., "labels.every"))
                return false;
            labels.every = static_cast<int>(every->get<double>());
        }
        if (const Json *anchor = find(*json, "anchor"))
        {
            CalibrationAnchor out;
            out.object = text(*anchor, "object");
            const std::string &face = text(*anchor, "face");
            if (face == "+x")
                out.face = CalibrationFace::PlusX;
            else if (face == "-x")
                out.face = CalibrationFace::MinusX;
            else if (face == "+y")
                out.face = CalibrationFace::PlusY;
            else if (face == "-y")
                out.face = CalibrationFace::MinusY;
            else if (face == "+z")
                out.face = CalibrationFace::PlusZ;
            else if (face == "-z")
            {
                // A raised number on the bottom face would print in the air under the object. The face is right for an
                // engraved number, so the refusal names the mode.
                if (labels.mode == CalibrationLabelMode::Raise)
                    return refuse_name("labels.mode", calibration_token("raise"));
                out.face = CalibrationFace::MinusZ;
            }
            else
                return refuse_name("labels.anchor.face", calibration_token(face));
            const Json &at = *find(*anchor, "at");
            for (size_t k = 0; k < 3; ++k)
            {
                out.at[k] = at[k].get<double>();
                if (!within(at[k], -1000., 1000., item("labels.anchor.at", k)))
                    return false;
            }
            if (const Json *pitch = find(*anchor, "pitch_mm"))
            {
                out.pitch_mm = pitch->get<double>();
                if (!within(*pitch, 0.2, 100., "labels.anchor.pitch_mm"))
                    return false;
            }
            labels.anchor = std::move(out);
        }
        m_recipe->labels = std::move(labels);
        return true;
    }

    // The shapes have already held marks to an object with no member, on a tower
    bool marks()
    {
        m_recipe->marks = find(m_root, "marks") != nullptr;
        return true;
    }

    // The shapes have already held sized to an object with no member, on a tower or a model
    bool sized()
    {
        m_recipe->sized = find(m_root, "sized") != nullptr;
        return true;
    }

    bool read_values()
    {
        const Json &json = *find(m_root, "read");
        CalibrationRead &read = m_recipe->read;
        const std::string &kind = text(json, "kind");
        if (kind == "pick")
            read.kind = CalibrationReadKind::Pick;
        else if (kind == "height")
            read.kind = CalibrationReadKind::Height;
        else if (kind == "band")
            read.kind = CalibrationReadKind::Band;
        else
            return refuse_name("read.kind", calibration_token(kind));
        if (const Json *expr = find(json, "expr"))
        {
            CalibrationNumber derived;
            expression(text_of(*expr), "read.expr", every_param(true), derived);
            read.expr = std::move(derived);
        }
        if (const Json *belongs = find(json, "belongs_in"))
            if (!belongs_in(*belongs, read))
                return false;
        for (const Json &line : *find(json, "text"))
            read.text.push_back(clean(text_of(line), CAP_TEXT));
        return true;
    }

    // A result setting of the compiled list, that setting followed by its own switch, or the firmware
    bool belongs_in(const Json &json, CalibrationRead &read)
    {
        if (json.is_string())
        {
            const std::string &key = text_of(json);
            if (key == "firmware")
            {
                read.belongs_in_firmware = true;
                return true;
            }
            if (result_row(key) == nullptr)
                return refuse_name("read.belongs_in", calibration_token(key));
            read.belongs_in = {key};
            return true;
        }
        if (json.empty())
            return refuse_name("read.belongs_in", calibration_token(""));
        const std::string &first = text_of(json[0]);
        const ResultRow *row = result_row(first);
        if (row == nullptr)
            return refuse_name("read.belongs_in[0]", calibration_token(first));
        const std::string second = json.size() > 1 ? text_of(json[1]) : std::string();
        if (row->switch_key.empty() || second != row->switch_key)
            return refuse_name("read.belongs_in[1]", calibration_token(second));
        if (json.size() > 2)
            return refuse_name("read.belongs_in[2]", calibration_token(text_of(json[2])));
        read.belongs_in = {first, second};
        return true;
    }

    bool texts()
    {
        if (const Json *instructions = find(m_root, "instructions"))
            for (const Json &line : *instructions)
                m_recipe->instructions.push_back(clean(text_of(line), CAP_TEXT));
        m_recipe->image = string_member(&m_root, "image");
        return true;
    }

    bool selftests()
    {
        const Json *tests = find(m_root, "selftest");
        if (tests == nullptr)
            return true;
        for (size_t i = 0; i < tests->size(); ++i)
        {
            CalibrationSelfTest test;
            if (!selftest((*tests)[i], item("selftest", i), test))
                return false;
            m_recipe->selftest.push_back(std::move(test));
        }
        return true;
    }

    bool selftest(const Json &json, const std::string &path, CalibrationSelfTest &test)
    {
        test.name = text(json, "name");
        if (!is_selftest_name(test.name))
            return refuse_name(member(path, "name"), calibration_token(test.name));
        // The console joins the fixture's name to its folder, so it is a name and never a path
        test.fixture = text(json, "fixture");
        if (!is_name(test.fixture))
            return refuse_name(member(path, "fixture"), calibration_token(test.fixture));
        test.variant = string_member(&json, "variant");
        if (!test.variant.empty() &&
            std::none_of(m_recipe->variants.begin(), m_recipe->variants.end(),
                         [&test](const CalibrationVariant &variant) { return variant.id == test.variant; }))
            return refuse_name(member(path, "variant"), calibration_token(test.variant));
        test.build = string_member(&json, "build");
        if (find(json, "build") != nullptr && !one_of(test.build, BUILDS))
            return refuse_name(member(path, "build"), calibration_token(test.build));

        // A parameter's value as if typed: a number into a field, an option into a choice
        const Json &params = *find(json, "params");
        const std::string params_path = member(path, "params");
        for (auto it = params.begin(); it != params.end(); ++it)
        {
            const std::string &id = it.key();
            const CalibrationParam *param = param_of(id);
            if (it.value().is_number())
            {
                // The fields the engine makes: Max flow and Min flow, and the Rotation of every test
                const bool generated = id == "flow_limit" || id == "flow_floor" || id == "rotation";
                if (!generated && (param == nullptr || param->type == CalibrationParamType::Choice ||
                                   param->type == CalibrationParamType::Hidden))
                    return refuse_name(params_path, calibration_token(id));
                test.params.emplace_back(id, it.value().get<double>());
                continue;
            }
            if (param == nullptr || param->type != CalibrationParamType::Choice)
                return refuse_name(params_path, calibration_token(id));
            const std::string &option = text_of(it.value());
            if (std::none_of(param->options.begin(), param->options.end(),
                             [&option](const CalibrationOption &o) { return o.id == option; }))
                return refuse_name(member(params_path, id), calibration_token(option));
            test.choices.emplace_back(id, option);
        }
        return expect(*find(json, "expect"), member(path, "expect"), test);
    }

    static std::vector<double> numbers_of(const Json &list)
    {
        std::vector<double> numbers;
        for (const Json &value : list)
            numbers.push_back(value.get<double>());
        return numbers;
    }

    static std::vector<std::string> texts_of(const Json &list)
    {
        std::vector<std::string> texts;
        for (const Json &value : list)
            texts.push_back(text_of(value));
        return texts;
    }

    bool expect(const Json &json, const std::string &path, CalibrationSelfTest &test)
    {
        if (const Json *count = find(json, "count"))
            test.count = static_cast<int>(count->get<double>());
        if (const Json *values = find(json, "values"))
            test.values = numbers_of(*values);
        if (const Json *starts = find(json, "starts_mm"))
            test.starts_mm = numbers_of(*starts);
        if (const Json *shown = find(json, "shown"))
            test.shown = texts_of(*shown);
        if (const Json *fields = find(json, "fields"))
            test.fields = texts_of(*fields);
        if (const Json *options = find(json, "options"))
            for (auto it = options->begin(); it != options->end(); ++it)
            {
                const CalibrationParam *param = param_of(it.key());
                if (param == nullptr || param->type != CalibrationParamType::Choice)
                    return refuse_name(member(path, "options"), calibration_token(it.key()));
                test.options.emplace_back(it.key(), texts_of(it.value()));
            }
        if (const Json *at_height = find(json, "at_height"))
            for (const Json &pair : *at_height)
                test.at_height.emplace_back(pair[0].get<double>(), text_of(pair[1]));
        if (const Json *at_band = find(json, "at_band"))
            for (const Json &pair : *at_band)
                test.at_band.emplace_back(static_cast<int>(pair[0].get<double>()), text_of(pair[1]));
        if (const Json *read = find(json, "read"))
            for (const Json &pair : *read)
                test.read.emplace_back(pair[0].get<double>(), pair[1].get<double>());
        if (const Json *hidden = find(json, "hidden"))
            for (auto it = hidden->begin(); it != hidden->end(); ++it)
            {
                const CalibrationParam *param = param_of(it.key());
                if (param == nullptr || param->type != CalibrationParamType::Hidden)
                    return refuse_name(member(path, "hidden"), calibration_token(it.key()));
                test.hidden.emplace_back(it.key(), it.value().get<double>());
            }
        if (const Json *fastest = find(json, "fastest_flow"))
            test.fastest_flow = fastest->get<double>();
        if (const Json *limit = find(json, "flow_limit"))
            test.flow_limit = limit->get<double>();
        if (const Json *warnings = find(json, "warnings"))
        {
            // The codes a test warns with, in the order the recipe expects them: each one a warning the test may give
            std::vector<std::string> codes = texts_of(*warnings);
            for (size_t j = 0; j < codes.size(); ++j)
                if (!calibration_is_warning(codes[j]))
                    return refuse_name(item(member(path, "warnings"), j), calibration_token(codes[j]));
            test.warnings = std::move(codes);
        }
        test.refused = string_member(&json, "refused");
        return true;
    }
};

} // namespace

const char *calibration_axis_token(CalibrationAxis axis)
{
    switch (axis)
    {
    case CalibrationAxis::Height:
        return "height";
    case CalibrationAxis::Copy:
        return "copy";
    case CalibrationAxis::Cell:
        return "cell";
    }
    return "height";
}

bool calibration_action_listed(std::string_view action)
{
    return action_entry(action) != nullptr;
}

bool calibration_moves_wall_off_seam_line(std::string_view key)
{
    return key == "xy_size_compensation" || key == "resolution";
}

const std::string &CalibrationRecipe::translated(const std::string &english, const std::string &language) const
{
    if (language.empty())
        return english;
    const auto strings = translations.find(language);
    if (strings == translations.end())
        return english;
    const auto translation = strings->second.find(english);
    return translation == strings->second.end() || translation->second.empty() ? english : translation->second;
}

const CalibrationMesh *CalibrationRecipe::mesh(const std::string &name) const
{
    for (const CalibrationMesh &held : meshes)
        if (held.name == name)
            return &held;
    return nullptr;
}

CalibrationRecipeResult parse_calibration_recipe(std::string_view json, const CalibrationSupported &supported)
{
    CalibrationRecipeResult result;
    Json root;
    std::string duplicate;
    switch (read_json(json, root, duplicate))
    {
    case JsonRead::Read:
        break;
    case JsonRead::TooDeep:
        result.refused = CalibrationCause{CalibrationCode::recipe_malformed, {"depth", "-"}};
        return result;
    case JsonRead::NotJson:
        result.refused = CalibrationCause{CalibrationCode::recipe_malformed, {"json", "-"}};
        return result;
    case JsonRead::Duplicate:
        result.refused = CalibrationCause{CalibrationCode::recipe_malformed, {"duplicate_member", duplicate}};
        return result;
    }
    try
    {
        return RecipeReader(root, supported).read();
    }
    catch (const Json::exception &)
    {
        // Every member is tested for its JSON kind before it is read, so a value of another kind is refused here
        result.refused = CalibrationCause{CalibrationCode::recipe_malformed, {"type", "-"}};
        return result;
    }
}

std::vector<CalibrationRecipeInForce> calibration_in_force_copies(const CalibrationRecipe &recipe)
{
    return in_force_copies(recipe);
}

const std::vector<std::string> &calibration_extruder_keys()
{
    static const std::vector<std::string> keys = {"extruder",
                                                  "perimeter_extruder",
                                                  "infill_extruder",
                                                  "solid_infill_extruder",
                                                  "interlocking_perimeter_extruder",
                                                  "support_material_extruder",
                                                  "support_material_interface_extruder",
                                                  "color_mixing_base_extruder"};
    return keys;
}

} // namespace Luminary
