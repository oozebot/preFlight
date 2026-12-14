///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationOutline.hpp"
#include "CalibrationRidges.hpp"
#include "CalibrationRows.hpp"
#include "CalibrationSchedule.hpp"
#include "CalibrationSeamLine.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/gizmo/emboss/Emboss.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/model/schema/emboss/TextConfiguration.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <boost/filesystem.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

// The font the application ships, under the resources folder
constexpr const char *NUMBER_FONT = "/fonts/NotoSans-Regular.ttf";
// Every digit a number can contain; the tallest of them sets the one scale for every number
constexpr const char *ALL_DIGITS = "0123456789";
// An engraved number's cutting volume reaches this far out past the face, so that the two share no surface
constexpr double NUMBER_PROUD_MM = 0.05;
// A raised number's base lies this far inside its face, so that the two share no surface
constexpr double NUMBER_SUNK_MM = 0.05;
// The last height range ends this far above the body's top, so that every layer falls inside it
constexpr double RANGE_ABOVE_TOP_MM = 1.;
// The keys the engine writes on one fixed mesh over a base, its two bottom keys, Ensure vertical shell thickness,
// Serpentine and ironing, each with the field a recipe that names it is refused at
struct BaseEngineKey
{
    const char *key;
    const char *field;
};
constexpr BaseEngineKey BASE_ENGINE_KEYS[] = {{"bottom_solid_layers", "overrides.bottom_solid_layers"},
                                              {"bottom_solid_min_thickness", "overrides.bottom_solid_min_thickness"},
                                              {"ensure_vertical_shell_thickness",
                                               "overrides.ensure_vertical_shell_thickness"},
                                              {"serpentine_enabled", "overrides.serpentine_enabled"},
                                              {"ironing", "overrides.ironing"}};

// The codes for which nothing is built and the objects the model has stay. recipe_malformed reaches the builder only
// as the resolver's refusal of a body's seam spots: the reader's refusals of that code stop the file at load.
constexpr std::string_view STOPS_BUILD[] = {
    CalibrationCode::not_in_this_build,   CalibrationCode::unknown_parameter,
    CalibrationCode::value_not_a_number,  CalibrationCode::value_out_of_bounds,
    CalibrationCode::result_not_finite,   CalibrationCode::too_many_values,
    CalibrationCode::key_not_sweepable,   CalibrationCode::extruder_not_present,
    CalibrationCode::font_unreadable,     CalibrationCode::pattern_not_drawable,
    CalibrationCode::state_out_of_bounds, CalibrationCode::retraction_length_not_set,
    CalibrationCode::recipe_malformed};

bool stops_build(const std::vector<CalibrationCause> &causes)
{
    for (const CalibrationCause &cause : causes)
        for (const std::string_view code : STOPS_BUILD)
            if (code == cause.code)
                return true;
    return false;
}

// The one site of the guard counter: the builder refusing what the resolver should have refused, and an update
// given no recipe
void raise_guard()
{
    DBG_COUNT_LOAD("CAL_BUILDER_GUARD");
}

// The builder's refusal of what the resolver should have refused, by the field at fault
CalibrationCause guard_refusal(std::string field)
{
    raise_guard();
    return CalibrationCause{CalibrationCode::not_in_this_build, {std::move(field)}};
}

// True for an action whose entry in the list of actions is coded, so that a file may sweep or hold it
bool action_coded(std::string_view action)
{
    for (const CalibrationActionDef &entry : calibration_actions())
        if (action == entry.name)
            return entry.coded;
    return false;
}

// True for a state the table of states has a row of, so that a file may sweep it
bool state_in_table(std::string_view state)
{
    for (const CalibrationStateRow &row : calibration_states())
        if (state == row.name)
            return true;
    return false;
}

// The field of a mechanism this builder does not make, as the resolver calls it and in the order of the resolver's
// list; null for a box tower or a stack of one mesh, swept by height as a setting or as an action whose entry is
// coded, with numbers engraved on any face but the bottom, for such a stack on a base mesh where an action is swept
// with a first layer, for a box tower, a column tower, one fixed mesh or a stack of one mesh with ridges and no numbers
// swept by height, for a column tower with no numbers swept by height, for a drawn body that sweeps the pressure
// advance by cell, with drawn numbers, for one fixed mesh swept by copy as a setting, with a number on every copy,
// for a flow test whose every band has its bead, and for a state the table has, swept by height, on one fixed mesh
// with ridges that may stand on a base mesh. Each check reads both the recipe and the resolved test, so nothing is
// built when the two disagree.
const char *unbuilt_field(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    const CalibrationBody &body = recipe.body;
    const CalibrationSweepSpec &sweep = recipe.sweep;
    const bool drawn = body.kind == CalibrationBodyKind::Paths;
    const bool action = sweep.vary.kind == CalibrationVaryKind::Action || resolved.sweep == CalibrationSweep::Action;
    if (action && !(action_coded(sweep.vary.name) && action_coded(resolved.swept)))
        return "sweeps[0].vary.action";
    // The pressure advance is built as a sweep by cell and as a sweep by height, and every other action only as a sweep
    // by height
    constexpr const char *PRESSURE_ADVANCE = "pressure_advance";
    const bool by_cell = sweep.axis == CalibrationAxis::Cell && resolved.sweep == CalibrationSweep::Cells;
    const bool by_height = sweep.axis == CalibrationAxis::Height && resolved.sweep != CalibrationSweep::Cells;
    const bool pressure_advance = sweep.vary.name == PRESSURE_ADVANCE || resolved.swept == PRESSURE_ADVANCE;
    const bool other_action = sweep.vary.name != PRESSURE_ADVANCE || resolved.swept != PRESSURE_ADVANCE;
    if (action && ((pressure_advance && !by_cell && !by_height) || (other_action && !by_height)))
        return "sweeps[0].vary.action";
    // A flow test is built where both the recipe and the resolved test say so, each band with the bead its range
    // carries
    const bool flow_test = resolved.sweep == CalibrationSweep::FlowByHeight;
    if (flow_test != (sweep.vary.kind == CalibrationVaryKind::Flow))
        return "sweeps[0].vary.flow";
    const auto positive = [](double x)
    {
        return std::isfinite(x) && x > 0.;
    };
    if (flow_test &&
        std::any_of(resolved.bands.begin(), resolved.bands.end(), [&positive](const CalibrationBand &band)
                    { return !positive(band.width) || !positive(band.layer_height) || !positive(band.speed); }))
        return "sweeps[0].vary.flow";
    // A sweep by height with ridges, in the recipe or in the resolved test, lays its bands on the profile's own layers
    // from the top of the first layer and is read by count. The pressure advance is written before the first layer
    // change line, so it takes the same fields with ridges or without.
    const bool pressure_advance_by_height = action && pressure_advance && by_height;
    const bool marked = recipe.marks || !resolved.marks.empty();
    const bool laid_on_layers = marked && by_height;
    const auto names = [&recipe, &resolved](std::string_view key)
    {
        return std::any_of(recipe.overrides.begin(), recipe.overrides.end(),
                           [key](const CalibrationOverride &entry) { return entry.key == key; }) ||
               std::any_of(resolved.overrides.begin(), resolved.overrides.end(),
                           [key](const CalibrationObjectOverride &entry) { return entry.key == key; });
    };
    if (laid_on_layers || pressure_advance_by_height)
    {
        if (sweep.base || (resolved.base && !resolved.bands_from_second_layer))
            return "sweeps[0].base";
        if (sweep.first_layer)
            return "sweeps[0].first_layer";
        // A stack is built where ridges lay its bands on layers, and not for a flow test, whose bands each have a layer
        // height of their own
        if (!body.per_band.empty() && (!laid_on_layers || flow_test))
            return "body.per_band";
        if (recipe.labels)
            return "labels";
        // A skip is the height of a base mesh, which the base's own row below holds to the bodies it is built under
        if (sweep.skip_mm > 0. && body.base.empty())
            return "sweeps[0].skip_mm";
        if (names("layer_height"))
            return "overrides.layer_height";
        if (recipe.read.kind != CalibrationReadKind::Band || !recipe.marks)
            return "read.kind";
    }
    // A test read by count is read by its ridges
    if (recipe.read.kind == CalibrationReadKind::Band && !recipe.marks)
        return "read.kind";
    // One fixed mesh, on a base or on none
    const bool fixed_mesh = body.kind == CalibrationBodyKind::Model && !body.object.empty() && body.per_band.empty();
    const bool stack = body.kind == CalibrationBodyKind::Model && !body.per_band.empty();
    // Ridges are built on a tower, one fixed mesh or a stack of one mesh swept by height, one for each band, and the
    // engine alone sets Enable dynamic overhang speeds beside them
    if (marked)
    {
        if (!by_height || (body.kind != CalibrationBodyKind::Tower && !fixed_mesh && !stack))
            return "marks";
        if (std::any_of(recipe.overrides.begin(), recipe.overrides.end(),
                        [](const CalibrationOverride &entry) { return entry.key == "enable_dynamic_overhang_speeds"; }))
            return "overrides.enable_dynamic_overhang_speeds";
        if (!recipe.marks || resolved.marks.size() != resolved.bands.size() || !(resolved.mark_out > 0.))
            return "marks";
    }
    // A band's height apart from band_mm, and the layers of a band, are built where ridges lay the bands on layers
    if ((sweep.band_height || resolved.band_layers != 0) && !laid_on_layers)
        return "sweeps[0].band_height";
    const bool by_copy = sweep.axis == CalibrationAxis::Copy || resolved.sweep == CalibrationSweep::SettingByCopy;
    // A fixed mesh is built swept by copy, and with ridges swept by height, stretched to the bands' height
    if (!body.object.empty() && !by_copy && !(laid_on_layers && fixed_mesh))
        return "body.object";
    // A sweep by copy is built where it varies a setting of one fixed mesh, in the recipe and in the resolved test
    if (by_copy && (sweep.axis != CalibrationAxis::Copy || resolved.sweep != CalibrationSweep::SettingByCopy ||
                    sweep.vary.kind != CalibrationVaryKind::Setting || !fixed_mesh))
        return "sweeps[0].axis";
    // Nothing stands outside the copies, and every copy carries its number, so that it can be told from its neighbour
    // after a move
    if (by_copy && (sweep.base || resolved.base))
        return "sweeps[0].base";
    if (by_copy && !recipe.labels)
        return "labels";
    if (by_copy && recipe.labels->every > 1)
        return "labels.every";
    // A drawn body has drawn numbers, a raised number stands on the top face of one fixed mesh, and every other number
    // is engraved. A number on the bottom face is engraved into one fixed mesh only: on a stack, every band's number
    // above the first would be cut into the joint between two bands, inside the body.
    if (recipe.labels)
    {
        const CalibrationLabels &labels = *recipe.labels;
        const bool on_top = fixed_mesh && labels.anchor && labels.anchor->face == CalibrationFace::PlusZ;
        const bool on_bottom = labels.anchor && labels.anchor->face == CalibrationFace::MinusZ;
        const bool built = drawn ? labels.mode == CalibrationLabelMode::Drawn
                                 : labels.mode == CalibrationLabelMode::Engrave ||
                                       (labels.mode == CalibrationLabelMode::Raise && on_top);
        if (!built || (on_bottom && !fixed_mesh))
            return "labels.mode";
    }
    // A state is built where the recipe and the resolved test both sweep the same state and the table has its row
    const bool state = sweep.vary.kind == CalibrationVaryKind::State || resolved.sweep == CalibrationSweep::State;
    if (state && (sweep.vary.kind != CalibrationVaryKind::State || resolved.sweep != CalibrationSweep::State ||
                  sweep.vary.name != resolved.swept || !state_in_table(sweep.vary.name)))
        return "sweeps[0].vary.state";
    // A column tower is built with no numbers: numbers with no anchor are engraved on a box's front face, and a column
    // may have a corner there
    if (body.kind == CalibrationBodyKind::Tower && body.shape != CalibrationTowerShape::Box && recipe.labels)
        return "labels";
    // The size is one scale of one body, a tower or one fixed mesh swept by height, with no numbers
    if (recipe.sized && (!by_height || (body.kind != CalibrationBodyKind::Tower && !fixed_mesh) || recipe.labels))
        return "sized";
    if (sweep.vary.kind == CalibrationVaryKind::ByFlavor)
        return "sweeps[0].vary.by_flavor";
    // A held action whose entry is not coded. A hold of a coded action is refused by the resolver alone.
    if (std::any_of(recipe.hold_actions.begin(), recipe.hold_actions.end(),
                    [](const CalibrationHoldAction &hold) { return !action_coded(hold.action); }))
        return "hold_actions";
    if (recipe.labels && recipe.labels->anchor && recipe.labels->anchor->pitch_mm)
        return "labels.anchor.pitch_mm";
    if (body.kind == CalibrationBodyKind::Chips)
        return "body.kind";
    // A base mesh is built under a stack only for an action swept with a first layer, and under one fixed mesh only for
    // a state laid on layers by height, in the recipe and in the resolved test
    const bool stack_on_base = sweep.vary.kind == CalibrationVaryKind::Action && sweep.first_layer &&
                               resolved.bands_from_second_layer;
    const bool state_on_base = fixed_mesh && laid_on_layers && state && resolved.bands_from_second_layer;
    if (!body.base.empty() && !stack_on_base && !state_on_base)
        return "body.base";
    // The engine writes the bottom of one fixed mesh on a base and turns Ensure vertical shell thickness, Serpentine and
    // ironing off there, so the recipe names none of the five keys
    if (!body.base.empty() && fixed_mesh)
        for (const BaseEngineKey &bottom : BASE_ENGINE_KEYS)
            if (std::any_of(recipe.overrides.begin(), recipe.overrides.end(),
                            [&bottom](const CalibrationOverride &entry) { return entry.key == bottom.key; }))
                return bottom.field;
    // Only a drawn body may be swept by cell, in the recipe and in the resolved test, and only a drawn body may have a
    // pattern; a drawn body must have both
    if (drawn != (sweep.axis == CalibrationAxis::Cell) || drawn != (resolved.sweep == CalibrationSweep::Cells))
        return "sweeps[0].axis";
    if (drawn != resolved.drawn.has_value())
        return "body.kind";
    // A model body is built where it stacks one mesh or is one fixed mesh
    if (!drawn && body.kind != CalibrationBodyKind::Tower &&
        (body.kind != CalibrationBodyKind::Model || (body.per_band.empty() && body.object.empty())))
        return "body.kind";
    return nullptr;
}

