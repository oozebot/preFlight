///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationPlate.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/model/custom_gcode/CustomGCode.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/toolpath/drawn/DrawnMesh.hpp"
#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <boost/format.hpp>
#include <fast_float.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

// ---- typed values

bool blank(char c)
{
    return c == ' ' || c == '\t';
}

// ---- the fields a test takes over

// The row of the state a test sweeps; none where the test sweeps no state the table has
const CalibrationStateRow *swept_state(const CalibrationResolved &resolved)
{
    if (resolved.sweep != CalibrationSweep::State)
        return nullptr;
    const std::vector<CalibrationStateRow> &states = calibration_states();
    const auto state = std::find_if(states.begin(), states.end(),
                                    [&resolved](const CalibrationStateRow &row) { return resolved.swept == row.name; });
    return state == states.end() ? nullptr : &*state;
}

// A field a test's result is typed into, which the test never takes over: the two of a speed test, and the one of the
// state the open test sweeps. A retraction test may hold the other state's field, which it does take over.
bool result_field(std::string_view key, const CalibrationResolved &resolved)
{
    if (key == "filament_max_volumetric_flow" || key == "filament_max_volumetric_flow_high_flow")
        return true;
    const CalibrationStateRow *state = swept_state(resolved);
    return state != nullptr && key == state->result_key;
}

// The printer's setting a filament's override of a retraction setting takes the place of: the same key without its
// prefix. None for any other key.
std::optional<std::string> overridden_printer_key(const std::string &key)
{
    static const std::string prefix = "filament_";
    if (key.rfind(prefix, 0) != 0)
        return std::nullopt;
    const std::string printer = key.substr(prefix.size());
    const std::vector<std::string> &retract_keys = print_config_def.extruder_retract_keys();
    if (std::find(retract_keys.begin(), retract_keys.end(), printer) == retract_keys.end())
        return std::nullopt;
    return printer;
}

std::string switch_text(bool on)
{
    return on ? _u8L("on") : _u8L("off");
}

// The value put into the sentence in one pass, so that a percent sign in the value is never read as a placeholder
std::string own_value_text(const std::string &value)
{
    boost::format message;
    message.exceptions(boost::io::no_error_bits);
    message.parse(_u8L("Ignored while this test is open. The test uses its own value: %1%."));
    message % value;
    return message.str();
}

std::string each_band_text()
{
    return _u8L("Ignored while this test is open. The test uses a different value in each band.");
}

std::string each_object_text()
{
    return _u8L("Ignored while this test is open. The test uses a different value for each object.");
}

std::string not_used_text()
{
    return _u8L("Ignored while this test is open. This test does not use this setting.");
}

// A key the engine sets on a drawn body's objects that acts on nothing a drawn test prints
bool unused_by_drawn_body(const std::string &key)
{
    const std::vector<CalibrationDrawnKey> &keys = calibration_drawn_keys();
    return std::any_of(keys.begin(), keys.end(),
                       [&key](const CalibrationDrawnKey &drawn) { return drawn.unused && drawn.key == key; });
}

// A vector key's type as the type of one of its values
ConfigOptionType value_type(const ConfigOptionDef &def)
{
    return ConfigOptionType(def.type & ~coVectorType);
}

const CalibrationPrintKey *print_key(const std::string &key)
{
    for (const CalibrationPrintKey &row : calibration_print_keys())
        if (key == row.key)
            return &row;
    return nullptr;
}

// ---- the plate's seal

