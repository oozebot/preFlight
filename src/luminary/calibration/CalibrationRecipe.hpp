///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "CalibrationExpr.hpp"
#include "luminary/geometry/primitives/Point.hpp"

#include "admesh/stl.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

enum GCodeFlavor : unsigned char;

// A number of a recipe: a literal, or an expression. For a literal, text is empty and expr is
// null. For an expression, text is what the recipe wrote and expr is its parsed form, which is
// never null in a recipe the reader returned.
struct CalibrationNumber
{
    double literal = 0.;
    std::string text;
    CalibrationExprPtr expr;
    bool is_expression() const { return !text.empty(); }
};

enum class CalibrationCategory
{
    Filament,
    Print,
    Printer
};
enum class CalibrationParamType
{
    Integer,
    Number,
    Choice,
    Boolean,
    Hidden
};
enum class CalibrationBodyKind
{
    Model,
    Tower,
    Chips,
    Paths
};
enum class CalibrationTowerShape
{
    Box,
    Column
};
enum class CalibrationAxis
{
    Height,
    Copy,
    Cell
};
enum class CalibrationVaryKind
{
    Setting,
    Action,
    State,
    ByFlavor,
    Flow
};
enum class CalibrationOverrideKind
{
    Switch,
    Number,
    Percent,
    Choice,
    Expression
};
enum class CalibrationFace
{
    PlusX,
    MinusX,
    PlusY,
    MinusY,
    PlusZ,
    MinusZ
};
enum class CalibrationLabelMode
{
    Engrave,
    Raise,
    Drawn
};
enum class CalibrationReadKind
{
    Pick,
    Height,
    Band
};

// The axis as a recipe spells it and as a cause carries it: "height", "copy" or "cell".
const char *calibration_axis_token(CalibrationAxis axis);

// True when the action is on the list of actions a recipe may use.
bool calibration_action_listed(std::string_view action);

struct CalibrationModelCredit // model_credit
{
    std::string title, author, source, license;
    std::string changes;     // empty when absent
    std::string source_part; // empty when absent
};

struct CalibrationOption // an entry of a parameter's options
{
    std::string id, label;
};

struct CalibrationParam // an entry of params
{
    std::string id;
    CalibrationParamType type = CalibrationParamType::Number; // Hidden: `hidden` is true
    std::string label;                                        // empty on a hidden parameter
    std::string unit;                                         // empty when absent
    std::string bind;                                         // a setting key; empty when absent
    std::optional<CalibrationNumber> default_value;           // absent on a choice parameter; 1 or 0 on a boolean
    std::string default_option;                               // a choice parameter's default
    std::optional<CalibrationNumber> min, max;
    std::optional<double> step;
    std::vector<CalibrationOption> options; // a choice parameter's
};

struct CalibrationVariant // an entry of variants
{
    std::string id, label;
    std::vector<std::pair<std::string, double>> set; // parameter id to value, as written
};

struct CalibrationBody // body
{
    CalibrationBodyKind kind = CalibrationBodyKind::Tower;
    std::string object, base, per_band;                       // model; empty when absent
    CalibrationTowerShape shape = CalibrationTowerShape::Box; // tower
    Vec3d size_mm = Vec3d::Zero();                            // box: x and y; chips: x, y and z
    double diameter_mm = 0.;                                  // column
    int sides = 0;                                            // column
    double gap_mm = 0.;                                       // chips
    std::string pattern;                                      // paths
    std::map<std::string, CalibrationNumber> pattern_fields;  // paths: the pattern's fields, each a literal
    // mm, from the middle of the body's box at the size its file gives it: the spots of the outline its seam lines run
    // up, at most one for each loop; empty where the body has none
    std::vector<Vec2d> seams;
    bool leans = false; // model: the body leans in places, and the check leaves out the place its leaning faces pass
};

struct CalibrationValues // values: {start, step, count} or {list}
{
    bool is_list = false;
    CalibrationNumber start, step, count; // not used when is_list
    std::vector<CalibrationNumber> list;
};

struct CalibrationDisplay // display
{
    std::string format;                    // ".0f" to ".6f"
    std::optional<CalibrationNumber> expr; // an expression of `value`
    std::string unit;                      // empty when absent
};

// One argument of an action: a number, or a name (a parameter's id, or "value").
struct CalibrationArg
{
    std::string name; // the argument's name in the command table
    double number = 0.;
    std::string ref; // empty when the argument is `number`
};

struct CalibrationVary // a sweep's vary; also the form of a by_flavor entry
{
    CalibrationVaryKind kind = CalibrationVaryKind::Setting;
    std::string name;                 // the setting key, the action, the state, or wall for a flow; empty for ByFlavor
    std::vector<CalibrationArg> args; // an action's, in the order written
};

struct CalibrationRequirement // an entry of requires
{
    std::string name;        // "machine_limit_at_least"
    std::string limit;       // the limit's neutral name
    CalibrationNumber value; // what the limit must reach
};

struct CalibrationFlavorEntry // an entry of by_flavor
{
    std::vector<std::string> flavors; // the setting's own names
    std::string build;                // empty when absent
    CalibrationVary vary;             // never ByFlavor
    std::optional<CalibrationValues> values;
    std::optional<CalibrationDisplay> display;
    std::vector<CalibrationRequirement> requirements;
};

struct CalibrationSweepSpec // the one entry of sweeps[]
{
    CalibrationAxis axis = CalibrationAxis::Height;
    CalibrationVary vary;
    std::vector<CalibrationFlavorEntry> by_flavor; // filled when vary.kind is ByFlavor
    std::optional<CalibrationValues> values;       // absent only when every entry brings its own
    std::optional<CalibrationDisplay> display;     // the same
    double band_mm = 0.;                           // a sweep by height
    double skip_mm = 0.;
    std::optional<CalibrationNumber> base;
    std::optional<CalibrationNumber> first_layer; // an action swept by height: the value on the object's first layer
    std::optional<CalibrationNumber> band_height; // a sweep by height: the height in mm one band is to have, where the
                                                  // recipe gives it apart from band_mm
};