// A setting swept by height or by copy, whose value each object carries; an action's is written into the G-code
bool setting_sweep(const CalibrationResolved &resolved)
{
    return resolved.sweep == CalibrationSweep::SettingByHeight || resolved.sweep == CalibrationSweep::SettingByCopy;
}

// The swept value as an option of the swept key's own type; null for a key whose type takes no number
std::unique_ptr<ConfigOption> swept_option(const std::string &key, double value)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    if (def != nullptr && !def->nullable)
        switch (def->type)
        {
        case coFloat:
            return std::make_unique<ConfigOptionFloat>(value);
        case coPercent:
            return std::make_unique<ConfigOptionPercent>(value);
        case coFloatOrPercent:
            return std::make_unique<ConfigOptionFloatOrPercent>(value, false);
        case coInt:
            return std::make_unique<ConfigOptionInt>(int(std::lround(value)));
        case coBool:
            return std::make_unique<ConfigOptionBool>(value != 0.);
        default:
            break;
        }
    return nullptr;
}

// Writes every override the resolver wrote, then the test's extruder counted from 1. Each entry is read into an
// option of its key's own type, with no legacy reading of the key or of the value, and read back. Returns the key of
// the first entry that cannot be written or does not read back as written, or nothing.
std::optional<std::string> write_overrides(const CalibrationResolved &resolved, DynamicPrintConfig &config)
{
    for (const CalibrationObjectOverride &entry : resolved.overrides)
    {
        const ConfigOptionDef *def = print_config_def.get(entry.key);
        // A shortcut is stored as the keys it refers to, not as written
        if (def == nullptr || !def->shortcut.empty())
            return entry.key;
        bool held = false;
        try
        {
            std::unique_ptr<ConfigOption> option(def->create_default_option());
            if (option->deserialize(entry.value))
            {
                config.set_key_value(entry.key, option.release());
                held = config.option(entry.key)->serialize() == entry.value;
            }
        }
        catch (const std::exception &)
        {
            // Some values an option cannot store throw an exception, among them "nil" for a key that does not allow nil
            held = false;
        }
        if (!held)
            return entry.key;
    }
    config.set_key_value("extruder", new ConfigOptionInt(resolved.extruder + 1));
    return std::nullopt;
}

// The [CALSTACK] line of a stack with ridges the guard refuses, every count at 0 and its reason last, and its count
void log_stack_refused(double mesh_mm, const char *why)
{
    DBG_COUNT_LOAD("CAL_STACK_NOT_LAID");
    dbg_log(DBG_PERIMETERS, 0., "CALSTACK", "copies=0 mesh=%s first=0;0 last=0;0 stretch=0;0;0 triangles=0 ms=0 why=%s",
            calibration_number_token(mesh_mm).c_str(), why);
}

// Checks, in this order and before anything is made, for what the resolver should already have refused: a mechanism
// this builder does not make, a drawn body whose pattern is refused or has no paths, a column of fewer than three sides
// or with no diameter, a stack, a base or a fixed mesh whose mesh is not in the recipe, a fixed mesh with ridges that
// has no height to stretch, a number anchored on any object but the body's own, a test with no bands, a stack with
// ridges whose mesh has no height or whose bands give no span for each copy, a fixed mesh on a base with no height or
// under a first band that does not start between the bed and the body's top, a layout whose columns are under 1 or
// above the number of bands, a setting swept by a key whose value is not a number or swept by cell, a copy whose value
// is to start on the second layer on a key no height range can carry, and an override that does not read back as
// written. Writes the object's configuration while it tests the overrides. Returns the field at fault, or nothing.
std::optional<std::string> guard_field(const CalibrationRecipe &recipe, const CalibrationResolved &resolved,
                                       DynamicPrintConfig &config)
{
    if (const char *field = unbuilt_field(recipe, resolved); field != nullptr)
        return std::string(field);
    // After unbuilt_field only a drawn body has a pattern, and the generator runs once per build
    if (resolved.drawn)
    {
        const DrawnPattern pattern = drawn_pattern(*resolved.drawn);
        if (pattern.refused != DrawnRefusal::None || pattern.paths.empty())
            return std::string("body.pattern");
    }
    // A column has the corners and the diameter the reader requires
    if (recipe.body.kind == CalibrationBodyKind::Tower && recipe.body.shape == CalibrationTowerShape::Column)
    {
        if (recipe.body.sides < 3)
            return std::string("body.sides");
        if (!(recipe.body.diameter_mm > 0.))
            return std::string("body.diameter_mm");
    }
    const std::string &stacked = recipe.body.per_band;
    if (!stacked.empty() && recipe.mesh(stacked) == nullptr)
        return std::string("body.per_band");
    if (!recipe.body.base.empty() && recipe.mesh(recipe.body.base) == nullptr)
        return std::string("body.base");
    const std::string &fixed = recipe.body.object;
    if (!fixed.empty() && recipe.mesh(fixed) == nullptr)
        return std::string("body.object");
    // A fixed mesh with ridges is stretched to the bands' height from its own
    if (const CalibrationMesh *mesh = fixed.empty() ? nullptr : recipe.mesh(fixed);
        mesh != nullptr && !resolved.marks.empty() && !(mesh->highest.z() > mesh->lowest.z()))
        return std::string("body.object");
    // The body's own mesh: the stacked one or the fixed one; a generated body has none
    const std::string &own = stacked.empty() ? fixed : stacked;
    if (recipe.labels && recipe.labels->anchor && (own.empty() || recipe.labels->anchor->object != own))
        return std::string("labels.anchor.object");
    if (resolved.bands.empty())
        return std::string("sweeps[0].values");
    // A stack with ridges lays copy k on the span calibration_stack_spans gives it, stretched from its mesh's height:
    // a mesh with a height, and one span for each band, so that the build never reads past the spans
    if (const CalibrationMesh *band = stacked.empty() ? nullptr : recipe.mesh(stacked);
        band != nullptr && !resolved.marks.empty())
    {
        const double mesh_mm = band->highest.z() - band->lowest.z();
        const char *why = nullptr;
        if (!(mesh_mm > 0.))
            why = "no_height";
        else if (const std::vector<CalibrationSpan> spans = calibration_stack_spans(resolved.bands,
                                                                                    resolved.body_size.z());
                 spans.empty())
            why = "no_spans";
        else if (spans.size() != resolved.bands.size())
            why = "count";
        if (why != nullptr)
        {
            log_stack_refused(mesh_mm, why);
            return std::string("body.per_band");
        }
    }
    // A fixed mesh on a base stands on the first band's lower bound, which the base is laid up to from the bed: a base
    // with a height, and a first band that starts above the bed and below the body's top
    const CalibrationMesh *base = recipe.body.base.empty() ? nullptr : recipe.mesh(recipe.body.base);
    if (!fixed.empty() && base != nullptr)
    {
        const double base_top = resolved.bands.front().lower_mm;
        if (!(base->highest.z() > base->lowest.z()) || !(base_top > 0.) || !(base_top < resolved.body_size.z()))
            return std::string("body.base");
    }
    // Tested after the bands, so that a test with no band is refused for that and not for its columns
    const int columns = resolved.layout.columns;
    if (columns < 1 || size_t(columns) > resolved.bands.size())
        return std::string("sweeps[0].axis");
    // A setting cannot be swept by cell, because all the cells are paths of one object
    const bool setting_by_cell = recipe.sweep.vary.kind == CalibrationVaryKind::Setting &&
                                 (recipe.sweep.axis == CalibrationAxis::Cell ||
                                  resolved.sweep == CalibrationSweep::Cells);
    if ((setting_sweep(resolved) && swept_option(resolved.swept, 0.) == nullptr) || setting_by_cell)
        return std::string("sweeps[0].vary.setting");
    // A copy's value starts on the second layer through a height range, so its key must be one a range can carry
    if (resolved.sweep == CalibrationSweep::SettingByCopy && resolved.bands_from_second_layer &&
        !overridable_at(OverrideScope::LayerRange, resolved.swept))
        return std::string("sweeps[0].vary.setting");
    if (const std::optional<std::string> key = write_overrides(resolved, config))
        return "overrides." + *key;
    return std::nullopt;
}