// A number rounded to `decimals` places, with its trailing zeros removed and no sign on a zero, so that values that are
// equal at that rounding are written the same in every locale
std::string rounded(double value, int decimals)
{
    long long scale = 1;
    for (int i = 0; i < decimals; ++i)
        scale *= 10;
    const double scaled = value * double(scale);
    // Past a whole number of 64 bits, or not finite: as a cause writes a number
    if (!std::isfinite(scaled) || std::abs(scaled) >= 9e18)
        return calibration_number_token(value);
    const long long whole = std::llround(scaled);
    const unsigned long long magnitude = whole < 0 ? 0ull - (unsigned long long) whole : (unsigned long long) whole;
    std::string text = std::to_string(magnitude / (unsigned long long) scale);
    if (const unsigned long long fraction = magnitude % (unsigned long long) scale; fraction != 0)
    {
        std::string digits = std::to_string(fraction);
        digits.insert(0, size_t(decimals) - digits.size(), '0');
        digits.erase(digits.find_last_not_of('0') + 1);
        text += "." + digits;
    }
    return whole < 0 ? "-" + text : text;
}

// A float of the mesh's statistics, written so that it reads back as the same float
std::string exact(float value)
{
    if (value == 0.f)
        return "0";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << value;
    return out.str();
}

std::string yes_no(bool value)
{
    return value ? "yes" : "no";
}

// One line per key of a configuration, in the order of its keys, each value as serialized
void config_lines(std::vector<std::string> &seal, const std::string &head, const ModelConfig &config)
{
    for (auto it = config.cbegin(); it != config.cend(); ++it)
        seal.push_back(head + " " + it->first + "=" + it->second->serialize());
}

// Every kind of paint the volume carries, or none
std::string paint_text(const ModelVolume &volume)
{
    std::string kinds;
    const auto add = [&kinds](const FacetsAnnotation &facets, const char *kind)
    {
        if (!facets.empty())
            kinds += (kinds.empty() ? "" : " ") + std::string(kind);
    };
    add(volume.supported_facets, "supports");
    add(volume.seam_facets, "seam");
    add(volume.mm_segmentation_facets, "multimaterial");
    add(volume.fuzzy_skin_facets, "fuzzy_skin");
    add(volume.counterbore_bridge_facets, "counterbore_bridge");
    add(volume.color_mixing_facets, "color_mixing");
    return kinds.empty() ? std::string("none") : kinds;
}

// Whether the instance's lowest point is on the bed, within the application's own threshold, else its height to the
// thousandth of a mm. The lowest point is read from the model parts alone, so an object with none has no lowest point.
std::string lowest_text(const ModelObject &object, size_t instance)
{
    if (std::none_of(object.volumes.begin(), object.volumes.end(),
                     [](const ModelVolume *volume) { return volume->is_model_part(); }))
        return "none";
    const double lowest = object.get_instance_min_z(instance);
    if (lowest >= double(SINKING_Z_THRESHOLD) && lowest <= -double(SINKING_Z_THRESHOLD))
        return "on bed";
    return rounded(lowest, 3);
}