struct CalibrationOverride // one entry of overrides
{
    std::string key;
    CalibrationOverrideKind kind = CalibrationOverrideKind::Number;
    bool on = false;        // Switch
    double number = 0.;     // Number: the literal. Percent: the percentage
    std::string choice;     // Choice: the setting's own name of the value
    CalibrationNumber expr; // Expression
};

struct CalibrationPrintOverrideSpec // one entry of print_overrides
{
    std::string key;
    double value = 0.; // a switch is 0 or 1
};

struct CalibrationHoldAction // an entry of hold_actions
{
    std::string action;
    std::vector<CalibrationArg> args;
};

struct CalibrationAnchor // labels.anchor
{
    std::string object;
    CalibrationFace face = CalibrationFace::MinusY;
    Vec3d at = Vec3d::Zero();
    std::optional<double> pitch_mm;
};

struct CalibrationLabels // labels
{
    std::optional<CalibrationAnchor> anchor;
    double height_mm = 0.;
    double depth_mm = 0.;                                      // 0 on a drawn body
    CalibrationLabelMode mode = CalibrationLabelMode::Engrave; // Drawn: on a paths body
    int every = 1;
};

struct CalibrationRead // read
{
    CalibrationReadKind kind = CalibrationReadKind::Pick;
    std::optional<CalibrationNumber> expr; // an expression of `value`
    bool belongs_in_firmware = false;
    std::vector<std::string> belongs_in; // the result setting, then its switch; empty when absent
    std::vector<std::string> text;
};

struct CalibrationSelfTest // an entry of selftest
{
    std::string name, fixture;
    std::string variant, build;                               // empty when absent
    std::vector<std::pair<std::string, double>> params;       // numbers, as if typed
    std::vector<std::pair<std::string, std::string>> choices; // a choice parameter's option id
    std::optional<int> count;
    std::optional<std::vector<double>> values, starts_mm;
    std::optional<std::vector<std::string>> shown, fields;
    std::vector<std::pair<std::string, std::vector<std::string>>> options;
    std::vector<std::pair<double, std::string>> at_height;
    std::vector<std::pair<int, std::string>> at_band;
    std::vector<std::pair<double, double>> read;
    std::vector<std::pair<std::string, double>> hidden;
    std::optional<double> fastest_flow, flow_limit;
    std::optional<std::vector<std::string>> warnings; // its warning codes, in order; not compared when absent
    std::string refused;                              // empty when the test must be valid
};

// The language, as the catalog folders spell it; then the English string; then its translation.
using CalibrationTranslations = std::map<std::string, std::map<std::string, std::string>>;

// The seam paint of one triangle of a mesh: the triangle's number in the mesh, and its paint as a project's model
// part spells it on the triangle
struct CalibrationPaintedTriangle
{
    int triangle = 0;
    std::string paint;
};

// A mesh of the model part that the recipe refers to.
struct CalibrationMesh
{
    std::string name;
    indexed_triangle_set mesh;    // in millimeters, as the model part stores it
    Vec3d lowest = Vec3d::Zero(); // its box, from the vertices as stored
    Vec3d highest = Vec3d::Zero();
    std::vector<CalibrationPaintedTriangle> seam_paint; // by rising triangle; empty where the file paints no seam on it
};

struct CalibrationRecipe;
// A copy of a file's recipe for one by_flavor entry, with the entry's sweep and only the parameters the entry reads
struct CalibrationRecipeInForce
{
    std::vector<GCodeFlavor> flavors;
    std::string build; // empty: every build of these flavors
    std::shared_ptr<const CalibrationRecipe> recipe;
};

struct CalibrationRecipe
{
    int schema = 1;
    std::string id, version;
    // object: the number of the file's object in its test's submenu, 1 where the file has none
    int object_number = 1;
    std::string title, summary, author, license;
    CalibrationCategory category = CalibrationCategory::Print;
    std::optional<CalibrationModelCredit> model_credit;
    std::vector<CalibrationParam> params;
    std::vector<CalibrationVariant> variants;
    CalibrationBody body;
    CalibrationSweepSpec sweep;
    std::vector<CalibrationOverride> overrides; // in the order written
    std::vector<CalibrationPrintOverrideSpec> print_overrides;
    std::vector<CalibrationHoldAction> hold_actions;
    std::vector<CalibrationRequirement> requirements;
    std::optional<CalibrationLabels> labels;
    bool marks = false; // marks: a ridge at the start of each band, all the way around the body
    bool sized = false; // sized: the body's X and Y are worked out from the speed and the acceleration of its walls
    CalibrationRead read;
    std::vector<std::string> instructions;
    std::string image; // unused in the first release
    std::vector<CalibrationSelfTest> selftest;
    CalibrationTranslations translations; // from the translation parts
    std::vector<CalibrationMesh> meshes;  // from the model part: the meshes that body and labels.anchor refer to
    // made at load, one for each by_flavor entry; empty for a plain sweep
    std::vector<CalibrationRecipeInForce> in_force;
    // made at load: true on a copy that in_force holds, false on a file's own recipe
    bool in_force_copy = false;
    // The mesh of that name, or null.
    const CalibrationMesh *mesh(const std::string &name) const;

    // The translation of one of this recipe's English strings in a language, or the string itself.
    const std::string &translated(const std::string &english, const std::string &language) const;
};

} // namespace Luminary