// A box tower with ridges as one closed stepped box, centred on the origin: the box of body_size, and between each
// ridge's two bounds an outline mark_out larger on all four sides, with level faces where the outline steps out and in.
// The tower is cut into slabs at the ridges' bounds; each slab is a rectangle from its bottom to its top, joined to the
// next by a level ring between the two rectangles. Every height is worked out in double and rounded to the mesh's
// floats once.
indexed_triangle_set stepped_box(const CalibrationResolved &resolved)
{
    const Vec3d &size = resolved.body_size;
    struct Slab
    {
        double bottom, top, grown;
    };
    std::vector<Slab> slabs;
    double at = 0.;
    for (const CalibrationMark &mark : resolved.marks)
    {
        if (mark.lower_mm > at)
            slabs.push_back({at, mark.lower_mm, 0.});
        slabs.push_back({mark.lower_mm, mark.upper_mm, resolved.mark_out});
        at = mark.upper_mm;
    }
    if (size.z() > at)
        slabs.push_back({at, size.z(), 0.});

    indexed_triangle_set its;
    // The four corners of a slab's rectangle at a height, counterclockwise seen from above
    const auto ring = [&its, &size](double z, double grown)
    {
        const int first = int(its.vertices.size());
        const double x = 0.5 * size.x() + grown;
        const double y = 0.5 * size.y() + grown;
        const float zf = float(z - 0.5 * size.z());
        its.vertices.emplace_back(float(-x), float(-y), zf);
        its.vertices.emplace_back(float(x), float(-y), zf);
        its.vertices.emplace_back(float(x), float(y), zf);
        its.vertices.emplace_back(float(-x), float(y), zf);
        return first;
    };
    // The four faces from ring a up to ring b, each facing out of the body; a level face between two rings at one
    // height faces down where b is the larger and up where it is the smaller
    const auto join = [&its](int a, int b)
    {
        for (int k = 0; k < 4; ++k)
        {
            const int next = (k + 1) % 4;
            its.indices.emplace_back(a + k, a + next, b + next);
            its.indices.emplace_back(a + k, b + next, b + k);
        }
    };
    int below = -1;
    for (size_t i = 0; i < slabs.size(); ++i)
    {
        const int bottom = ring(slabs[i].bottom, slabs[i].grown);
        const int top = ring(slabs[i].top, slabs[i].grown);
        if (i == 0)
        {
            // The bottom faces down
            its.indices.emplace_back(bottom, bottom + 2, bottom + 1);
            its.indices.emplace_back(bottom, bottom + 3, bottom + 2);
        }
        else
            join(below, bottom);
        join(bottom, top);
        below = top;
    }
    // The top faces up
    its.indices.emplace_back(below, below + 1, below + 2);
    its.indices.emplace_back(below, below + 2, below + 3);
    return its;
}

// A column tower as a plain prism of body_size's height, centred on the origin: its corners at the recipe's diameter
// times body_scale, as a ring at the bottom and one at the top joined as stepped_box joins two rings, and the bottom
// and the top as fans. A column of N sides has 2N vertices and 4N - 4 triangles. Every point is worked out in double
// and rounded to the mesh's floats once.
indexed_triangle_set column_prism(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    const std::vector<Vec2d> corners = calibration_column_outline(recipe.body.sides,
                                                                  recipe.body.diameter_mm * resolved.body_scale);
    const int count = int(corners.size());
    const double height = resolved.body_size.z();
    indexed_triangle_set its;
    for (const double z : {-0.5 * height, 0.5 * height})
        for (const Vec2d &corner : corners)
            its.vertices.emplace_back(float(corner.x()), float(corner.y()), float(z));
    // Each side faces out of the body: the corners are counterclockwise seen from above
    for (int k = 0; k < count; ++k)
    {
        const int next = (k + 1) % count;
        its.indices.emplace_back(k, next, count + next);
        its.indices.emplace_back(k, count + next, count + k);
    }
    // The bottom faces down and the top up
    for (int k = 1; k + 1 < count; ++k)
    {
        its.indices.emplace_back(0, k + 1, k);
        its.indices.emplace_back(count, count + k, count + k + 1);
    }
    return its;
}

// True for a box tower, whose ridges are steps of its own mesh; every other body with ridges carries them as a part
bool box_tower(const CalibrationRecipe &recipe)
{
    return recipe.body.kind == CalibrationBodyKind::Tower && recipe.body.shape == CalibrationTowerShape::Box;
}

// The height of the mesh's lowest point, as stored; 0 for a mesh with no point
double lowest_z(const indexed_triangle_set &its)
{
    if (its.vertices.empty())
        return 0.;
    double lowest = double(its.vertices.front().z());
    for (const stl_vertex &vertex : its.vertices)
        lowest = std::min(lowest, double(vertex.z()));
    return lowest;
}

struct TowerBody
{
    indexed_triangle_set mesh;   // centred on the object's origin in X and Y
    double lift = 0.;            // mm: how far the instance raises the body so that its bottom stands on the bed
    Vec3d shift = Vec3d::Zero(); // from the mesh's coordinates in the recipe to the object's
    // A stack with ridges: the copies merged into mesh, in order, each with the stacked mesh's vertices; 0 for every
    // other body
    size_t copies = 0;
    size_t copy_vertices = 0;
    double mesh_mm = 0.; // the stacked mesh's own height
    std::chrono::steady_clock::duration took{};
};