void object_lines(std::vector<std::string> &seal, const std::string &head, const ModelObject &object)
{
    seal.push_back(head + " name " + object.name);
    seal.push_back(head + " printable " + yes_no(object.printable));
    config_lines(seal, head + " config", object.config);
    for (const auto &[range, config] : object.layer_config_ranges)
    {
        const std::string range_head = head + " range " + calibration_number_token(range.first) + " " +
                                       calibration_number_token(range.second);
        seal.push_back(range_head);
        config_lines(seal, range_head, config);
    }
    seal.push_back(head + " layer height profile " +
                   (object.layer_height_profile.empty()
                        ? std::string("none")
                        : std::to_string(object.layer_height_profile.get().size()) + " values"));
    seal.push_back(head + " brim points " + std::to_string(object.brim_points.size()));

    for (size_t i = 0; i < object.volumes.size(); ++i)
    {
        const ModelVolume &volume = *object.volumes[i];
        const std::string volume_head = head + " volume " + std::to_string(i + 1);
        seal.push_back(volume_head + " type " + ModelVolume::type_to_string(volume.type()));
        const TriangleMesh &mesh = volume.mesh();
        seal.push_back(volume_head + " triangles " + std::to_string(mesh.its.indices.size()));
        seal.push_back(volume_head + " vertices " + std::to_string(mesh.its.vertices.size()));
        const TriangleMeshStats &stats = mesh.stats();
        seal.push_back(volume_head + " mesh volume " + exact(stats.volume));
        seal.push_back(volume_head + " box " + exact(stats.min.x()) + " " + exact(stats.min.y()) + " " +
                       exact(stats.min.z()) + " " + exact(stats.max.x()) + " " + exact(stats.max.y()) + " " +
                       exact(stats.max.z()));
        // Its place in the object with the rest of its transformation, rounded as an instance's matrix is
        std::string matrix = volume_head + " matrix";
        const Transform3d &transformation = volume.get_matrix();
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 4; ++column)
                matrix += " " + rounded(transformation.matrix()(row, column), 9);
        seal.push_back(matrix);
        config_lines(seal, volume_head + " config", volume.config);
        seal.push_back(volume_head + " paint " + paint_text(volume));
    }

    for (size_t i = 0; i < object.instances.size(); ++i)
    {
        const ModelInstance &instance = *object.instances[i];
        const std::string instance_head = head + " instance " + std::to_string(i + 1);
        // Rounded so that an arrange without rotation, which composes the matrix again, changes no line
        std::string matrix = instance_head + " matrix";
        const Transform3d linear = instance.get_matrix_no_offset();
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                matrix += " " + rounded(linear.matrix()(row, column), 9);
        seal.push_back(matrix);
        seal.push_back(instance_head + " lowest " + lowest_text(object, i));
        seal.push_back(instance_head + " printable " + yes_no(instance.printable));
    }
}

// The per-height custom G-code items of every bed together
size_t custom_gcode_items(const Model &model)
{
    size_t items = 0;
    for (const CustomGCode::Info &bed : model.get_custom_gcode_per_print_z_vector())
        items += bed.gcodes.size();
    return items;
}

} // namespace

// ---- typed values