// The body, centred on the object's origin in X and Y. A box tower or a drawn body is a box of body_size, which for a
// drawn body is the size of its pattern's box, centred in Z too. A stack is one volume of the stacked mesh per band,
// copy k raised by k bands and centred the same way. A stack on a base has the base's mesh where it lies and every
// copy lifted by the base's top less the band's bottom, and the whole is centred. A stack with ridges has copy k laid
// on the span calibration_stack_spans gives it, stretched in Z to that span, centred in X and Y on the band's box, its
// bottom at 0. A fixed mesh is moved so that its box is centred in X and Y with its bottom at 0, whatever Z its file
// holds; with ridges it is also scaled in X and Y by body_scale and stretched in Z to body_size's height. A fixed mesh
// on a base is stretched to the bands alone and stands on the first band's lower bound, with the base under it from the
// bed, moved and scaled in X and Y as the fixed mesh is. A column tower is a prism, centred in Z as a box tower is.
TowerBody make_body(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    TowerBody body;
    // Past the guards a fixed mesh is in the recipe
    const CalibrationMesh *fixed = recipe.body.object.empty() ? nullptr : recipe.mesh(recipe.body.object);
    if (fixed != nullptr)
    {
        const Vec3d centre = 0.5 * (fixed->lowest + fixed->highest);
        body.shift = Vec3d(-centre.x(), -centre.y(), -fixed->lowest.z());
        // Past the guards a named base has its mesh, a height, and the first band's lower bound above the bed
        const CalibrationMesh *base = recipe.body.base.empty() ? nullptr : recipe.mesh(recipe.body.base);
        const double base_top = base != nullptr ? resolved.bands.front().lower_mm : 0.;
        const double scale = resolved.marks.empty() ? 1. : resolved.body_scale;
        // Moved in double and rounded to the mesh's floats once
        body.mesh = fixed->mesh;
        Transform3d to_origin = Transform3d::Identity();
        to_origin.translation() = body.shift;
        // The guards hold a fixed mesh with ridges to a height above 0; it is scaled and stretched in the same move, to
        // the bands alone and lifted onto the base where it stands on one
        if (!resolved.marks.empty())
            to_origin.prescale(
                Vec3d(scale, scale, (resolved.body_size.z() - base_top) / (fixed->highest.z() - fixed->lowest.z())));
        if (base != nullptr)
            to_origin.pretranslate(Vec3d(0., 0., base_top));
        its_transform(body.mesh, to_origin);
        if (base == nullptr)
            return body;
        // The base takes the fixed mesh's move and scale in X and Y and is laid from the bed to the first band's lower
        // bound. Its triangles follow the fixed mesh's, so the fixed mesh's paint keeps its triangles' numbers.
        indexed_triangle_set laid = base->mesh;
        Transform3d on_bed = Transform3d::Identity();
        on_bed.translation() = Vec3d(-centre.x(), -centre.y(), -base->lowest.z());
        on_bed.prescale(Vec3d(scale, scale, base_top / (base->highest.z() - base->lowest.z())));
        its_transform(laid, on_bed);
        its_merge(body.mesh, std::move(laid));
        return body;
    }
    if (recipe.body.kind == CalibrationBodyKind::Tower && recipe.body.shape == CalibrationTowerShape::Column)
    {
        body.mesh = column_prism(recipe, resolved);
        body.lift = 0.5 * resolved.body_size.z();
        return body;
    }
    const CalibrationMesh *band = recipe.body.per_band.empty() ? nullptr : recipe.mesh(recipe.body.per_band);
    // Past the guards a stack has its mesh and a band
    if (band == nullptr || resolved.bands.empty())
    {
        const Vec3d &size = resolved.body_size;
        if (!resolved.marks.empty())
            body.mesh = stepped_box(resolved);
        else
        {
            body.mesh = its_make_cube(size.x(), size.y(), size.z());
            its_translate(body.mesh, Vec3f(float(-0.5 * size.x()), float(-0.5 * size.y()), float(-0.5 * size.z())));
        }
        body.lift = 0.5 * size.z();
        return body;
    }
    if (!resolved.marks.empty())
    {
        // Past the guards the mesh has a height and there is one span for each band. The copies stand on the bed, as
        // one fixed mesh with ridges does, so the instance is not lifted.
        const auto started = std::chrono::steady_clock::now();
        const Vec3d centre = 0.5 * (band->lowest + band->highest);
        body.shift = Vec3d(-centre.x(), -centre.y(), -band->lowest.z());
        body.mesh_mm = band->highest.z() - band->lowest.z();
        body.copy_vertices = band->mesh.vertices.size();
        const std::vector<CalibrationSpan> spans = calibration_stack_spans(resolved.bands, resolved.body_size.z());
        for (size_t copy = 0; copy < spans.size(); ++copy)
        {
            const CalibrationSpan &span = spans[copy];
            // Moved in double and rounded to the mesh's floats once, merged in order with nothing welded
            indexed_triangle_set laid = band->mesh;
            Transform3d on_span = Transform3d::Identity();
            on_span.translation() = body.shift;
            on_span.prescale(Vec3d(1., 1., (span.upper_mm - span.lower_mm) / body.mesh_mm));
            on_span.pretranslate(Vec3d(0., 0., span.lower_mm));
            its_transform(laid, on_span);
            its_merge(body.mesh, std::move(laid));
            ++body.copies;
        }
        body.took = std::chrono::steady_clock::now() - started;
        return body;
    }
    // Past the guards a named base has its mesh
    const CalibrationMesh *base = recipe.body.base.empty() ? nullptr : recipe.mesh(recipe.body.base);
    const double band_mm = recipe.sweep.band_mm;
    const double lift = base != nullptr ? base->highest.z() - band->lowest.z() : 0.;
    // The body's box in the file's coordinates: the band's box lifted and stacked, joined with the base's box
    Vec3d lowest = band->lowest + Vec3d(0., 0., lift);
    Vec3d highest = band->highest + Vec3d(0., 0., lift + band_mm * double(resolved.bands.size() - 1));
    if (base != nullptr)
    {
        lowest = lowest.cwiseMin(base->lowest);
        highest = highest.cwiseMax(base->highest);
    }
    const Vec3d centre = 0.5 * (lowest + highest);
    body.lift = 0.5 * (highest.z() - lowest.z());
    // The numbers take the same shift as the copies, so they stand on the lifted bands
    body.shift = Vec3d(0., 0., lift) - centre;
    if (base != nullptr)
    {
        // Moved in double and rounded to the mesh's floats once, with no lift
        indexed_triangle_set moved = base->mesh;
        Transform3d to_centre = Transform3d::Identity();
        to_centre.translation() = -centre;
        its_transform(moved, to_centre);
        its_merge(body.mesh, std::move(moved));
    }
    for (size_t copy = 0; copy < resolved.bands.size(); ++copy)
    {
        // Moved in double and rounded to the mesh's floats once
        indexed_triangle_set moved = band->mesh;
        Transform3d up = Transform3d::Identity();
        up.translation() = body.shift + Vec3d(0., 0., band_mm * double(copy));
        its_transform(moved, up);
        its_merge(body.mesh, std::move(moved));
    }
    return body;
}

// A height read off a mesh as a token: the fewest significant digits that name the same float, so that a vertex laid at
// 25.2 mm reads 25.2 and not the 25.200001 its float holds
std::string float_token(float value)
{
    for (int digits = 1; digits <= std::numeric_limits<float>::max_digits10; ++digits)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(digits) << double(value);
        std::istringstream in(out.str());
        in.imbue(std::locale::classic());
        double read = 0.;
        if (in >> read && float(read) == value)
            return calibration_number_token(read);
    }
    return calibration_number_token(double(value));
}

// The [CALSTACK] line of a stack with ridges as built, and its count. Every word but mesh= and ms= is read from the
// body as merged, so a copy laid off its span shows in the line: the copies merged, the lowest and the highest vertex
// of the first and of the last copy from the body's bottom, and the first copy's height over the mesh's, then the
// least and the most of the copies above it. A copy's vertices are the body's in the order the copies were merged, one
// mesh's vertices a copy.
void log_stack_laid(const TowerBody &body)
{
    DBG_COUNT_LOAD("CAL_STACK_LAID");
    const std::vector<stl_vertex> &vertices = body.mesh.vertices;
    const double bottom = lowest_z(body.mesh);
    const auto bounds_of = [&](size_t copy)
    {
        const size_t from = copy * body.copy_vertices;
        const size_t to = std::min(vertices.size(), from + body.copy_vertices);
        if (from >= to)
            return std::make_pair(0., 0.);
        double lowest = double(vertices[from].z());
        double highest = lowest;
        for (size_t i = from; i < to; ++i)
        {
            lowest = std::min(lowest, double(vertices[i].z()));
            highest = std::max(highest, double(vertices[i].z()));
        }
        return std::make_pair(lowest - bottom, highest - bottom);
    };
    const auto [first_lower, first_upper] = bounds_of(0);
    const auto [last_lower, last_upper] = bounds_of(body.copies - 1);
    const double first_stretch = (first_upper - first_lower) / body.mesh_mm;
    double least = first_stretch;
    double most = first_stretch;
    for (size_t copy = 1; copy < body.copies; ++copy)
    {
        const auto [lower, upper] = bounds_of(copy);
        const double stretch = (upper - lower) / body.mesh_mm;
        least = copy == 1 ? stretch : std::min(least, stretch);
        most = copy == 1 ? stretch : std::max(most, stretch);
    }
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(body.took).count();
    dbg_log(DBG_PERIMETERS, 0., "CALSTACK",
            "copies=%zu mesh=%s first=%s;%s last=%s;%s stretch=%s;%s;%s triangles=%zu ms=%lld", body.copies,
            calibration_number_token(body.mesh_mm).c_str(), float_token(float(first_lower)).c_str(),
            float_token(float(first_upper)).c_str(), float_token(float(last_lower)).c_str(),
            float_token(float(last_upper)).c_str(), calibration_number_token(first_stretch).c_str(),
            calibration_number_token(least).c_str(), calibration_number_token(most).c_str(), body.mesh.indices.size(),
            ms);
}

// How a number is placed on a face of a stacked mesh: right runs across the face the way someone facing it reads, up
// runs up the face, and outward points out of the body. On the four sides up is +Z; on the top the number lies flat,
// reading along +X with +Y up. On the bottom it lies flat too, reading along -X with +Y up: it reads the right way once
// the object is turned over left to right, so a number at the front stays at the front, and seen from above its digits
// are mirrored.
struct FaceFrame
{
    Vec3d right, up, outward;
};

FaceFrame face_frame(CalibrationFace face)
{
    Vec3d inward = Vec3d::UnitY();
    Vec3d up = Vec3d::UnitZ();
    switch (face)
    {
    case CalibrationFace::PlusX:
        inward = -Vec3d::UnitX();
        break;
    case CalibrationFace::MinusX:
        inward = Vec3d::UnitX();
        break;
    case CalibrationFace::PlusY:
        inward = -Vec3d::UnitY();
        break;
    case CalibrationFace::MinusY:
        inward = Vec3d::UnitY();
        break;
    case CalibrationFace::PlusZ:
        inward = -Vec3d::UnitZ();
        up = Vec3d::UnitY();
        break;
    case CalibrationFace::MinusZ:
        // Right comes out as -X, and the three axes are still a rotation, so the text is not reflected
        inward = Vec3d::UnitZ();
        up = Vec3d::UnitY();
        break;
    }
    return FaceFrame{inward.cross(up), up, -inward};
}

struct NumberMesh
{
    std::string text;
    size_t band = 0; // the band whose value it shows
    indexed_triangle_set mesh;
};

// A number's depth on the top face in whole layers, at least one, so that a raised number's top or an engraved
// number's floor lies on a layer's top; the depth as written where the layer height is not above 0. The tolerance
// rounds up a half layer that the division leaves a hair short: 0.4 mm on layers of 0.16 mm is three layers.
double depth_in_layers(double depth_mm, double layer_height)
{
    if (!(layer_height > 0.))
        return depth_mm;
    return layer_height * std::max(1., std::floor(depth_mm / layer_height + 0.5 + 1e-9));
}

// A number's depth on the bottom face: the layer top nearest depth_mm, a half going up, and never under the first
// layer's top, with the layers laid from the bed as the slicer lays them. The cut then ends where one layer meets the
// next, never in the plane a layer is sliced at, where whether that layer gets the digits would depend on how the
// slicer treats a face lying in its plane. A first layer height of 0 prints the first layer at the layer height. Where
// the layer height is not above 0 there are no layers to count, so the depth is taken as written and
// CAL_BOTTOM_DEPTH_AS_WRITTEN rises.
double depth_from_bed(double depth_mm, double first_layer_height, double layer_height)
{
    const double step = exact_layer_height(layer_height);
    if (!(step > 0.))
    {
        DBG_COUNT_LOAD("CAL_BOTTOM_DEPTH_AS_WRITTEN");
        return depth_mm;
    }
    const double first = exact_layer_height(first_layer_height > 0. ? first_layer_height : layer_height);
    // The tolerance rounds up a half layer that the division leaves a hair short
    const double above = std::max(0., std::floor((depth_mm - first) / step + 0.5 + 1e-9));
    return snap_print_z_whole_mm(first + above * step);
}

// The numbers of the numbered bands, in the object's coordinates. An engraved number is cut depth_mm into its face,
// its cutting volume reaching just past the face; a raised number stands depth_mm out of its face, its base just inside
// it. On the top face the depth is whole layers of resolved.layer_height, and on the bottom face it ends on the layer
// top nearest depth_mm, counted from the bed with the first layer's own height. On a box tower: upright on the face
// toward -Y, centred across it at the middle of the band. On an anchor: centred on the anchor in the mesh's coordinates
// moved by shift, raised by k bands for band k of a stack; on a sweep by copy each number stays at the anchor, because
// each copy carries its own. None when the font cannot be read or makes no outline for a number. A drawn body gets no
// numbers here and no font is loaded for it, because its numbers are paths of its pattern.
std::optional<std::vector<NumberMesh>> make_numbers(const CalibrationRecipe &recipe,
                                                    const CalibrationResolved &resolved, const Vec3d &shift)
{
    std::vector<NumberMesh> numbers;
    if (!recipe.labels || recipe.body.kind == CalibrationBodyKind::Paths)
        return numbers;
    const CalibrationLabels &labels = *recipe.labels;

    // Tested before the font is loaded: the loader asserts on a file it cannot open
    const std::string font_path = resources_dir() + NUMBER_FONT;
    boost::system::error_code ignored;
    if (!boost::filesystem::is_regular_file(boost::filesystem::path(font_path), ignored))
        return std::nullopt;
    std::unique_ptr<Emboss::FontFile> font_file = Emboss::create_font_file(font_path.c_str());
    if (font_file == nullptr)
        return std::nullopt;
    Emboss::FontFileWithCache font(std::move(font_file));
    const FontProp prop(float(labels.height_mm));

    // One scale for every number, so that the tallest digit is height_mm tall
    const ExPolygons digits = Emboss::text2shapes(font, ALL_DIGITS, prop).expolygons;
    if (digits.empty())
        return std::nullopt;
    const BoundingBox digits_box = get_extents(digits);
    const double digits_height = double(digits_box.max.y() - digits_box.min.y());
    if (digits_height <= 0.)
        return std::nullopt;
    const double scale = labels.height_mm / digits_height;
    const bool on_top = labels.anchor && labels.anchor->face == CalibrationFace::PlusZ;
    const bool on_bottom = labels.anchor && labels.anchor->face == CalibrationFace::MinusZ;
    double depth = labels.depth_mm;
    if (on_top)
        depth = depth_in_layers(labels.depth_mm, resolved.layer_height);
    else if (on_bottom)
        depth = depth_from_bed(labels.depth_mm, resolved.first_layer_height, resolved.layer_height);
    // How far the number reaches into the body: an engraved number's depth, or a raised number's sunk base
    const bool raised = labels.mode == CalibrationLabelMode::Raise;
    const double inside = raised ? NUMBER_SUNK_MM : depth;
    const double thickness = depth + (raised ? NUMBER_SUNK_MM : NUMBER_PROUD_MM);
    const bool by_copy = resolved.sweep == CalibrationSweep::SettingByCopy;

    // On a box tower the text's x runs along +X, its up along +Z and its depth into the body along +Y, so that the
    // digits read left to right for someone who faces the front face from outside
    Matrix3d upright;
    upright << 1., 0., 0., 0., 0., -1., 0., 1., 0.;
    const double face_y = -0.5 * resolved.body_size.y();
    const double bottom = -0.5 * resolved.body_size.z();

    // The first band is numbered, then every n-th after it; every is at least 1 in a recipe the reader returned
    const size_t every = size_t(std::max(1, labels.every));
    for (size_t band = 0; band < resolved.bands.size(); band += every)
    {
        const CalibrationBand &values = resolved.bands[band];
        const ExPolygons shapes = Emboss::text2shapes(font, values.shown.c_str(), prop).expolygons;
        if (shapes.empty())
            return std::nullopt;
        const Emboss::ProjectTransform projection(std::make_unique<Emboss::ProjectZ>(thickness / scale),
                                                  Transform3d(Eigen::Scaling(scale)));
        indexed_triangle_set mesh = Emboss::polygons2model(shapes, projection);
        const BoundingBoxf3 box = bounding_box(mesh);

        Transform3d place = Transform3d::Identity();
        if (labels.anchor)
        {
            // The text's x along the face's right, its up along the face's up, its depth out of the body
            const FaceFrame frame = face_frame(labels.anchor->face);
            Matrix3d axes;
            axes.col(0) = frame.right;
            axes.col(1) = frame.up;
            axes.col(2) = frame.outward;
            const double up = by_copy ? 0. : double(band) * recipe.sweep.band_mm;
            const Vec3d at = labels.anchor->at + Vec3d(0., 0., up) + shift;
            place.linear() = axes;
            place.translation() = at - axes * Vec3d(box.center().x(), box.center().y(), box.min.z() + inside);
        }
        else
        {
            const double middle = bottom + values.lower_mm + 0.5 * recipe.sweep.band_mm;
            place.linear() = upright;
            place.translation() = Vec3d(-box.center().x(), face_y + inside + box.min.z(), middle - box.center().y());
        }
        its_transform(mesh, place);
        // A volume is read by its inside, so its triangles face outward, whether it prints or subtracts
        if (its_volume(mesh) < 0.f)
            its_flip_triangles(mesh);
        numbers.push_back({values.shown, band, std::move(mesh)});
    }
    return numbers;
}

struct HeightRange
{
    t_layer_height_range range;
    DynamicPrintConfig config;
};

// One range per band of a flow test, each with the band's layer height, outer wall width and wall speed. Band 1's
// starts at the first layer's top and every other band's CAL_FLOW_RANGE_LEAD of the band below's layer height under the
// band's bound, so that the band's first layer, its ridge's, prints its own bead even where the slicer's layer top is
// up to 0.01 mm from the resolver's. Each range ends where the next starts, and the last past the body's top.
std::vector<HeightRange> flow_ranges(const CalibrationResolved &resolved)
{
    const std::vector<CalibrationBand> &bands = resolved.bands;
    std::vector<double> starts;
    starts.reserve(bands.size());
    for (size_t band = 0; band < bands.size(); ++band)
    {
        double lower = bands[band].lower_mm;
        if (band > 0)
            lower -= CAL_FLOW_RANGE_LEAD * bands[band - 1].layer_height;
        starts.push_back(lower);
    }
    const double top = resolved.body_size.z() + RANGE_ABOVE_TOP_MM;
    std::vector<HeightRange> ranges;
    for (size_t band = 0; band < bands.size(); ++band)
    {
        const CalibrationBand &bead = bands[band];
        HeightRange range{{starts[band], band + 1 < bands.size() ? starts[band + 1] : top}, DynamicPrintConfig()};
        // The height the slicer prints it at, so that the range's layers are the ones the band was laid on
        range.config.set_key_value("layer_height", new ConfigOptionFloat(exact_layer_height(bead.layer_height)));
        range.config.set_key_value("external_perimeter_extrusion_width",
                                   new ConfigOptionFloatOrPercent(bead.width, false));
        range.config.set_key_value("perimeter_speed", new ConfigOptionFloat(bead.speed));
        ranges.push_back(std::move(range));
    }
    return ranges;
}

// One range per band of a setting swept by height, each with the layer height and the band's value. The first reaches
// down to the bed, or the base's range does when there is a base below the first band, and the last reaches past the
// body's top. A band with a ridge starts at the top of its ridge instead: the first layer and a ridge's layers are in
// no range and print with the object's own value. A flow test's ranges are flow_ranges'. A command sweep has none,
// because its values are written into the G-code, and so has a sweep by copy, because each copy carries its own value:
// on a range of its own, from copy_range, or on its object.
std::vector<HeightRange> height_ranges(const CalibrationResolved &resolved)
{
    std::vector<HeightRange> ranges;
    // Where the bands are a number of layers, a range carries the height the slicer prints the layer height at, so that
    // its layers are the ones the bands were laid on; the slicer joins two steps of its height profile only within
    // 0.0001 mm. Bands in millimetres carry the setting as written.
    const double layer_height = resolved.band_layers > 0 ? exact_layer_height(resolved.layer_height)
                                                         : resolved.layer_height;
    auto add = [&ranges, &resolved, layer_height](coordf_t lower, coordf_t upper, double value)
    {
        HeightRange range{{lower, upper}, DynamicPrintConfig()};
        range.config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
        // The guards refused a swept key that takes no number, so the option is always made
        if (std::unique_ptr<ConfigOption> option = swept_option(resolved.swept, value))
            range.config.set_key_value(resolved.swept, option.release());
        ranges.push_back(std::move(range));
    };
    const bool by_height = resolved.sweep == CalibrationSweep::SettingByHeight ||
                           resolved.sweep == CalibrationSweep::FlowByHeight;
    if (resolved.bands.empty() || !by_height)
        return ranges;
    if (resolved.sweep == CalibrationSweep::FlowByHeight)
        return flow_ranges(resolved);
    const double first_lower = resolved.bands.front().lower_mm;
    const bool base_below = resolved.base.has_value() && first_lower > 0.;
    if (base_below)
        add(0., first_lower, *resolved.base);
    const double top = resolved.body_size.z() + RANGE_ABOVE_TOP_MM;
    for (size_t band = 0; band < resolved.bands.size(); ++band)
    {
        const CalibrationBand &values = resolved.bands[band];
        double lower = band == 0 && !base_below ? 0. : values.lower_mm;
        // The guards hold a test with ridges to one ridge for each band
        if (band < resolved.marks.size())
            lower = resolved.marks[band].upper_mm;
        const double upper = band + 1 == resolved.bands.size() ? top : values.upper_mm;
        add(lower, upper, values.value);
    }
    return ranges;
}