std::optional<double> calibration_parse_number(std::string_view text)
{
    size_t first = 0;
    size_t last = text.size();
    while (first < last && blank(text[first]))
        ++first;
    while (last > first && blank(text[last - 1]))
        --last;

    // The number with its separator as a point, read in the C locale once every character is known
    std::string number;
    bool digit = false;
    bool separator = false;
    for (size_t i = first; i < last; ++i)
    {
        const char c = text[i];
        const bool sign = (c == '+' || c == '-') && i == first;
        if (c >= '0' && c <= '9')
            digit = true;
        else if ((c == '.' || c == ',') && !separator)
            separator = true;
        else if (!sign)
            return std::nullopt;
        number += c == ',' ? '.' : c;
    }
    if (!digit)
        return std::nullopt;

    std::istringstream in(number);
    in.imbue(std::locale::classic());
    double value = 0.;
    in >> value;
    if (in.fail() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

std::optional<double> calibration_parse_percent(std::string_view text)
{
    size_t last = text.size();
    while (last > 0 && blank(text[last - 1]))
        --last;
    if (last == 0 || text[last - 1] != '%')
        return std::nullopt;
    // What stands before the sign is read as a typed number is, so both take the same texts
    const std::string_view typed = text.substr(0, last - 1);
    if (!calibration_parse_number(typed))
        return std::nullopt;

    // The same digits with the point moved two places left: an exponent of -2 on the decimal, never a division by 100,
    // which rounds twice. from_chars takes no plus sign in front, so it is left out.
    std::string digits;
    for (const char c : typed)
        if (!blank(c) && c != '+')
            digits += c == ',' ? '.' : c;
    digits += "e-2";
    double value = 0.;
    const char *end = digits.data() + digits.size();
    const auto read = fast_float::from_chars(digits.data(), end, value);
    if (read.ec != std::errc() || read.ptr != end || !std::isfinite(value))
        return std::nullopt;
    return value;
}

CalibrationCommitted calibration_with_typed(const CalibrationCommitted &committed, const std::string &id,
                                            std::string_view text)
{
    CalibrationParamValue entry;
    entry.id = id;
    entry.edited = true;
    if (const std::optional<double> number = calibration_parse_number(text))
    {
        entry.value = *number;
    }
    else
    {
        // An entry with an empty text counts as a number, so an empty field is stored as one blank, which the resolver
        // reads as text that is not a number
        entry.text = text.empty() ? std::string(" ") : std::string(text);
    }

    CalibrationCommitted typed = committed;
    const auto it = std::find_if(typed.params.begin(), typed.params.end(),
                                 [&id](const CalibrationParamValue &param) { return param.id == id; });
    if (it != typed.params.end())
        *it = std::move(entry);
    else
        typed.params.push_back(std::move(entry));
    return typed;
}

CalibrationCommitted calibration_without(const CalibrationCommitted &committed, const std::string &id)
{
    CalibrationCommitted without = committed;
    without.params.erase(std::remove_if(without.params.begin(), without.params.end(),
                                        [&id](const CalibrationParamValue &param) { return param.id == id; }),
                         without.params.end());
    return without;
}

// ---- the fields a test takes over

std::vector<CalibrationFieldState> calibration_field_states(const Calibration &calibration)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const bool sweeps_setting = resolved.sweep == CalibrationSweep::SettingByHeight ||
                                resolved.sweep == CalibrationSweep::SettingByCopy;
    // A test swept by copy sets the swept setting on each object, and one swept by height in each band
    const std::string swept_text = resolved.sweep == CalibrationSweep::SettingByCopy ? each_object_text()
                                                                                     : each_band_text();
    std::vector<CalibrationFieldState> states;
    // A key is listed once, where a surface shows a row for it, and never for a field the result goes in
    const auto listable = [&states, &resolved](const std::string &key)
    {
        return !key.empty() && !result_field(key, resolved) && find_setting_row(key) != nullptr &&
               std::none_of(states.begin(), states.end(),
                            [&key](const CalibrationFieldState &state) { return state.key == key; });
    };

    // A drawn test's body prints none of its own walls, layers or fill, so six of the keys the engine sets on it are not
    // used
    const bool drawn = calibration.recipe_ptr() != nullptr &&
                       calibration.recipe().body.kind == CalibrationBodyKind::Paths;
    for (const CalibrationObjectOverride &entry : resolved.overrides)
        if (listable(entry.key))
        {
            std::string text;
            if (sweeps_setting && entry.key == resolved.swept)
                text = swept_text;
            else if (drawn && unused_by_drawn_body(entry.key))
                text = not_used_text();
            else
                text = own_value_text(calibration_object_value_text(entry));
            states.push_back({entry.key, CalibrationPreset::Print, -1, std::move(text)});
        }
    if (sweeps_setting && listable(resolved.swept))
        states.push_back({resolved.swept, CalibrationPreset::Print, -1, swept_text});
    // A state takes the place of the printer's setting at the test's extruder, whose field gets the text of the bands;
    // the filament's override, where the result goes, is left free
    if (const CalibrationStateRow *state = swept_state(resolved))
        for (const char *key : state->replaces)
        {
            const SettingRow *row = find_setting_row(key);
            if (row != nullptr && (row->presets & SettingPresetPrinter) != 0 && listable(key))
                states.push_back({key, CalibrationPreset::Printer, resolved.extruder, each_band_text()});
        }
    for (const CalibrationPrintOverride &entry : resolved.print_overrides)
    {
        // Every print override the resolver writes is a key of the compiled list, which says which preset the key
        // belongs to
        const CalibrationPrintKey *row = print_key(entry.key);
        if (row == nullptr || !listable(entry.key))
            continue;
        const int extruder = row->at_tool ? entry.index : -1;
        const std::string text = own_value_text(calibration_print_value_text(entry));
        states.push_back({entry.key, row->preset, extruder, text});
        // The printer's field of a retraction setting the filament overrides is ignored as well
        if (const std::optional<std::string> printer = overridden_printer_key(entry.key); printer && listable(*printer))
            states.push_back({*printer, CalibrationPreset::Printer, extruder, text});
    }
    return states;
}

std::string calibration_object_value_text(const CalibrationObjectOverride &entry)
{
    const ConfigOptionDef *def = print_config_def.get(entry.key);
    if (def == nullptr)
        return entry.value;
    const ConfigOptionType type = value_type(*def);
    if (type == coBool)
        return switch_text(entry.value == "1");
    // A choice by its translated label
    if (type == coEnum && def->enum_def)
        if (const std::optional<int> index = def->enum_def->value_to_index(entry.value))
            return I18N::translate(def->enum_def->label(*index));
    return entry.value;
}

std::string calibration_print_value_text(const CalibrationPrintOverride &entry)
{
    const ConfigOptionDef *def = print_config_def.get(entry.key);
    // An option refuses to write a number that is not finite; a cause writes it as a word
    if (def == nullptr || !std::isfinite(entry.value))
        return calibration_number_token(entry.value);
    switch (value_type(*def))
    {
    case coBool:
        return switch_text(entry.value != 0.);
    case coInt:
        return ConfigOptionInt(int(std::lround(entry.value))).serialize();
    case coFloat:
        return ConfigOptionFloat(entry.value).serialize();
    case coPercent:
        return ConfigOptionPercent(entry.value).serialize();
    case coFloatOrPercent:
        return ConfigOptionFloatOrPercent(entry.value, false).serialize();
    default:
        return calibration_number_token(entry.value);
    }
}

// ---- the notice

std::vector<CalibrationNoticeLine> calibration_notice_lines(const Calibration &calibration,
                                                            const std::vector<CalibrationCause> &causes,
                                                            const std::vector<CalibrationCheckObject> &objects,
                                                            const std::string &language, bool guard_rose)
{
    const CalibrationRecipe *recipe = calibration.recipe_ptr().get();
    std::vector<bool> named(objects.size(), false);
    std::vector<CalibrationNoticeLine> lines;
    lines.reserve(causes.size());
    for (const CalibrationCause &cause : causes)
    {
        CalibrationNoticeLine line{cause, std::string()};
        if (guard_rose && cause.code == CalibrationCode::not_in_this_build)
            line.text = _u8L("This test could not be built because of an internal error. Please email "
                             "support@ooze.bot with the test's name and the values you entered.");
        else if (cause.code == CalibrationCode::foreign_object)
        {
            // Take the first object that no earlier line has used, that the test does not own and whose name, written
            // as a token, matches the cause's token
            const std::string token = cause.args.empty() ? std::string() : cause.args.front();
            CalibrationCause shown = cause;
            size_t i = 0;
            while (i < objects.size() &&
                   (named[i] || calibration.owns(objects[i].id) || calibration_token(objects[i].name) != token))
                ++i;
            if (i < objects.size())
            {
                named[i] = true;
                shown.args.front() = objects[i].name;
            }
            else
            {
                // A guard: the line keeps the token, which is its reason
                DBG_COUNT_LOAD("CAL_NOTICE_NAME_MISSING");
            }
            line.text = calibration_reason_text(shown, recipe, language);
        }
        else
            line.text = calibration_reason_text(cause, recipe, language);
        lines.push_back(std::move(line));
    }
    return lines;
}

// ---- the plate's seal

std::vector<std::string> calibration_plate_seal(const Model &model, const Calibration &calibration)
{
    std::vector<std::string> seal;
    const std::vector<ObjectID> &ids = calibration.object_ids();
    for (size_t i = 0; i < ids.size(); ++i)
    {
        // Each line starts with the object's place in the calibration's list of objects, so that the lines of two
        // objects with the same facts still differ
        const std::string head = "object " + std::to_string(i + 1);
        const auto held = std::find_if(model.objects.begin(), model.objects.end(),
                                       [&ids, i](const ModelObject *object) { return object->id() == ids[i]; });
        if (held == model.objects.end())
            seal.push_back(head + " not held");
        else
            object_lines(seal, head, **held);
    }
    seal.push_back("custom gcode items " + std::to_string(custom_gcode_items(model)));
    return seal;
}

std::string calibration_seal_difference(const std::vector<std::string> &built, const std::vector<std::string> &now)
{
    size_t at = 0;
    while (at < built.size() && at < now.size() && built[at] == now[at])
        ++at;
    if (at == built.size() && at == now.size())
        return std::string();
    if (at == now.size())
        return calibration_token(built[at]);
    // When the line of now appears later in built, a fact was taken out and the lines after it moved up, so the line
    // that is gone is the reason
    if (at < built.size() && std::find(built.begin() + std::ptrdiff_t(at) + 1, built.end(), now[at]) != built.end())
        return calibration_token(built[at]);
    return calibration_token(now[at]);
}

CalibrationPtr calibration_marked_for_rebuild(const Calibration &calibration)
{
    CalibrationResolved resolved = calibration.resolved();
    resolved.bands.clear();
    // The file goes with the member, so that the next update finds every build of the test again
    return std::make_shared<const Calibration>(calibration.recipe_ptr(), calibration.committed(), std::move(resolved),
                                               calibration.causes(), calibration.object_ids(), calibration.file_ptr());
}

// ---- what the 3D view shows

CalibrationShownMesh calibration_shown_mesh(const ModelObject &object, size_t volume)
{
    // Every volume of every project is asked, so a model with no test answers before anything else. The Preview loads
    // the print's copy of the object, which keeps the calibration and the object's id, so the test is found through
    // the object's own model.
    const Model *model = object.get_model();
    if (model == nullptr || model->calibration() == nullptr)
        return {};
    CalibrationShownMesh shown;
    const Calibration &calibration = *model->calibration();
    if (calibration.recipe_ptr() == nullptr || calibration.recipe().body.kind != CalibrationBodyKind::Paths ||
        !calibration.owns(object.id()))
        return shown;
    // The body is the one volume of the object that prints
    if (volume >= object.volumes.size() || !object.volumes[volume]->is_model_part())
        return shown;

    // The objects were built from drawn_built, which a stopping cause does not change
    const std::optional<DrawnInput> &built = calibration.resolved().drawn_built;
    const DrawnPattern pattern = built ? drawn_pattern(*built) : DrawnPattern();
    const DrawnMesh beads = drawn_pattern_mesh(pattern);
    if (beads.triangles.empty())
    {
        // The view then draws the volume's own box in the place of the pattern
        DBG_COUNT_LOAD("CAL_SHOWN_FALLBACK");
        shown.state = CalibrationShown::NoMesh;
        return shown;
    }

    // The beads stand on z 0 and the body is centred on the object's origin, so they move down by half its height
    double height = 0.;
    for (const double layer : pattern.heights)
        height += layer;
    const double half = 0.5 * height;
    shown.mesh.vertices.reserve(beads.vertices.size());
    for (const std::array<float, 3> &vertex : beads.vertices)
        shown.mesh.vertices.emplace_back(vertex[0], vertex[1], float(double(vertex[2]) - half));
    shown.mesh.indices.reserve(beads.triangles.size());
    for (const std::array<int, 3> &triangle : beads.triangles)
        shown.mesh.indices.emplace_back(triangle[0], triangle[1], triangle[2]);
    // The first 8 * boxes vertices are the segments' boxes, in their order, as the view reads them
    shown.boxes = beads.boxes;
    shown.state = CalibrationShown::Mesh;
    return shown;
}

} // namespace Luminary