// The one height range of a copy whose value starts on the second layer: from the top of the first layer to past the
// body's top, with the layer height and the copy's value, so the first layer prints with the object's own value. The
// first layer's top is the first layer height, or the layer height where that is 0, as the slicer lays it.
HeightRange copy_range(const CalibrationResolved &resolved, double value)
{
    const double first_top = exact_layer_height(resolved.first_layer_height > 0. ? resolved.first_layer_height
                                                                                 : resolved.layer_height);
    HeightRange range{{first_top, resolved.body_size.z() + RANGE_ABOVE_TOP_MM}, DynamicPrintConfig()};
    range.config.set_key_value("layer_height", new ConfigOptionFloat(resolved.layer_height));
    // The guards refused a swept key that takes no number, so the option is always made
    if (std::unique_ptr<ConfigOption> option = swept_option(resolved.swept, value))
        range.config.set_key_value(resolved.swept, option.release());
    return range;
}

// The two heights a body is cut at for its seam line, in its mesh's own coordinates: a quarter of the way up the lowest
// stretch of its height with no ridge in it, and three quarters of the way up the highest. A stretch runs from the top
// of a ridge to the bottom of the next ridge up, or to the body's top after the last ridge; a body with no ridges is
// one stretch from its bottom to its top, and what lies under the first ridge is not cut. The body's bottom and top are
// the lowest and highest points of its mesh, and the ridges are counted from its bottom. Where no stretch has any
// height, both heights are the body's bottom, which gives no line.
std::pair<double, double> seam_cut_heights(const indexed_triangle_set &mesh, const std::vector<CalibrationMark> &marks)
{
    if (mesh.vertices.empty())
        return {0., 0.};
    double bottom = std::numeric_limits<double>::infinity();
    double top = -std::numeric_limits<double>::infinity();
    for (const stl_vertex &vertex : mesh.vertices)
    {
        bottom = std::min(bottom, double(vertex.z()));
        top = std::max(top, double(vertex.z()));
    }
    const double height = top - bottom;
    std::vector<std::pair<double, double>> stretches;
    if (marks.empty())
        stretches.emplace_back(0., height);
    for (size_t k = 0; k < marks.size(); ++k)
    {
        const double upper = k + 1 < marks.size() ? marks[k + 1].lower_mm : height;
        if (upper > marks[k].upper_mm)
            stretches.emplace_back(marks[k].upper_mm, upper);
    }
    if (stretches.empty())
        return {bottom, bottom};
    const auto &[lowest_from, lowest_to] = stretches.front();
    const auto &[highest_from, highest_to] = stretches.back();
    return {bottom + lowest_from + 0.25 * (lowest_to - lowest_from),
            bottom + highest_from + 0.75 * (highest_to - highest_from)};
}

// What the build did with one of the body's seam spots
struct SeamPaint
{
    std::optional<CalibrationSeamLine> line;
    size_t parts = 0;     // the parts of one object the line was painted on
    size_t triangles = 0; // how many triangles of those parts are painted once this spot's stroke is laid
    std::chrono::steady_clock::duration took{};
};

// A line for each of the body's seam spots, in their order, from its mesh as built: each runs up the point of the
// outline nearest its spot
std::vector<SeamPaint> seam_lines(const indexed_triangle_set &mesh, const CalibrationResolved &resolved)
{
    std::vector<SeamPaint> seams(resolved.seam_spots.size());
    if (seams.empty())
        return seams;
    const auto [low, high] = seam_cut_heights(mesh, resolved.marks);
    for (size_t s = 0; s < seams.size(); ++s)
    {
        const auto started = std::chrono::steady_clock::now();
        seams[s].line = calibration_seam_line(mesh, resolved.seam_spots[s], low, high);
        seams[s].took += std::chrono::steady_clock::now() - started;
    }
    return seams;
}

// The [CALSEAM] line of one seam spot of a build, and its count. A spot whose cut has no outline, or whose stroke
// painted nothing, is built without its line and is not refused.
void log_seam_paint(const Vec2d &spot, const SeamPaint &seam)
{
    const char *why = !seam.line ? "no_outline" : seam.triangles == 0 ? "no_triangle" : "painted";
    if (seam.triangles > 0)
    {
        DBG_COUNT_LOAD("CAL_SEAM_LINE_PAINTED");
    }
    else
    {
        DBG_COUNT_LOAD("CAL_SEAM_LINE_EMPTY");
    }
    const auto point = [](const Vec3d &at)
    {
        return calibration_number_token(at.x()) + ";" + calibration_number_token(at.y()) + ";" +
               calibration_number_token(at.z());
    };
    const std::string foot = seam.line ? point(seam.line->foot) : std::string("none");
    const std::string head = seam.line ? point(seam.line->head) : std::string("none");
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(seam.took).count();
    dbg_log(DBG_PERIMETERS, 0., "CALSEAM", "spot=%s;%s foot=%s head=%s width=%s parts=%zu triangles=%zu ms=%lld why=%s",
            calibration_number_token(spot.x()).c_str(), calibration_number_token(spot.y()).c_str(), foot.c_str(),
            head.c_str(), calibration_number_token(CAL_SEAM_LINE_MM).c_str(), seam.parts, seam.triangles, ms, why);
}

// One mesh's seam paint as the builder lays it on the body's part: the mesh's painted triangles, from the part's
// triangle first, once for each of copies, step triangles apart
struct PaintLayer
{
    const std::vector<CalibrationPaintedTriangle> *paint = nullptr;
    size_t first = 0;
    size_t step = 0;
    size_t copies = 1;
};

// The file's seam paint on the body make_body builds, by the same branches: a fixed mesh's own, and its base's after
// the fixed mesh's triangles, or a stack's base once and its band once for each band, above the base's triangles. None
// for a body the engine makes, and none for a mesh with no paint.
std::vector<PaintLayer> file_paint_layers(const CalibrationRecipe &recipe, const CalibrationResolved &resolved)
{
    std::vector<PaintLayer> layers;
    if (const CalibrationMesh *fixed = recipe.body.object.empty() ? nullptr : recipe.mesh(recipe.body.object))
    {
        if (!fixed->seam_paint.empty())
            layers.push_back({&fixed->seam_paint, 0, 0, 1});
        const CalibrationMesh *base = recipe.body.base.empty() ? nullptr : recipe.mesh(recipe.body.base);
        if (base != nullptr && !base->seam_paint.empty())
            layers.push_back({&base->seam_paint, fixed->mesh.indices.size(), 0, 1});
        return layers;
    }
    if (recipe.body.kind == CalibrationBodyKind::Tower && recipe.body.shape == CalibrationTowerShape::Column)
        return layers;
    const CalibrationMesh *band = recipe.body.per_band.empty() ? nullptr : recipe.mesh(recipe.body.per_band);
    if (band == nullptr || resolved.bands.empty())
        return layers;
    const CalibrationMesh *base = recipe.body.base.empty() ? nullptr : recipe.mesh(recipe.body.base);
    size_t first = 0;
    if (base != nullptr)
    {
        if (!base->seam_paint.empty())
            layers.push_back({&base->seam_paint, 0, 0, 1});
        first = base->mesh.indices.size();
    }
    if (!band->seam_paint.empty())
        layers.push_back({&band->seam_paint, first, band->mesh.indices.size(), resolved.bands.size()});
    return layers;
}

// What the build did with a file's seam paint
struct FilePaint
{
    size_t painted = 0; // the triangles of the first object's body part the paint was laid on
    std::chrono::steady_clock::duration took{};
};

// The [CALSEAM] line of a build that lays a file's seam paint, and its count: the meshes' painted triangles, how many
// times the most repeated of them is laid on the test, the digits laid in all, a fixed mesh's on every object as the
// resolver's guard counts them, and the body's scale in X and Y and its stretch in Z, 1;1 where the mesh is laid as the
// file has it. The scale and the stretch are those of one fixed mesh and stay 1;1 for a stack with ridges: its copies
// do not share one stretch, and theirs are on its [CALSTACK] line.
void log_file_paint(const CalibrationRecipe &recipe, const CalibrationResolved &resolved,
                    const std::vector<PaintLayer> &layers, size_t objects, const FilePaint &laid)
{
    if (laid.painted > 0)
    {
        DBG_COUNT_LOAD("CAL_SEAM_PAINT_CARRIED");
    }
    size_t triangles = 0;
    size_t copies = 0;
    size_t digits = 0;
    for (const PaintLayer &layer : layers)
    {
        size_t layer_digits = 0;
        for (const CalibrationPaintedTriangle &painted : *layer.paint)
            layer_digits += painted.paint.size();
        triangles += layer.paint->size();
        copies = std::max(copies, layer.copies * objects);
        digits += layer_digits * layer.copies * objects;
    }
    double scale = 1.;
    double stretch = 1.;
    const CalibrationMesh *fixed = recipe.body.object.empty() ? nullptr : recipe.mesh(recipe.body.object);
    if (fixed != nullptr && !resolved.marks.empty())
    {
        // A fixed mesh on a base is stretched to the bands alone, above the first band's lower bound
        double base_top = 0.;
        if (!recipe.body.base.empty() && !resolved.bands.empty())
            base_top = resolved.bands.front().lower_mm;
        scale = resolved.body_scale;
        stretch = (resolved.body_size.z() - base_top) / (fixed->highest.z() - fixed->lowest.z());
    }
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(laid.took).count();
    dbg_log(DBG_PERIMETERS, 0., "CALSEAM", "triangles=%zu copies=%zu digits=%zu scale=%s;%s ms=%lld why=file",
            triangles, copies, digits, calibration_number_token(scale).c_str(),
            calibration_number_token(stretch).c_str(), ms);
}

// The matrix of an object's instance at place, turned by degrees about Z on the object's origin, counterclockwise seen
// from above. A whole number of quarter turns gets cosines and sines of exactly 0, 1 and -1.
Transform3d turned_instance(const Vec3d &place, double degrees)
{
    double c = 0.;
    double s = 0.;
    const double within = std::fmod(degrees, 360.);
    if (std::fmod(within, 90.) == 0.)
    {
        const int quarters = (int(within / 90.) % 4 + 4) % 4;
        c = quarters == 0 ? 1. : quarters == 2 ? -1. : 0.;
        s = quarters == 1 ? 1. : quarters == 3 ? -1. : 0.;
    }
    else
    {
        const double radians = Geometry::deg2rad(within);
        c = std::cos(radians);
        s = std::sin(radians);
    }
    Transform3d matrix = Transform3d::Identity();
    matrix.linear() << c, -s, 0., s, c, 0., 0., 0., 1.;
    matrix.translation() = place;
    return matrix;
}

// The middle of the box of the points
Vec2d middle_of(const std::vector<Vec2d> &points)
{
    Vec2d lowest = points.front();
    Vec2d highest = points.front();
    for (const Vec2d &point : points)
    {
        lowest = lowest.cwiseMin(point);
        highest = highest.cwiseMax(point);
    }
    return 0.5 * (lowest + highest);
}

// How far the user moved the objects of the calibration on the plate together since its layout laid them out: the
// middle of the box of their offsets less the middle of the box of the offsets the layout gave them, which is exactly
// zero for objects that were not moved. Zero unless resolved turns them by another angle, the plate still has every
// one of them with an instance, the new layout lays out as many objects and the bed's box is the same. Every object of
// a test has one footprint, so the middle of their footprints moves as the middle of their offsets does.
Vec2d group_moved(const Model &model, const Calibration &built, const CalibrationResolved &resolved)
{
    const CalibrationResolved &before = built.resolved();
    const std::vector<ObjectID> &ids = built.object_ids();
    if (!before.laid || before.rotation == resolved.rotation || ids.empty() ||
        before.laid->bed_lowest != resolved.layout.bed_lowest ||
        before.laid->bed_highest != resolved.layout.bed_highest || calibration_places(resolved).size() != ids.size())
        return Vec2d::Zero();

    std::vector<Vec2d> on_plate;
    on_plate.reserve(ids.size());
    for (const ObjectID &id : ids)
    {
        const auto found = std::find_if(model.objects.begin(), model.objects.end(),
                                        [&id](const ModelObject *object) { return object->id() == id; });
        if (found == model.objects.end() || (*found)->instances.empty())
            return Vec2d::Zero();
        const Vec3d offset = (*found)->instances.front()->get_offset();
        on_plate.emplace_back(offset.x(), offset.y());
    }

    // The places the layout gave them, by the function that placed them. A test stopped over its objects has no bands,
    // so it is given one for each object.
    CalibrationResolved as_laid = before;
    as_laid.layout = *before.laid;
    if (as_laid.bands.empty())
        as_laid.bands.resize(ids.size());
    const std::vector<Vec2d> laid_places = calibration_places(as_laid);
    if (laid_places.size() != ids.size())
        return Vec2d::Zero();
    return middle_of(on_plate) - middle_of(laid_places);
}

} // namespace

CalibrationBuildResult build_calibration_objects(Model &model, const CalibrationRecipe &recipe,
                                                 const CalibrationResolved &resolved,
                                                 const std::vector<ObjectID> &previous_ids, bool keep_places,
                                                 const Vec2d &moved)
{
    // Everything that can fail is made before the model is touched, so a refusal changes no object. The guards come
    // first, so a guard is never reported as a missing font and no font is read for a test that is not built.
    CalibrationBuildResult result;
    DynamicPrintConfig config;
    if (std::optional<std::string> field = guard_field(recipe, resolved, config))
    {
        result.refused = guard_refusal(std::move(*field));
        return result;
    }
    TowerBody body = make_body(recipe, resolved);
    std::optional<std::vector<NumberMesh>> numbers = make_numbers(recipe, resolved, body.shift);
    if (!numbers)
    {
        DBG_COUNT_LOAD("CAL_FONT_UNREADABLE");
        result.refused = CalibrationCause{CalibrationCode::font_unreadable, {}};
        return result;
    }
    if (!resolved.marks.empty())
    {
        // How many layers a ridge has on this build, and the ridge's numbers as this build has them
        const CalibrationMark &first = resolved.marks.front();
        const long ridge_layers = resolved.layer_height > 0.
                                      ? std::lround((first.upper_mm - first.lower_mm) / resolved.layer_height)
                                      : 0;
        DBG_COUNT_LOAD("CAL_MARKS_BUILT");
        dbg_log(DBG_PERIMETERS, 0., "CALMARK", "bands=%d layers=%ld out=%s set=%s;%d", int(resolved.marks.size()),
                ridge_layers, calibration_number_token(resolved.mark_out).c_str(),
                calibration_number_token(CAL_RIDGE.out_of_wall).c_str(), CAL_RIDGE.layers);
        if (body.copies > 0)
            log_stack_laid(body);
    }
    // Every body with ridges but a box tower carries them as a part of its own, cut from the body's mesh as built, its
    // marks counted from the body's bottom. calibration_ridges writes the [CALRIDGE] line.
    indexed_triangle_set ridges;
    if (!resolved.marks.empty() && !box_tower(recipe))
        ridges = calibration_ridges(body.mesh, lowest_z(body.mesh), resolved.marks, resolved.layer_height,
                                    resolved.mark_out);
    // A body with seam spots gets their lines from its mesh as built, before the mesh is handed to the object
    std::vector<SeamPaint> seams = seam_lines(body.mesh, resolved);
    // A body built from a file's meshes takes the seam paint they carry
    const std::vector<PaintLayer> paint_layers = file_paint_layers(recipe, resolved);
    FilePaint file_paint;
    std::vector<HeightRange> ranges = height_ranges(resolved);

    // A sweep by copy prints each value on an object of its own; every other test is one object
    const bool by_copy = resolved.sweep == CalibrationSweep::SettingByCopy;
    const size_t count = by_copy ? resolved.bands.size() : 1;

    // With keep_places, each new object keeps the footprint's center of the object it replaces, in the order of
    // previous_ids, when every one of them is still in the model with an instance and as many objects are built as are
    // removed. The order of the model's objects is never read.
    std::vector<Vec2d> places;
    if (keep_places && previous_ids.size() == count)
        for (const ObjectID &id : previous_ids)
        {
            const auto found = std::find_if(model.objects.begin(), model.objects.end(),
                                            [&id](const ModelObject *object) { return object->id() == id; });
            if (found == model.objects.end() || (*found)->instances.empty())
                break;
            const Vec3d offset = (*found)->instances.front()->get_offset();
            places.emplace_back(offset.x(), offset.y());
        }
    if (places.size() == count)
    {
        // The objects being replaced were built by the model's calibration, so their footprints' centers are its
        // footprint_center from their origins. Unturned, both centers are the origin and the offsets stay as they are.
        Vec2d built_center = Vec2d::Zero();
        if (model.calibration() != nullptr)
            built_center = model.calibration()->resolved().footprint_center;
        const Vec2d shift = built_center - resolved.footprint_center;
        if (shift != Vec2d::Zero())
            for (Vec2d &place : places)
                place += shift;
        DBG_COUNT_LOAD("CAL_PLACES_KEPT");
    }
    else
    {
        places = calibration_places(resolved);
        // A group the user moved together stays where it was put when a changed rotation lays it out again
        if (moved != Vec2d::Zero())
        {
            for (Vec2d &place : places)
                place += moved;
            DBG_COUNT_LOAD("CAL_PLACES_MOVED");
        }
        DBG_COUNT_LOAD("CAL_GRID_LAID");
    }
    for (const ObjectID &id : previous_ids)
        model.delete_object(id);

    const TriangleMesh body_mesh(std::move(body.mesh));
    std::optional<TriangleMesh> ridges_mesh;
    if (!ridges.indices.empty())
        ridges_mesh.emplace(std::move(ridges));
    // A raised number prints as a part of its object, and an engraved one is cut out of it
    const bool raised = recipe.labels && recipe.labels->mode == CalibrationLabelMode::Raise;
    const ModelVolumeType number_type = raised ? ModelVolumeType::MODEL_PART : ModelVolumeType::NEGATIVE_VOLUME;
    // The id of the test as it was opened, which names the object it was opened with, so that a label line in the
    // G-code says which object was printed
    const std::string offering = calibration_offering_id(recipe);
    // The first object's parts, whose seam paint every later object copies
    const ModelVolume *first_body = nullptr;
    const ModelVolume *first_ridges = nullptr;
    for (size_t k = 0; k < count; ++k)
    {
        // Named by the offering's id, a dot and its number counted from 1, so the default file name begins with the
        // test's id
        ModelObject *object = model.add_object();
        object->name = offering + "." + std::to_string(k + 1);

        // The body as make_body placed it on the object's origin, as a loaded object is
        ModelVolume *body_volume = object->add_volume(body_mesh);
        body_volume->name = object->name;
        // The ridges print as a part of the body with no settings of their own, so the slicer joins the two on every
        // layer as one region. A body whose cut gave no ridge gets no part.
        ModelVolume *ridges_volume = nullptr;
        if (ridges_mesh)
        {
            ridges_volume = object->add_volume(*ridges_mesh);
            // TRN: The name, in the object list, of the part of a calibration test that holds the ridges on its
            // outside wall, one at the start of each band.
            ridges_volume->name = _u8L("Ridges");
        }
        // The file's seam paint is laid on the first object's body, and each seam line on its body and Ridges part, over
        // the file's paint and the lines before it as a stroke of the painting tool goes over a part's paint. Every
        // object's parts are the same meshes moved the same way, so each later object carries the same paint.
        if (k == 0)
        {
            if (!paint_layers.empty())
            {
                const auto started = std::chrono::steady_clock::now();
                for (const PaintLayer &layer : paint_layers)
                    file_paint.painted += calibration_set_seam_paint(*body_volume, *layer.paint, layer.first,
                                                                     layer.step, layer.copies);
                file_paint.took += std::chrono::steady_clock::now() - started;
            }
            for (SeamPaint &seam : seams)
                if (seam.line)
                {
                    const auto started = std::chrono::steady_clock::now();
                    for (ModelVolume *part : {body_volume, ridges_volume})
                        if (part != nullptr)
                        {
                            seam.triangles += calibration_paint_seam_line(*part, *seam.line, CAL_SEAM_LINE_MM);
                            ++seam.parts;
                        }
                    seam.took += std::chrono::steady_clock::now() - started;
                }
            first_body = body_volume;
            first_ridges = ridges_volume;
        }
        else
        {
            if (!first_body->seam_facets.empty())
                body_volume->seam_facets.assign(first_body->seam_facets);
            if (ridges_volume != nullptr && first_ridges != nullptr && !first_ridges->seam_facets.empty())
                ridges_volume->seam_facets.assign(first_ridges->seam_facets);
        }
        // A copy carries the number of its own value, and a test of one object every number
        for (NumberMesh &number : *numbers)
            if (!by_copy || number.band == k)
            {
                ModelVolume *volume = object->add_volume(TriangleMesh(std::move(number.mesh)), number_type);
                volume->name = number.text;
            }

        DynamicPrintConfig object_config = config;
        // A copy carries its value of the swept key from the second layer up on a height range of its own, or, where
        // no range can carry the key, on the object from the first layer up; the guards refused a key that takes no
        // number
        const bool copy_on_range = by_copy && resolved.bands_from_second_layer;
        if (by_copy && !copy_on_range)
            if (std::unique_ptr<ConfigOption> option = swept_option(resolved.swept, resolved.bands[k].value))
                object_config.set_key_value(resolved.swept, option.release());
        object->config.assign_config(std::move(object_config));
        for (HeightRange &range : ranges)
            object->layer_config_ranges[range.range].assign_config(std::move(range.config));
        if (copy_on_range)
        {
            HeightRange range = copy_range(resolved, resolved.bands[k].value);
            object->layer_config_ranges[range.range].assign_config(std::move(range.config));
        }

        // Its bottom on the bed. A turned test turns each object about Z on its origin; an unturned one sets no turn.
        ModelInstance *instance = object->add_instance();
        const Vec3d place(places[k].x(), places[k].y(), body.lift);
        if (resolved.rotation != 0.)
            instance->set_transformation(Geometry::Transformation(turned_instance(place, resolved.rotation)));
        else
            instance->set_offset(place);
        object->invalidate_bounding_box();

        result.object_ids.push_back(object->id());
    }
    for (size_t s = 0; s < seams.size(); ++s)
        log_seam_paint(resolved.seam_spots[s], seams[s]);
    if (!paint_layers.empty())
        log_file_paint(recipe, resolved, paint_layers, count, file_paint);
    return result;
}

bool calibration_build_differs(const CalibrationRecipe &recipe, const CalibrationResolved &a,
                               const CalibrationResolved &b)
{
    // The layout says where the objects are built; laid says only where they were, so it is not compared
    if (a.overrides != b.overrides || a.extruder != b.extruder || a.sweep != b.sweep || a.swept != b.swept ||
        a.body_size != b.body_size || a.body_scale != b.body_scale || a.size_why != b.size_why ||
        a.size_wanted != b.size_wanted || a.size_needed != b.size_needed || a.layout != b.layout ||
        a.drawn != b.drawn || a.layer_height != b.layer_height ||
        a.bands_from_second_layer != b.bands_from_second_layer || (!a.bands_from_second_layer && a.base != b.base) ||
        a.bands.size() != b.bands.size())
        return true;
    // A copy whose value starts on the second layer has a height range from the first layer's top
    if (a.sweep == CalibrationSweep::SettingByCopy && a.bands_from_second_layer &&
        a.first_layer_height != b.first_layer_height)
        return true;
    // A number on the bottom face is cut up to a layer's top counted from the bed, so the first layer's height sets
    // its depth
    const bool on_bottom = recipe.labels && recipe.labels->anchor &&
                           recipe.labels->anchor->face == CalibrationFace::MinusZ;
    if (on_bottom && a.first_layer_height != b.first_layer_height)
        return true;
    // The ridges are in the body's mesh or a part beside it
    if (a.marks != b.marks || a.mark_out != b.mark_out)
        return true;
    // The seam spots are where the lines are painted up the body
    if (a.seam_spots != b.seam_spots)
        return true;
    // The rotation turns each object's instance, and the footprint sets where the objects stand
    if (a.rotation != b.rotation || a.footprint != b.footprint)
        return true;
    // A sweep by height or by copy carries each value on the objects, and the numbers carry what is shown. A flow test's
    // ranges carry each band's bead, whose width and speed can move with every bound in place.
    const bool flow = a.sweep == CalibrationSweep::FlowByHeight;
    const bool values = a.sweep == CalibrationSweep::SettingByHeight || a.sweep == CalibrationSweep::SettingByCopy ||
                        flow;
    const bool shown = recipe.labels.has_value();
    for (size_t band = 0; band < a.bands.size(); ++band)
    {
        const CalibrationBand &x = a.bands[band];
        const CalibrationBand &y = b.bands[band];
        if (x.lower_mm != y.lower_mm || x.upper_mm != y.upper_mm || (values && x.value != y.value) ||
            (shown && x.shown != y.shown))
            return true;
        if (flow && (x.width != y.width || x.layer_height != y.layer_height || x.speed != y.speed))
            return true;
    }
    return false;
}

bool update_calibration(Model &model, std::shared_ptr<const CalibrationRecipe> file,
                        const CalibrationCommitted &committed, const DynamicPrintConfig &presets)
{
    // The calibration reads its recipe everywhere, so a caller without one is wrong and is counted. A copy made for a
    // firmware is never a file: stored as one, it would lose the file's other builds at the next update.
    if (file == nullptr || file->in_force_copy)
    {
        raise_guard();
        return false;
    }
    // The test is resolved and built with the recipe in force for these presets and this build, which is the file
    // itself for a plain sweep
    const std::shared_ptr<const CalibrationRecipe> recipe = calibration_recipe_in_force(file, presets, committed);
    if (recipe == nullptr)
    {
        raise_guard();
        return false;
    }

    CalibrationResolveResult resolve = resolve_calibration(*recipe, committed, presets, file.get());
    CalibrationResolved resolved = std::move(resolve.resolved);
    std::vector<CalibrationCause> causes = std::move(resolve.causes);

    const CalibrationPtr current = model.calibration();
    std::vector<ObjectID> object_ids = current ? current->object_ids() : std::vector<ObjectID>();
    // The build part leaves out what the builder reads from the recipe itself, so another recipe object builds again: a
    // file read again, or the file's copy for another build, once, when the build in force changes
    const bool other_recipe = current != nullptr && current->recipe_ptr() != recipe;
    const bool build_differs = current == nullptr || calibration_build_differs(*recipe, current->resolved(), resolved);
    // Objects that stay on the plate keep the turn they were built with and the footprint it gives them, so the next
    // build reads where their footprints stand and whether the rotation changed
    const bool objects_stay = current != nullptr && !current->object_ids().empty();
    const auto keep_built_turn = [&current, &resolved]()
    {
        resolved.rotation = current->resolved().rotation;
        resolved.footprint = current->resolved().footprint;
        resolved.footprint_center = current->resolved().footprint_center;
    };
    bool replaced = false;
    if (stops_build(causes))
    {
        // Stored with its bands, the calibration would look built and the next update would not build again
        resolved.bands.clear();
        // The objects stay on the plate as they were built, so the calibration lists the overrides they carry
        if (objects_stay)
        {
            resolved.overrides = current->resolved().overrides;
            keep_built_turn();
        }
    }
    else if (build_differs || other_recipe)
    {
        // The objects keep their places when the layout they were placed by is the one the new test is laid out by, so
        // a changed value keeps them and a changed count, bed or margin lays them out again. A changed rotation that
        // lays them out again keeps a group the user moved where it stands.
        const bool keep_places = current != nullptr && current->resolved().laid == resolved.layout;
        Vec2d moved = Vec2d::Zero();
        if (current != nullptr && !keep_places)
            moved = group_moved(model, *current, resolved);
        CalibrationBuildResult built = build_calibration_objects(model, *recipe, resolved, object_ids, keep_places,
                                                                 moved);
        if (built.refused)
        {
            causes.push_back(std::move(*built.refused));
            resolved.bands.clear();
            if (objects_stay)
                keep_built_turn();
        }
        else
        {
            object_ids = std::move(built.object_ids);
            replaced = true;
            // Built for another file object alone: a caller that reads its file again rebuilds at every update. A
            // change of the build in force builds the same file's other copy and is not counted.
            if (!build_differs && current->file_ptr() != file)
                DBG_COUNT_LOAD("CAL_REBUILT_FOR_RECIPE");
        }
    }

    // The pattern the plate's objects were built from, and the layout they were placed by
    resolved.drawn_built = replaced ? resolved.drawn : current ? current->resolved().drawn_built : std::nullopt;
    resolved.laid = replaced  ? std::optional<CalibrationLayout>(resolved.layout)
                    : current ? current->resolved().laid
                              : std::nullopt;

    // Stored with the file beside the recipe in force, so that the next update starts from the file again
    auto updated = std::make_shared<const Calibration>(recipe, committed, std::move(resolved), std::move(causes),
                                                       std::move(object_ids), file);
    // An equal calibration keeps the model's pointer, so that a print that has it sees no change
    const bool same = current != nullptr && current->recipe_ptr() == updated->recipe_ptr() &&
                      current->file_ptr() == updated->file_ptr() && current->equal_for_print(*updated) &&
                      current->object_ids() == updated->object_ids();
    if (!same)
        model.set_calibration(std::move(updated));
    return replaced;
}

} // namespace Luminary
