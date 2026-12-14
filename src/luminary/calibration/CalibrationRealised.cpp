///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationDrawn.hpp"
#include "CalibrationFlow.hpp"
#include "CalibrationOutline.hpp"
#include "CalibrationSchedule.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/gcode/writer/GCodeWriter.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/index/AABBTreeLines.hpp"
#include "luminary/geometry/primitives/Line.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/toolpath/extrusion/ExtrusionRole.hpp"

#include <fast_float.h>
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <iomanip>
#include <iterator>
#include <locale>
#include <map>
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

// A band passes when the feed rate expected of a wall role covers at least this share of that role's length
constexpr double CAL_REALISED_MIN_SHARE = 0.8;
// Two feed rates this close, in mm/min, are one: the writer rounds F to a whole number
constexpr double CAL_REALISED_FEED_TOLERANCE_MM_MIN = 0.5;
// A layer change line belongs to the layer whose print height is this close, in mm, to its ;Z:
constexpr double CAL_REALISED_Z_TOLERANCE_MM = 0.001;

// A flow test's layer has its band's height when the two are this close, in mm, and a band's first layer starts on its
// bound when its foot is this close to it
constexpr double CAL_FLOW_HEIGHT_TOLERANCE_MM = 0.001;
// The one layer of a flow test's tower whose top the slicer moved onto a whole millimeter is this far at most, in mm,
// from its band's height, and its top this close to the whole millimeter
constexpr double CAL_FLOW_MOVED_LAYER_MM = 0.006;
constexpr double CAL_FLOW_WHOLE_MM_TOLERANCE = 0.0005;
// A flow test's wall move longer than this, in mm, is read by itself; every wall move is read in its layer's total
constexpr double CAL_FLOW_MOVE_READ_MM = 0.5;
// How far, as a share, the volume a flow test's walls lay for each millimeter may be from the band's wall
constexpr double CAL_FLOW_VOLUME_TOLERANCE = 0.01;
// Takes up the doubles' last bits where a difference of heights is compared with a tolerance
constexpr double CAL_FLOW_SLACK_MM = 1e-9;

// The two wall roles a speed sweep is read by: the text of the role line, the speed key the generator takes the
// role's speed from, and the keyword a cause and a debug line carry
struct WallRole
{
    std::string_view type_line;
    const char *speed_key;
    const char *token;
};
constexpr size_t WALL_ROLE_COUNT = 2;
const WallRole WALL_ROLES[WALL_ROLE_COUNT] = {
    {"Perimeter", "perimeter_speed", "perimeter"},
    {"External perimeter", "external_perimeter_speed", "external_perimeter"},
};

bool is_checked_sweep(const CalibrationResolved &resolved)
{
    return resolved.speed_sweep && resolved.sweep == CalibrationSweep::SettingByHeight &&
           (resolved.swept == WALL_ROLES[0].speed_key || resolved.swept == WALL_ROLES[1].speed_key);
}

// A layer of the applied print: the height the ;Z: line after its layer change line shows, its band, and whether it
// is the first layer of its object
struct PrintLayer
{
    double print_z = 0.;
    int band = -1;
    bool first = false;
    bool mark = false; // the layer is in its band's mark
};

struct RoleTally
{
    std::map<double, double> length_by_feed; // mm/min to mm of XY length
    double length = 0.;
};

struct BandTally
{
    bool has_layer_above_first = false;
    // The region the band's first layer above its object's first prints with; null when none is found
    const PrintRegionConfig *config = nullptr;
    RoleTally roles[WALL_ROLE_COUNT];
};

// The configuration of the first model part's region in the layer range that contains slice_z, found the way the
// slicer finds it: the layer's slice height in single precision, with the lower bound of a layer range included and
// the upper excluded
const PrintRegionConfig *region_config_at(const PrintObject &object, coordf_t slice_z)
{
    const PrintObjectRegions *regions = object.shared_regions();
    if (regions == nullptr)
        return nullptr;
    const double z = double(float(slice_z));
    for (const PrintObjectRegions::LayerRangeRegions &range : regions->layer_ranges)
        if (z >= range.layer_height_range.first && z < range.layer_height_range.second)
        {
            for (const PrintObjectRegions::VolumeRegion &volume_region : range.volume_regions)
                if (volume_region.region != nullptr && volume_region.model_volume != nullptr &&
                    volume_region.model_volume->is_model_part())
                    return &volume_region.region->config();
            return nullptr;
        }
    return nullptr;
}

// True when the role's speed key is the swept key, or a percentage of it, directly or through other percentages.
// The keys decide, never the values, so a role is still compared when every band has the same speed
bool role_follows_sweep(const ConfigBase &config, const std::string &key, const std::string &swept)
{
    std::string at = key;
    // Each step follows a percentage to the key it is a share of; the definitions chain only a few deep
    for (int depth = 0; depth < 8; ++depth)
    {
        if (at == swept)
            return true;
        const ConfigOption *option = config.option(at);
        if (option == nullptr || option->type() != coFloatOrPercent ||
            !static_cast<const ConfigOptionFloatOrPercent *>(option)->percent)
            return false;
        const ConfigOptionDef *definition = config.def() != nullptr ? config.def()->get(at) : nullptr;
        if (definition == nullptr || definition->ratio_over.empty())
            return false;
        at = definition->ratio_over;
    }
    return false;
}

// The layer whose print height is nearest to z, when that is within the tolerance; layers are sorted by height
const PrintLayer *layer_at(const std::vector<PrintLayer> &layers, double z)
{
    const auto it = std::lower_bound(layers.begin(), layers.end(), z,
                                     [](const PrintLayer &layer, double value) { return layer.print_z < value; });
    const PrintLayer *nearest = nullptr;
    double nearest_distance = 0.;
    auto consider = [&](const PrintLayer &layer)
    {
        const double distance = std::abs(layer.print_z - z);
        if (distance <= CAL_REALISED_Z_TOLERANCE_MM && (nearest == nullptr || distance < nearest_distance))
        {
            nearest = &layer;
            nearest_distance = distance;
        }
    };
    if (it != layers.begin())
        consider(*std::prev(it));
    if (it != layers.end())
        consider(*it);
    return nearest;
}

bool parse_number(std::string_view text, double &value)
{
    if (text.empty())
        return false;
    const char *end = text.data() + text.size();
    const auto result = fast_float::from_chars(text.data(), end, value);
    return result.ec == std::errc() && result.ptr == end && std::isfinite(value);
}

bool is_space(char c)
{
    return c == ' ' || c == '\t';
}

char upper(char c)
{
    return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
}

// The command of one G-code line and its words. A word whose number does not read is left out, as the engine's
// own reader leaves it out.
struct GCodeWords
{
    char letter = 0; // G or M
    int number = -1;
    bool seen[26] = {};
    bool has[26] = {};
    double value[26] = {};

    bool has_word(char name) const { return name >= 'A' && name <= 'Z' && has[name - 'A']; }
    bool seen_word(char name) const { return name >= 'A' && name <= 'Z' && seen[name - 'A']; }
    double word(char name) const { return value[name - 'A']; }
};

// Reads the code of a line whose comment has been cut off. Returns false when its command is not a G or M command
// with a whole number.
bool read_words(std::string_view code, GCodeWords &words)
{
    size_t at = 0;
    auto next_word = [&]() -> std::string_view
    {
        while (at < code.size() && is_space(code[at]))
            ++at;
        const size_t begin = at;
        while (at < code.size() && !is_space(code[at]))
            ++at;
        return code.substr(begin, at - begin);
    };

    std::string_view command = next_word();
    // A line number before the command
    if (!command.empty() && upper(command.front()) == 'N')
        command = next_word();
    if (command.size() < 2)
        return false;
    words.letter = upper(command.front());
    if (words.letter != 'G' && words.letter != 'M')
        return false;
    int number = 0;
    for (size_t i = 1; i < command.size(); ++i)
    {
        if (command[i] < '0' || command[i] > '9')
            return false;
        number = number * 10 + (command[i] - '0');
        if (number > 100000)
            return false;
    }
    words.number = number;

    for (std::string_view word = next_word(); !word.empty(); word = next_word())
    {
        const char letter = upper(word.front());
        if (letter < 'A' || letter > 'Z')
            continue;
        const size_t index = size_t(letter - 'A');
        words.seen[index] = true;
        double value = 0.;
        if (parse_number(word.substr(1), value))
        {
            words.has[index] = true;
            words.value[index] = value;
        }
    }
    return true;
}

// The XY length of an arc from (x0, y0) to (x1, y1), by its centre offset I and J or its radius R
double arc_length(double x0, double y0, double x1, double y1, const GCodeWords &words, bool clockwise)
{
    const double chord = std::hypot(x1 - x0, y1 - y0);
    if (words.has_word('I') || words.has_word('J'))
    {
        const double cx = x0 + (words.has_word('I') ? words.word('I') : 0.);
        const double cy = y0 + (words.has_word('J') ? words.word('J') : 0.);
        const double radius = std::hypot(x0 - cx, y0 - cy);
        const double a0 = std::atan2(y0 - cy, x0 - cx);
        const double a1 = std::atan2(y1 - cy, x1 - cx);
        double sweep = clockwise ? a0 - a1 : a1 - a0;
        // An end on the start is a whole circle
        while (sweep <= 1e-12)
            sweep += 2. * PI;
        return radius * sweep;
    }
    if (words.has_word('R'))
    {
        const double radius = std::abs(words.word('R'));
        if (radius <= 0. || chord <= 0.)
            return chord;
        double sweep = 2. * std::asin(std::min(1., chord / (2. * radius)));
        // A negative radius asks for the arc longer than half a circle
        if (words.word('R') < 0.)
            sweep = 2. * PI - sweep;
        return radius * sweep;
    }
    return chord;
}

CalibrationCause unreadable(size_t band)
{
    return {CalibrationCode::realised_unreadable, {calibration_number_token(double(band + 1))}};
}

// The object's layers as generate_object_layers lists them, the bottom and the top of each in pairs; none, with the
// guard counter, for an object whose layer heights cannot be listed
std::optional<std::vector<coordf_t>> object_layers_of(const PrintObject &object)
{
    std::vector<coordf_t> profile;
    PrintObject::update_layer_height_profile(*object.model_object(), object.slicing_parameters(), profile);
    if (profile.empty())
    {
        // Guard: an applied print object always lists its layers
        DBG_COUNT("CAL_REALISED_NO_LAYERS");
        return std::nullopt;
    }
    return generate_object_layers(object.slicing_parameters(), profile);
}

// Raises CAL_REALISED_UNPLACED once and writes one debug line for the layer change lines whose height matches no
// layer of the print and that have extruding moves after them
void note_unplaced(size_t lines, double length, const std::string &first_z, double z_offset)
{
    DBG_COUNT("CAL_REALISED_UNPLACED");
    if (debug_enabled(DBG_PERIMETERS))
        dbg_log(DBG_PERIMETERS, 0., "CALREALZ", "lines=%d length=%s first_z=%s z_offset=%s", int(lines),
                calibration_number_token(length).c_str(), first_z.c_str(), calibration_number_token(z_offset).c_str());
}

// Counts each band or cell with a skipped move. Every reader raises this counter here and nowhere else.
void count_skipped()
{
    DBG_COUNT("CAL_REALISED_SKIPPED");
}

// Counts each band or cell with a move after a line whose value could not be read. Every reader raises this counter
// here and nowhere else.
void count_unread()
{
    DBG_COUNT("CAL_REALISED_UNREAD");
}

// Guard: every layer of an applied print falls in one of its regions, and this counts a layer that does not. Every
// reader raises this counter here and nowhere else.
void count_no_region()
{
    DBG_COUNT("CAL_REALISED_NO_REGION");
}

// ---- an action swept by height: the value in force is read from the commands in the G-code

bool is_command_sweep(const Calibration &calibration)
{
    return calibration.resolved().sweep == CalibrationSweep::Action && calibration.recipe_ptr() != nullptr &&
           calibration.recipe().sweep.axis == CalibrationAxis::Height;
}

// The swept state at a point in the G-code, as the commands before that point left it: the text of each argument of
// the row. A line read as Untold makes every argument unknown, and each stays unknown until a line sets it again.
struct HeldValue
{
    enum Kind
    {
        NoCommand, // no line read as Untold yet, and an argument that no line has set
        Value,     // every argument set
        Unknown    // an argument that no line has set since the last line read as Untold
    };
    Kind kind = NoCommand;
    std::vector<std::string> tokens; // one per argument of the row, as a cause carries it; empty while not set
    size_t line = 0;                 // Unknown: the number of the last line read as Untold, counted from 1

    bool operator==(const HeldValue &) const = default;
};

// The state before any line of the G-code is read, for a row of count arguments
HeldValue no_command(size_t count)
{
    HeldValue held;
    held.tokens.assign(count, std::string());
    return held;
}

// The why of a test swept by cell whose first layer has a ;CAL set line of the action, and of one whose first layer
// prints at another value than the pair in force at the test's extruder
constexpr const char *FIRST_LAYER_COMMAND = "first_layer_command";
constexpr const char *FIRST_LAYER_VALUE = "first_layer_value";

// True for an action whose first value the engine writes before the first layer change line: the pressure advance,
// which it writes when it selects the tool. The check then reads that action's commands from the first line of the
// G-code. Every other action is read from the first layer change line.
bool reads_commands_from_first_line(const std::string &action)
{
    return action == "pressure_advance";
}

// Reads one line for the swept state: a Value sets the arguments the line carries and leaves the others, an Untold
// makes every argument unknown, and Nothing leaves the state. line_number is the line's number, counted from 1.
void take_command_line(const CalibrationCommandRow &row, std::string_view line, int tool, size_t line_number,
                       HeldValue &held)
{
    const CalibrationCommandReading reading = calibration_command_value(row, line, tool);
    if (held.tokens.size() != row.args.size())
        held.tokens.resize(row.args.size());
    bool untold = reading.read == CalibrationCommandRead::Untold;
    if (reading.read == CalibrationCommandRead::Value)
    {
        // Bounds guard: the reader gives each argument it sets by its place in the row, with its text. A Value without
        // them is read as a line the check cannot read.
        bool placed = !reading.args.empty();
        for (const auto &[place, text] : reading.args)
            placed = placed && place >= 0 && size_t(place) < held.tokens.size() && !text.empty();
        if (placed)
        {
            for (const auto &[place, text] : reading.args)
                held.tokens[size_t(place)] = text;
            if (std::none_of(held.tokens.begin(), held.tokens.end(), [](const std::string &t) { return t.empty(); }))
            {
                held.kind = HeldValue::Value;
                held.line = 0;
            }
        }
        else
            DBG_COUNT("CAL_REALISED_READING_GUARD");
        untold = !placed;
    }
    if (untold)
    {
        held.kind = HeldValue::Unknown;
        held.tokens.assign(row.args.size(), std::string());
        held.line = line_number;
    }
}

// The text of a number as the row's command writes the argument and the reader reads it back, as a cause carries it
std::string written_token(const CalibrationCommandArg &arg, double value)
{
    if (!std::isfinite(value))
        return calibration_number_token(value);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(arg.whole ? 0 : std::max(arg.decimals, 0)) << value;
    double read = value;
    parse_number(out.str(), read);
    return calibration_number_token(read);
}

// True when the test's arguments are the row's, by name and in the row's order
bool args_are_rows(const std::vector<CalibrationActionArg> &args, const CalibrationCommandRow &row)
{
    if (args.size() != row.args.size())
        return false;
    for (size_t i = 0; i < args.size(); ++i)
        if (args[i].name != row.args[i].name)
            return false;
    return true;
}

// The text of each argument of the row while a band prints at value, as a cause carries it: the band's value at a
// swept argument, as the band's own line carries it; a held number as the row's command writes it and the reader reads
// it back; a choice's token. args are the row's, as args_are_rows holds.
std::vector<std::string> band_args(const CalibrationCommandRow &row, const std::vector<CalibrationActionArg> &args,
                                   double value)
{
    std::vector<std::string> texts;
    for (size_t i = 0; i < args.size() && i < row.args.size(); ++i)
    {
        if (args[i].swept)
            texts.push_back(calibration_number_token(value));
        else if (!row.args[i].options.empty())
            texts.push_back(args[i].token);
        else
            texts.push_back(written_token(row.args[i], args[i].value));
    }
    return texts;
}

// Which arguments the bands sweep, in the row's order
std::vector<bool> swept_args(const std::vector<CalibrationActionArg> &args)
{
    std::vector<bool> swept;
    for (const CalibrationActionArg &arg : args)
        swept.push_back(arg.swept);
    return swept;
}

// The value a ridge's layers must print at, as a cause carries it: the configuration's own value of the action at the
// test's extruder, which the schedule writes on a ridge, read back from the number the writer's command carries. "none"
// where the configuration has no value there.
std::string ridge_expected(const CalibrationCommandRow &row, const PrintConfig &config, int extruder)
{
    const std::optional<double> value = calibration_configured_value(row, config, std::max(extruder, 0));
    if (!value.has_value())
        return "none";
    double written = *value;
    const std::string_view action = row.action;
    if (action == "pressure_advance")
    {
        // The writer's command carries four decimals
        if (!parse_number(GCodeWriter::pressure_advance_number(*value), written))
            return "none";
    }
    else if (action == "nozzle_temperature")
    {
        // The writer's command carries whole degrees
        written = std::round(*value);
    }
    return calibration_number_token(written);
}

// The value the first layer of a pressure advance test must print at, as a cause carries it: the pressure advance of
// the pair in force at the test's extruder, read back from the number the writer's command carries. "none" when
// Enable pressure advance is not enabled there or the configuration has no value for the extruder.
std::string first_layer_expected(const PrintConfig &config, int extruder)
{
    const size_t at = size_t(std::max(extruder, 0));
    if (config.filament_enable_pressure_advance.values.empty() || config.filament_pressure_advance.values.empty() ||
        !config.filament_enable_pressure_advance.get_at(at))
        return "none";
    double value = 0.;
    if (!parse_number(GCodeWriter::pressure_advance_number(config.filament_pressure_advance.get_at(at)), value))
        return "none";
    return calibration_number_token(value);
}

// One band of a command sweep and what the check found in its moves
struct CommandTally
{
    std::string number;   // as its line and its causes write it: 0 for the object's first layer
    std::string expected; // its value, as a cause carries it: the first swept argument's text
    // The text of each argument of the row its moves must print under, as a cause carries it, and which of them it
    // sweeps. A mark's, a cell's and a first layer without a base's are lists of one, the value alone.
    std::vector<std::string> expected_args;
    std::vector<bool> swept;
    const char *start_why = "band"; // the why of the ;CAL set line its moves begin at
    bool judged = true;             // false for a first layer held to no value: its moves are not tallied
    // False while the band's first placed layer is read and its ;CAL set line has not been seen; until then its moves
    // wait in pending
    bool started = false;
    std::vector<std::pair<HeldValue, size_t>> pending; // runs of moves with the same value in force, in the order
                                                       // they come
    size_t moves = 0, off = 0, skipped = 0, unread = 0;
    size_t fixed = 0; // moves under its swept values with another argument at another value
    bool before_command = false;
    bool under_expected = false; // a checked move printed with the band's own swept values
    std::string found;           // the swept value at its first move under another value; empty while none
    std::optional<size_t> line;  // the number of the line read as Untold that was in force at its first unread move
    bool line_missing = false;   // its first placed layer ended without its line, so its moves were tested whole
    bool foreign_line = false;   // a mark: a ;CAL set line of a band's own value is on one of its layers
    bool first_layer_command = false; // band 0 read from the first line: a ;CAL set line is on the first layer
};

// The tally's list of one: its value alone, which it sweeps
void expect_value_alone(CommandTally &tally)
{
    tally.expected_args = {tally.expected};
    tally.swept = {true};
}

void test_moves(CommandTally &tally, const HeldValue &held, size_t count)
{
    tally.moves += count;
    if (held.kind == HeldValue::NoCommand)
    {
        tally.before_command = true;
        return;
    }
    if (held.kind == HeldValue::Unknown)
    {
        if (tally.unread == 0)
            tally.line = held.line;
        tally.unread += count;
        return;
    }
    // Compared as a cause shows them, so a value found never reads as the one expected. A swept argument at another
    // value is found first; another argument at another value only where every swept one is the band's.
    std::optional<std::string> off_found;
    bool other_differs = false;
    const size_t places = std::max(held.tokens.size(), tally.expected_args.size());
    for (size_t i = 0; i < places; ++i)
    {
        std::string found = i < held.tokens.size() ? held.tokens[i] : std::string();
        const std::string expected = i < tally.expected_args.size() ? tally.expected_args[i] : std::string();
        if (found == expected)
            continue;
        if (i < tally.swept.size() && tally.swept[i])
        {
            if (!off_found.has_value())
                off_found = std::move(found);
        }
        else
            other_differs = true;
    }
    if (off_found.has_value())
    {
        if (tally.off == 0)
            tally.found = *off_found;
        tally.off += count;
        return;
    }
    if (other_differs)
        tally.fixed += count;
    tally.under_expected = true;
}

// A move of the band's first placed layer waits until that layer's line, which skips it, or the layer's end, which
// tests it; every other move is tested at once
void add_move(CommandTally &tally, const HeldValue &held)
{
    if (tally.started)
        test_moves(tally, held, 1);
    else if (!tally.pending.empty() && tally.pending.back().first == held)
        ++tally.pending.back().second;
    else
        tally.pending.emplace_back(held, 1);
}

// The band's first placed layer ended without its line: its moves are tested from its layer change line
void end_first_layer(CommandTally &tally)
{
    if (tally.started)
        return;
    tally.line_missing = true;
    for (const auto &[held, count] : tally.pending)
        test_moves(tally, held, count);
    tally.pending.clear();
    tally.started = true;
}

// The value of a word written name=value on a comment line; empty where the line has no such word
std::string_view field_of(std::string_view line, std::string_view name)
{
    size_t at = 0;
    while (at < line.size())
    {
        while (at < line.size() && is_space(line[at]))
            ++at;
        const size_t begin = at;
        while (at < line.size() && !is_space(line[at]))
            ++at;
        const std::string_view word = line.substr(begin, at - begin);
        if (word.size() > name.size() && word.substr(0, name.size()) == name && word[name.size()] == '=')
            return word.substr(name.size() + 1);
    }
    return {};
}

// The schedule's line the band's moves begin at on its first placed layer
bool is_start_line(std::string_view line, const CommandTally &tally, const std::string &action)
{
    return line.substr(0, 9) == ";CAL set " && field_of(line, "band") == tally.number &&
           field_of(line, "action") == action && field_of(line, "why") == tally.start_why;
}

// The end line of the action a schedule writes (field "action"), or of the state a test sets by band (field "state")
bool is_end_line(std::string_view line, std::string_view field, const std::string &name)
{
    return line.substr(0, 8) == ";CAL end" && field_of(line, field) == name;
}

// True when no line of the text after the first end line of the action or the state begins ;LAYER_CHANGE or is another
// such end line. The engine writes one end line, after the last layer; a second one was typed in a custom G-code, and
// which of the two is the engine's cannot be told.
bool end_stands_alone(std::string_view behind, std::string_view field, const std::string &name)
{
    for (size_t start = 0; start < behind.size();)
    {
        size_t end = behind.find('\n', start);
        if (end == std::string_view::npos)
            end = behind.size();
        std::string_view line = behind.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.substr(0, 13) == ";LAYER_CHANGE" || is_end_line(line, field, name))
            return false;
    }
    return true;
}

CalibrationCause command_unreadable(const std::string &band, const std::string &action)
{
    return {CalibrationCode::realised_unreadable, {band, action}};
}

// The four reasons the first layer of a pressure advance test is refused for, on either reader
bool is_first_layer_reason(std::string_view why)
{
    return why == FIRST_LAYER_COMMAND || why == FIRST_LAYER_VALUE || why == "before_command" || why == "untold";
}

// Counts a first layer refused for one of the four reasons. Both readers raise this counter here and nowhere else.
void count_first_layer_refused()
{
    DBG_COUNT("CAL_FIRST_LAYER_REFUSED");
}

// Raises CAL_MARK_NOT_PRINTED and writes one debug line for a sliced layer whose outline is not where the marks put it,
// or for a mark with no layer. band counts from 1 and z is the layer's slice height. at is where the layer first
// missed, in mm in the object's coordinates, and how is the clause it missed by there. Both are none for a mark with no
// layer, and at is none for a layer with no outline and no plain layer above it.
void note_mark_not_printed(const std::string &action, int band, std::optional<double> slice_z,
                           const std::optional<Vec2d> &at, const char *how)
{
    DBG_COUNT("CAL_MARK_NOT_PRINTED");
    if (!debug_enabled(DBG_PERIMETERS))
        return;
    const std::string where = at.has_value()
                                  ? calibration_number_token(at->x()) + ";" + calibration_number_token(at->y())
                                  : std::string("none");
    dbg_log(DBG_PERIMETERS, 0., "CALREAL", "band=%d action=%s z=%s why=mark at=%s how=%s", band, action.c_str(),
            slice_z.has_value() ? calibration_number_token(*slice_z).c_str() : "none", where.c_str(), how);
}

// What the check found on one sliced layer
struct MarkLayerVerdict
{
    bool missed = false;
    std::optional<Vec2d> at;  // where it first missed
    const char *how = "none"; // the clause it first missed by: reach, wall, cover, past or empty
    // Too few plain layers next to it: with none above it the layer is not judged, and with one above it and none below
    // the body is taken to be where that one is
    bool plain_missing = false;
    bool judged = false; // it was read against a plain layer above it
    size_t readings = 0; // the reaches read at its samples, on the layer itself and on the reference layer
    size_t no_wall = 0;  // the readings that found no wall
    double worst = 0.;   // mm: the largest difference of a reading from its place, of the bounds that were asked
    // On a body that leans: the samples left out, whether the place left out took all of what a clause on whole
    // outlines left, and the share of the plain layer above's outline, by length, that lies outside that place
    size_t left_out = 0;
    bool forgiven = false;
    double read = 1.;
};

// The sliced layers of one object as the check reads them
struct MarkLayers
{
    const PrintObject *object = nullptr;
    std::vector<int> mark;                                   // the band, from 0, whose mark each layer is in, or -1
    std::vector<char> under_bands;                           // 1 for a layer under the first band, which is not judged
    std::vector<int> above;                                  // the nearest plain layer above each layer, or -1
    std::vector<int> below;                                  // the nearest plain layer below each layer, or -1
    std::vector<CalibrationMarkOutline> outlines;            // each layer's outline as the check reads it
    std::vector<AABBTreeLines::LinesDistancer<Linef>> walls; // the walls of each of those outlines
    double mark_out = 0.;                                    // mm
    // mm: how much the slicer cuts off a sharp inside corner, the object's Slice gap closing radius plus its XY Size
    // Compensation where that is below 0
    double cut = 0.;
    // The leaning faces of a body that leans, in the frame of the sliced outlines; empty for any other body
    std::vector<CalibrationLeanFace> faces;
    // mm: how far the place left out reaches past where the leaning faces pass: Slice gap closing radius, plus the size
    // of XY Size Compensation whichever its sign, plus CAL_MARK_LEAN_BESIDE_MM
    double beside = 0.;
};

// What a layer of a body that leans leaves out: where the body's leaning faces pass between the lowest and the highest
// layer the layer is read against, grown round by beside. The past clause of a mark's layer leaves out that place grown
// by mark_out more, because the ridge's outline stands that much outside the body's. Both are empty where no face
// passes there.
struct LeanPlace
{
    ExPolygons around; // for the samples, the cover clause and the share read
    ExPolygons past;   // for the past clause
};

// The place layer i leaves out. It runs from B up to A; where there is no B, from the layer itself up to the plain
// layer above A, or up to A where there is none. Only for a layer with a plain layer above it.
LeanPlace lean_place(const MarkLayers &layers, size_t i)
{
    LeanPlace place;
    if (layers.faces.empty())
        return place;
    const int a = layers.above[i];
    const int b = layers.below[i];
    double lower = layers.object->get_layer(int(i))->slice_z;
    int top = a;
    if (b >= 0)
        lower = layers.object->get_layer(b)->slice_z;
    else if (layers.above[size_t(a)] >= 0)
        top = layers.above[size_t(a)];
    const ExPolygons between = calibration_lean_between(layers.faces, lower, layers.object->get_layer(top)->slice_z);
    if (between.empty())
        return place;
    // Round, with the arc the ridges are grown with, so that the place has a few hundred points and not thousands
    const double arc = scaled<double>(CAL_RIDGE_ARC_MM);
    place.around = offset_ex(between, scaled<float>(layers.beside), JoinType::Round, arc);
    place.past = layers.mark[i] >= 0
                     ? offset_ex(between, scaled<float>(layers.beside + layers.mark_out), JoinType::Round, arc)
                     : place.around;
    return place;
}

// True where a point, in mm, is inside the place or on its edge
bool in_place(const ExPolygons &place, const Vec2d &at)
{
    const Point point(coord_t(std::llround(at.x() / SCALING_FACTOR)), coord_t(std::llround(at.y() / SCALING_FACTOR)));
    for (const ExPolygon &piece : place)
        if (piece.contains(point))
            return true;
    return false;
}

// The share, by length, of an outline that lies outside a place; 1 where there is no place or the outline has no length
double share_outside(const ExPolygons &outline, const ExPolygons &place)
{
    if (place.empty())
        return 1.;
    const Polylines rings = to_polylines(outline);
    double whole = 0.;
    for (const Polyline &ring : rings)
        whole += ring.length();
    if (!(whole > 0.))
        return 1.;
    double outside = 0.;
    for (const Polyline &piece : diff_pl(rings, place))
        outside += piece.length();
    return std::clamp(outside / whole, 0., 1.);
}

// A share with three decimals, written the same in every locale
std::string three_decimals(double share)
{
    const long long thousandths = std::llround(std::clamp(share, 0., 1.) * 1000.);
    char text[32];
    std::snprintf(text, sizeof(text), "%lld.%03lld", thousandths / 1000, thousandths % 1000);
    return text;
}

// The layer misses at that place by that clause, unless it has missed before
void note_layer_miss(MarkLayerVerdict &verdict, const char *how, const std::optional<Vec2d> &at)
{
    if (verdict.missed)
        return;
    verdict.missed = true;
    verdict.how = how;
    verdict.at = at;
}

// The first point of what a clause on whole outlines left, in mm; empty where it left nothing
std::optional<Vec2d> first_point_left(const ExPolygons &left)
{
    for (const ExPolygon &piece : left)
        if (!piece.contour.points.empty())
        {
            const Point &point = piece.contour.points.front();
            return Vec2d(unscaled<double>(point.x()), unscaled<double>(point.y()));
        }
    return std::nullopt;
}

// What a clause on whole outlines left, less the place left out where there is one. With no place it is what the clause
// left, taken once. A clause that left something the place takes whole is forgiven.
ExPolygons outside_place(ExPolygons left, const ExPolygons &place, MarkLayerVerdict &verdict)
{
    if (place.empty() || !first_point_left(left).has_value())
        return left;
    ExPolygons rest = diff_ex(left, place);
    if (!first_point_left(rest).has_value())
        verdict.forgiven = true;
    return rest;
}

// The two clauses on whole outlines, which read the outlines as they are sliced. Layer i covers A, the plain layer
// above it: A less the layer grown by the tolerance is empty. Where a plain layer B is below it, the layer is not past
// B: the layer less B grown is empty, B tidied to the tolerance and grown with sharp corners by twice the tolerance,
// and by twice mark_out more on a mark's layer, where a ridge's inside corner stands that much farther out. On a body
// that leans, each clause asks only what lies outside the place the layer leaves out.
void judge_areas(const MarkLayers &layers, size_t i, const LeanPlace &place, MarkLayerVerdict &verdict)
{
    const ExPolygons &layer = layers.object->get_layer(int(i))->lslices;
    const ExPolygons &plain_above = layers.object->get_layer(layers.above[i])->lslices;
    if (const std::optional<Vec2d> at = first_point_left(
            outside_place(diff_ex(plain_above, offset_ex(layer, scaled<float>(CAL_MARK_TOLERANCE_MM))), place.around,
                          verdict));
        at.has_value())
        note_layer_miss(verdict, "cover", at);
    const int b = layers.below[i];
    if (b < 0)
        return;
    const double grown = 2. * CAL_MARK_TOLERANCE_MM + (layers.mark[i] >= 0 ? 2. * layers.mark_out : 0.);
    // Tidied first, so that a short odd edge on a corner of B does not make the growth cut that corner flat
    const ExPolygons plain_below = calibration_tidy(layers.object->get_layer(b)->lslices, CAL_MARK_TOLERANCE_MM);
    if (const std::optional<Vec2d> at = first_point_left(outside_place(
            diff_ex(layer, offset_ex(plain_below, scaled<float>(grown), JoinType::Miter, CAL_MARK_MITER_LIMIT)),
            place.past, verdict));
        at.has_value())
        note_layer_miss(verdict, "past", at);
}

// Judges layer i by the plain layers next to it, as check_marks_printed says
MarkLayerVerdict judge_mark_layer(const MarkLayers &layers, size_t i)
{
    MarkLayerVerdict verdict;
    const Layer *layer = layers.object->get_layer(int(i));
    const int a = layers.above[i];
    if (a < 0)
    {
        verdict.plain_missing = true;
        // A layer with no outline misses whatever it is read against
        if (layer->lslices.empty())
            note_layer_miss(verdict, "empty", std::nullopt);
        return verdict;
    }
    verdict.judged = true;
    const Layer *plain_above = layers.object->get_layer(a);
    const std::vector<CalibrationMarkSample> &samples = layers.outlines[size_t(a)].samples;
    const LeanPlace place = lean_place(layers, i);
    if (!layers.faces.empty())
        verdict.read = share_outside(plain_above->lslices, place.around);
    if (layer->lslices.empty())
    {
        note_layer_miss(verdict, "empty", samples.empty() ? std::nullopt : std::optional<Vec2d>(samples.front().at));
        return verdict;
    }
    judge_areas(layers, i, place, verdict);
    // At a sample the body is past A by weight times the reference layer's reach past it. The reference is B, and the
    // weight the layer's share of the height from A down to B; where no plain layer is below, the reference is the plain
    // layer above A, read the other way round.
    const double z = layer->slice_z;
    const double z_above = plain_above->slice_z;
    int reference = layers.below[i];
    double weight = 0.;
    if (reference >= 0)
        weight = (z_above - z) / (z_above - layers.object->get_layer(reference)->slice_z);
    else
    {
        reference = layers.above[size_t(a)];
        if (reference >= 0)
            weight = -(z_above - z) / (layers.object->get_layer(reference)->slice_z - z_above);
        else
            verdict.plain_missing = true;
    }
    const bool mark = layers.mark[i] >= 0;
    const double out = mark ? layers.mark_out : 0.;
    // Every sample is read, so that the counts and the worst difference are whole, but for a sample in the place left
    // out, which is read neither on the layer nor on the reference layer
    for (const CalibrationMarkSample &sample : samples)
    {
        if (!place.around.empty() && in_place(place.around, sample.at))
        {
            ++verdict.left_out;
            continue;
        }
        double expected = out;
        bool found = true;
        if (reference >= 0)
        {
            ++verdict.readings;
            const std::optional<double> body = calibration_mark_reach(layers.walls[size_t(reference)], sample);
            if (body.has_value())
                expected += weight * *body;
            else
            {
                ++verdict.no_wall;
                found = false;
            }
        }
        ++verdict.readings;
        const std::optional<double> own = calibration_mark_reach(layers.walls[i], sample);
        if (!own.has_value())
        {
            ++verdict.no_wall;
            found = false;
        }
        if (!found)
        {
            note_layer_miss(verdict, "wall", sample.at);
            continue;
        }
        const double off = *own - expected;
        // On a mark's layer a ridge's corner is sharp where the outline turns into the body, and farther out than the
        // two walls that make it. So the upper bound is not asked next to such an end of the sample's wall, nor on a
        // wall no longer than twice the slicer's cut of an inside corner when the outline turns into the body at both
        // of its ends.
        const bool corner = mark &&
                            ((sample.turn_start < 0. && sample.to_start < out * std::tan(-0.5 * sample.turn_start)) ||
                             (sample.turn_end < 0. && sample.to_end < out * std::tan(-0.5 * sample.turn_end)) ||
                             (sample.turn_start < 0. && sample.turn_end < 0. && sample.wall <= 2. * layers.cut));
        const double over = corner ? std::min(off, 0.) : off;
        verdict.worst = std::max({verdict.worst, -off, over});
        if (off < -CAL_MARK_TOLERANCE_MM || over > CAL_MARK_TOLERANCE_MM)
            note_layer_miss(verdict, "reach", sample.at);
    }
    return verdict;
}

// For a test with marks: every sliced layer of the test's object above its first and below its top that is not under
// its first band, against the plain layers next to it, a plain layer being one that is in no mark, is not the first and
// is not under the first band. A layer of a base is under the first band, so it is not judged. A is the nearest plain
// layer above the layer and B the nearest below it; where none is below, the plain layer above A is read the other way
// round. Every outline is read as calibration_mark_outline returns it, and the layer is read at A's samples. Its reach
// past a sample is what calibration_mark_reach returns. At a sample the body is taken to be past A by B's reach times
// the layer's share of the height from A down to B, and a layer in a mark by mark_out more. The layer misses where its
// own reach is under that by more than CAL_MARK_TOLERANCE_MM, or over it by more than the tolerance, or where a
// reading finds no wall. The upper bound is not asked of a layer in a mark in two places, because a ridge's corner
// there is sharp and is farther out than the two walls that make it: at a sample nearer than mark_out times
// tan(turn / 2) to an end of its wall where the outline turns into the body by turn, and on a wall no longer than twice
// the slicer's own cut of an inside corner if the outline turns into the body at both of its ends. That cut is Slice
// gap closing radius plus XY Size Compensation where it is below 0. A reach is read only on walls that face as the
// sample's wall does, so two more clauses read whole outlines as they are sliced. A less the layer grown by the
// tolerance is empty. The layer less B grown is empty as well, where B is tidied to the tolerance and grown with sharp
// corners by twice the tolerance, and by twice mark_out more for a layer in a mark. Every mark has at least one layer.
// The first layer is not judged, because Elephant foot compensation changes it. Under a command the cause carries the
// band, the action and the reason. Under a swept wall speed, with band_alone, it carries the band alone, the form of
// the speed check's own causes, and the reason is on the miss's line. On a body whose file says it leans, a wall that
// leans moves from one layer to the next, so each layer leaves out the place where the body's leaning faces pass
// between the lowest and the highest layer it is read against, from B up to A, or from the layer itself up to the plain
// layer above A where there is no B. The faces are the triangles of the object's parts that are neither upright nor
// level, put through the transformation the slicer cut each part with. The place is grown round by Slice gap closing
// radius, the size of XY Size Compensation and CAL_MARK_LEAN_BESIDE_MM, and for the past clause on a mark's layer by
// mark_out more. A sample in it is not read, and each clause on whole outlines asks only what lies outside it.
std::optional<CalibrationCause> check_marks_printed(const Print &print, const Calibration &calibration, bool band_alone)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const std::string &action = resolved.swept;
    std::vector<char> has_layer(resolved.marks.size(), 0);
    std::optional<CalibrationCause> failure;
    // Every miss has its line and is counted; the first is the cause. band counts from 0.
    const auto miss = [&](int band, std::optional<double> slice_z, const std::optional<Vec2d> &at, const char *how)
    {
        note_mark_not_printed(action, band + 1, slice_z, at, how);
        if (failure.has_value())
            return;
        const std::string number = calibration_number_token(double(band + 1));
        failure = band_alone ? CalibrationCause{CalibrationCode::realised_unreadable, {number}}
                             : CalibrationCause{CalibrationCode::realised_unreadable, {number, action, "mark"}};
    };
    for (const PrintObject *object : print.objects())
    {
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration.owns(model_object->id()) || object->layer_count() == 0)
            continue;
        const auto started = std::chrono::steady_clock::now();
        const size_t count = object->layer_count();
        MarkLayers layers;
        layers.object = object;
        layers.mark.assign(count, -1);
        layers.under_bands.assign(count, 0);
        layers.above.assign(count, -1);
        layers.below.assign(count, -1);
        layers.mark_out = resolved.mark_out;
        layers.cut = object->config().slice_closing_radius.value +
                     std::max(0., -object->config().xy_size_compensation.value);
        if (resolved.body_leans)
        {
            // Gathered once, each part through the transformation the slicer cut it with, so that the faces lie where
            // the sliced outlines are
            for (const ModelVolume *volume : model_object->volumes)
                if (volume->is_model_part())
                    calibration_lean_faces(volume->mesh().its, object->trafo_centered() * volume->get_matrix(),
                                           layers.faces);
            // A compensation above 0 moves every wall out of the mesh's cut, so its size counts whichever its sign
            layers.beside = object->config().slice_closing_radius.value +
                            std::abs(object->config().xy_size_compensation.value) + CAL_MARK_LEAN_BESIDE_MM;
            // A body that says it leans and has no leaning face is read as any other body
            if (layers.faces.empty())
                DBG_COUNT("CAL_MARK_LEAN_NOT_FOUND");
        }
        // A plain layer has an outline as well, so that it can be read against
        std::vector<char> plain(count, 0);
        for (size_t i = 0; i < count; ++i)
        {
            const Layer *layer = object->get_layer(int(i));
            // A layer is judged by its own slice height, not by its place in the list of layers
            const int mark = calibration_mark_of(resolved, layer->slice_z);
            if (mark >= 0 && size_t(mark) < has_layer.size())
            {
                has_layer[size_t(mark)] = 1;
                layers.mark[i] = mark;
            }
            // Compared as calibration_band_of compares a band's bounds. A base under the bands has an outline of its
            // own, so the body's outline is not read against it.
            layers.under_bands[i] = !resolved.bands.empty() &&
                                    double(float(layer->slice_z)) < resolved.bands.front().lower_mm;
            plain[i] = i > 0 && layers.mark[i] < 0 && layers.under_bands[i] == 0 && !layer->lslices.empty();
        }
        for (int i = 0, last = -1; i < int(count); ++i)
        {
            layers.below[size_t(i)] = last;
            if (plain[size_t(i)] != 0)
                last = i;
        }
        for (int i = int(count) - 1, last = -1; i >= 0; --i)
        {
            layers.above[size_t(i)] = last;
            if (plain[size_t(i)] != 0)
                last = i;
        }
        // Every layer's outline as the check reads it and the lines of its walls, made once before any layer is judged
        layers.outlines.resize(count);
        layers.walls.resize(count);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, count),
                          [&layers, object](const tbb::blocked_range<size_t> &range)
                          {
                              for (size_t i = range.begin(); i < range.end(); ++i)
                              {
                                  layers.outlines[i] = calibration_mark_outline(object->get_layer(int(i))->lslices);
                                  layers.walls[i] = AABBTreeLines::LinesDistancer<Linef>(layers.outlines[i].walls);
                              }
                          });
        // The layers are judged apart from each other and their lines written in order, from the bottom. A layer under
        // the first band keeps a verdict that judged nothing and missed nothing.
        std::vector<MarkLayerVerdict> verdicts(count);
        if (count > 2)
            tbb::parallel_for(tbb::blocked_range<size_t>(1, count - 1),
                              [&layers, &verdicts](const tbb::blocked_range<size_t> &range)
                              {
                                  for (size_t i = range.begin(); i < range.end(); ++i)
                                      if (layers.under_bands[i] == 0)
                                          verdicts[i] = judge_mark_layer(layers, i);
                              });
        size_t judged = 0;
        size_t readings = 0;
        size_t no_wall = 0;
        double worst = 0.;
        size_t left_out = 0;
        size_t forgiven = 0;
        size_t lean_unread = 0;
        double least_read = 1.;
        std::vector<char> read_as_a(count, 0);
        for (size_t i = 1; i + 1 < count; ++i)
        {
            const MarkLayerVerdict &verdict = verdicts[i];
            // A guard: the resolver ends every band with plain layers, so every layer has two above it or one on each
            // side
            if (verdict.plain_missing)
                DBG_COUNT("CAL_MARK_PLAIN_MISSING");
            if (verdict.judged)
            {
                ++judged;
                read_as_a[size_t(layers.above[i])] = 1;
                left_out += verdict.left_out;
                if (verdict.forgiven)
                    ++forgiven;
                least_read = std::min(least_read, verdict.read);
                if (verdict.read < CAL_MARK_LEAN_UNREAD_SHARE)
                    ++lean_unread;
            }
            readings += verdict.readings;
            no_wall += verdict.no_wall;
            worst = std::max(worst, verdict.worst);
            if (!verdict.missed)
                continue;
            const double slice_z = object->get_layer(int(i))->slice_z;
            miss(layers.mark[i] >= 0 ? layers.mark[i] : calibration_band_of(resolved, slice_z), slice_z, verdict.at,
                 verdict.how);
        }
        // Every reading that found no wall is a miss of its layer
        if (no_wall > 0)
            DBG_COUNT_ADD("CAL_MARK_WALL_NOT_FOUND", no_wall);
        // The samples of the plain layers read as A, and those layers with a stretch of outline longer than
        // CAL_MARK_SAMPLE_MM that no sample reads. That count refuses nothing.
        size_t samples = 0;
        size_t unread_layers = 0;
        double unread = 0.;
        for (size_t a = 0; a < count; ++a)
        {
            if (read_as_a[a] == 0)
                continue;
            samples += layers.outlines[a].samples.size();
            unread = std::max(unread, layers.outlines[a].unread);
            if (layers.outlines[a].unread > CAL_MARK_SAMPLE_MM)
                ++unread_layers;
        }
        if (unread_layers > 0)
            DBG_COUNT_ADD("CAL_MARK_UNREAD", unread_layers);
        // A sample left out is a reading the check did not take, and a layer forgiven one the place kept from a miss.
        // A layer read under CAL_MARK_LEAN_UNREAD_SHARE refuses nothing.
        if (resolved.body_leans)
        {
            if (left_out > 0)
                DBG_COUNT_ADD("CAL_MARK_LEAN_LEFT_OUT", left_out);
            if (forgiven > 0)
                DBG_COUNT_ADD("CAL_MARK_LEAN_FORGIVEN", forgiven);
            if (lean_unread > 0)
                DBG_COUNT_ADD("CAL_MARK_LEAN_UNREAD", lean_unread);
        }
        if (debug_enabled(DBG_PERIMETERS))
        {
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count();
            if (resolved.body_leans)
                dbg_log(DBG_PERIMETERS, 0., "CALOUTLINE",
                        "action=%s layers=%zu samples=%zu readings=%zu worst=%s unread=%s lean=%zu left_out=%zu "
                        "forgiven=%zu read=%s ms=%lld",
                        action.c_str(), judged, samples, readings, calibration_number_token(worst).c_str(),
                        calibration_number_token(unread).c_str(), layers.faces.size(), left_out, forgiven,
                        three_decimals(least_read).c_str(), ms);
            else
                dbg_log(DBG_PERIMETERS, 0., "CALOUTLINE",
                        "action=%s layers=%zu samples=%zu readings=%zu worst=%s unread=%s ms=%lld", action.c_str(),
                        judged, samples, readings, calibration_number_token(worst).c_str(),
                        calibration_number_token(unread).c_str(), ms);
        }
    }
    for (size_t k = 0; k < has_layer.size(); ++k)
        if (has_layer[k] == 0)
            miss(int(k), std::nullopt, std::nullopt, "none");
    return failure;
}

// Guard: on a test whose bands are a number of layers every band has the resolved test's number of layers and the
// object's first layer is in none. A flow test's bands each have their own number, and each band is held to its own.
// band_layer_counts has the object layers in each band, and first_layer_in is the band of the object's first layer, or
// -1. It refuses nothing: the marks and the bands are judged by each layer's own height.
void check_band_layers(const CalibrationResolved &resolved, const std::vector<int> &band_layer_counts,
                       int first_layer_in, const std::string &action)
{
    if (resolved.sweep == CalibrationSweep::FlowByHeight)
    {
        // Every band that differs is counted and has its line
        for (size_t b = 0; b < band_layer_counts.size() && b < resolved.bands.size(); ++b)
        {
            if (band_layer_counts[b] == resolved.bands[b].layers && int(b) != first_layer_in)
                continue;
            DBG_COUNT("CAL_BAND_LAYERS_GUARD");
            if (debug_enabled(DBG_PERIMETERS))
                dbg_log(DBG_PERIMETERS, 0., "CALREAL", "band=%d action=%s layers=%d band_layers=%d why=band_layers",
                        int(b + 1), action.c_str(), band_layer_counts[b], resolved.bands[b].layers);
        }
        return;
    }
    if (resolved.band_layers <= 0)
        return;
    int odd = first_layer_in;
    for (size_t b = 0; b < band_layer_counts.size() && odd < 0; ++b)
        if (band_layer_counts[b] != resolved.band_layers)
            odd = int(b);
    if (odd < 0)
        return;
    DBG_COUNT("CAL_BAND_LAYERS_GUARD");
    if (debug_enabled(DBG_PERIMETERS))
        dbg_log(DBG_PERIMETERS, 0., "CALREAL", "band=%d action=%s layers=%d band_layers=%d why=band_layers", odd + 1,
                action.c_str(), band_layer_counts[size_t(odd)], resolved.band_layers);
}

void write_band_line(const CommandTally &tally, const std::string &action, const char *why)
{
    if (!debug_enabled(DBG_PERIMETERS))
        return;
    const std::string line = tally.line.has_value() ? std::to_string(*tally.line) : std::string("none");
    // found= is the value in force at the first move that printed with another value; otherwise the band's own value
    // if a checked move printed with it; otherwise none
    std::string found = tally.found;
    if (found.empty())
        found = tally.under_expected ? tally.expected : std::string("none");
    dbg_log(DBG_PERIMETERS, 0., "CALREAL",
            "band=%s action=%s expected=%s found=%s moves=%zu off=%zu skipped=%zu unread=%zu line=%s why=%s",
            tally.number.c_str(), action.c_str(), tally.expected.c_str(), found.c_str(), tally.moves, tally.off,
            tally.skipped, tally.unread, line.c_str(), why);
}

std::optional<CalibrationCause> check_command_sweep(const Print &print, const Calibration &calibration,
                                                    std::string_view gcode, std::optional<CalibrationCause> *warning)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const std::string &action = resolved.swept;
    // Validation refuses a G-code flavour with no command row before slicing, so this is a guard; the schedule's guard
    // counts it in the same export
    const CalibrationCommandRow *row = calibration_command_row(action, print.config().gcode_flavor.value);
    if (row == nullptr)
        return command_unreadable("1", action);
    // A guard: each band's texts are built from the test's arguments in the row's order, so they must be the row's.
    // The schedule refuses such a test as well and writes no command.
    if (!args_are_rows(resolved.action_args, *row))
    {
        DBG_COUNT("CAL_REALISED_ARGS_GUARD");
        return command_unreadable("1", action);
    }

    // The pressure advance is read from the file's first line, because the engine writes the filament's value before
    // the first layer change line. Its first layer is judged as a cell's: at that value, never as a mismatch, and each
    // refusal with its reason as the cause's third argument.
    const bool from_first_line = reads_commands_from_first_line(action);
    // A test with ridges. Where the row's ridge prints the configuration's value, each band's ridge is a tally of its
    // own, read at that value from the ridge's line, and the band above its ridge is read as any band is. Where it
    // prints its band's value, the ridge's layers are read with their band.
    const bool ridged = !resolved.marks.empty();
    const bool mark_tally = ridged && row->ridge == CalibrationRidgeValue::Configured;
    const std::vector<bool> swept = swept_args(resolved.action_args);

    // Band 0, the object's first layer, where the bands begin on the second layer; a tally beside the bands'
    const bool first_layer_band = resolved.bands_from_second_layer;
    // On a test with ridges whose action is not read from the first line, band 0 has no value. The engine's first value
    // is among the start G-code's commands, which the check does not read for such an action, so its moves are not
    // judged.
    const bool first_layer_unvalued = first_layer_band && ridged && !from_first_line;
    CommandTally first_layer;
    first_layer.number = "0";
    first_layer.start_why = "base";
    if (from_first_line)
    {
        // It has no line of the schedule, so its moves are tested from the first layer change line
        first_layer.expected = first_layer_expected(print.config(), resolved.extruder);
        first_layer.started = true;
        expect_value_alone(first_layer);
    }
    else if (first_layer_unvalued)
    {
        first_layer.expected = "none";
        first_layer.started = true;
        first_layer.judged = false;
        expect_value_alone(first_layer);
    }
    else if (resolved.base.has_value())
    {
        first_layer.expected = calibration_number_token(*resolved.base);
        first_layer.expected_args = band_args(*row, resolved.action_args, *resolved.base);
        first_layer.swept = swept;
    }
    else
    {
        first_layer.expected = "none";
        expect_value_alone(first_layer);
    }
    std::vector<CommandTally> bands(resolved.bands.size());
    for (size_t b = 0; b < bands.size(); ++b)
    {
        bands[b].number = calibration_number_token(double(b + 1));
        bands[b].expected = calibration_number_token(resolved.bands[b].value);
        bands[b].expected_args = band_args(*row, resolved.action_args, resolved.bands[b].value);
        bands[b].swept = swept;
    }
    // One mark per band, numbered as its band, at the configuration's own value, which the schedule writes on a mark
    std::vector<CommandTally> marks(mark_tally ? bands.size() : 0);
    const std::string mark_expected = mark_tally ? ridge_expected(*row, print.config(), resolved.extruder) : "none";
    for (size_t b = 0; b < marks.size(); ++b)
    {
        marks[b].number = bands[b].number;
        marks[b].expected = mark_expected;
        marks[b].start_why = "mark";
        expect_value_alone(marks[b]);
    }
    // The print's own layers, as for a speed sweep
    std::vector<PrintLayer> layers;
    const double z_offset = print.config().z_offset.value + print.config().bed_type_z_offset.value;
    bool layers_listed = true;
    bool first_layer_guard = false;
    // The object layers in each band, and the band of the object's first layer where it is in one; for the guard of a
    // sweep whose bands are a number of layers
    std::vector<int> band_layer_counts(bands.size(), 0);
    int first_layer_in = -1;
    for (const PrintObject *object : print.objects())
    {
        // Only the test's own objects have bands
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration.owns(model_object->id()))
        {
            // Guard: the check before slicing refuses a printable object the test does not own
            DBG_COUNT("CAL_REALISED_FOREIGN_OBJECT");
            continue;
        }
        const std::optional<std::vector<coordf_t>> object_layers = object_layers_of(*object);
        if (!object_layers.has_value())
        {
            layers_listed = false;
            continue;
        }
        const coordf_t z_min = object->slicing_parameters().object_print_z_min;
        for (size_t i = 0; i + 1 < object_layers->size(); i += 2)
        {
            const coordf_t slice_z = 0.5 * ((*object_layers)[i] + (*object_layers)[i + 1]);
            PrintLayer layer;
            layer.print_z = snap_print_z_whole_mm((*object_layers)[i + 1] + z_min) + z_offset;
            layer.band = calibration_band_of(resolved, slice_z);
            layer.first = i == 0;
            // Bounds guard: the band function returns an index into resolved.bands or -1
            if (layer.band >= int(bands.size()))
                layer.band = -1;
            if (mark_tally && layer.band >= 0)
                layer.mark = calibration_mark_of(resolved, slice_z) == layer.band;
            // Band 0 is only the object's first layer: there the band function must return -1, and on every other
            // layer below the top of the first band it must return a band
            if (first_layer_band &&
                (layer.first ? layer.band != -1 : layer.band == -1 && slice_z < resolved.bands.front().upper_mm))
                first_layer_guard = true;
            if (layer.band >= 0)
            {
                ++band_layer_counts[size_t(layer.band)];
                if (layer.first)
                    first_layer_in = layer.band;
            }
            layers.push_back(layer);
        }
    }
    std::stable_sort(layers.begin(), layers.end(),
                     [](const PrintLayer &a, const PrintLayer &b) { return a.print_z < b.print_z; });

    if (layers_listed)
        check_band_layers(resolved, band_layer_counts, first_layer_in, action);

    // Guard: the band function and the print agree on which layer is the object's first, and band 0 has a value. The
    // pressure advance's band 0 takes the engine's value, so it needs no base, and band 0 of a test with marks is held
    // to no value.
    if (first_layer_guard ||
        (first_layer_band && !from_first_line && !first_layer_unvalued && !resolved.base.has_value()))
    {
        DBG_COUNT("CAL_REALISED_FIRST_LAYER_GUARD");
        write_band_line(first_layer, action, "first_layer");
        return command_unreadable("0", action);
    }
    // Guard: the check before slicing refuses a pressure advance test whose switch is off at its extruder, so the
    // first layer has a value. Without one every move of the first layer is off.
    if (from_first_line && first_layer_band && first_layer.expected == "none")
        DBG_COUNT("CAL_REALISED_FIRST_LAYER_GUARD");

    // Walk the G-code. Motion is followed from its first line; the moves are read from the first layer change line up
    // to the first end line, and the end G-code after it is not read. The commands are read over the same lines, or
    // from the first line for an action the engine writes before the first layer change line.
    const std::string extrusion_axis = get_extrusion_axis(print.config());
    const char e_word = extrusion_axis.empty() ? char(0) : upper(extrusion_axis.front());
    bool xy_relative = false;
    bool e_relative = print.config().use_relative_e_distances.value;
    double x = 0., y = 0., e = 0.;
    bool in_region = false;
    bool end_behind = false; // an end line comes after the last layer change line, with no other one behind it
    HeldValue held = no_command(row->args.size());
    // The band of the layer the last layer change line moved to; null below the first band and when the line matches
    // no layer of the print
    CommandTally *tally = nullptr;
    bool tally_is_mark = false; // the layer is in its band's mark, so tally is the mark's
    bool placed = false;
    bool awaiting_z = false;
    // Extruding moves after a layer change line whose height matches no layer of the print
    bool change_line_counted = false;
    std::optional<double> change_z;
    size_t unplaced_lines = 0;
    double unplaced_length = 0.;
    std::string first_unplaced_z;
    size_t line_number = 0;

    for (size_t start = 0; start < gcode.size();)
    {
        size_t end = gcode.find('\n', start);
        if (end == std::string_view::npos)
            end = gcode.size();
        std::string_view line = gcode.substr(start, end - start);
        start = end + 1;
        ++line_number;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);

        const bool layer_change = line.substr(0, 13) == ";LAYER_CHANGE";
        in_region = in_region || layer_change;
        if (in_region && is_end_line(line, "action", action))
        {
            end_behind = end_stands_alone(gcode.substr(std::min(start, gcode.size())), "action", action);
            break;
        }
        if (in_region || from_first_line)
            take_command_line(*row, line, resolved.extruder, line_number, held);
        if (line.empty())
            continue;

        if (line.front() == ';')
        {
            if (layer_change)
            {
                if (tally != nullptr)
                    end_first_layer(*tally);
                tally = nullptr;
                tally_is_mark = false;
                placed = false;
                awaiting_z = true;
                change_line_counted = false;
                change_z.reset();
            }
            else if (awaiting_z && line.substr(0, 3) == ";Z:")
            {
                double z = 0.;
                std::string_view text = line.substr(3);
                while (!text.empty() && is_space(text.back()))
                    text.remove_suffix(1);
                const bool read = parse_number(text, z);
                const PrintLayer *layer = read ? layer_at(layers, z) : nullptr;
                if (read)
                    change_z = z;
                awaiting_z = false;
                placed = layer != nullptr;
                if (layer != nullptr && first_layer_band && layer->first)
                    tally = &first_layer;
                else if (layer != nullptr && layer->band >= 0)
                {
                    tally_is_mark = layer->mark;
                    tally = layer->mark ? &marks[size_t(layer->band)] : &bands[size_t(layer->band)];
                }
            }
            else
            {
                if (tally != nullptr && line.substr(0, 9) == ";CAL set " && field_of(line, "action") == action)
                {
                    // The first layer prints at the engine's value, or at no value of the test, so no line of the
                    // schedule belongs on it
                    if (tally == &first_layer && (from_first_line || first_layer_unvalued))
                        first_layer.first_layer_command = true;
                    // A mark prints at the configuration's value, so a band's own line does not belong on its layers
                    else if (tally_is_mark && field_of(line, "why") == "band")
                        tally->foreign_line = true;
                }
                if (tally != nullptr && !tally->started && is_start_line(line, *tally, action))
                {
                    // The moves of the layer before the band's line are the user's own layer G-code
                    for (const std::pair<HeldValue, size_t> &run : tally->pending)
                        tally->skipped += run.second;
                    tally->pending.clear();
                    tally->started = true;
                }
            }
            continue;
        }

        std::string_view code = line.substr(0, std::min(line.find(';'), line.find('*')));
        GCodeWords words;
        if (!read_words(code, words))
            continue;

        if (words.letter == 'M')
        {
            if (words.number == 82)
                e_relative = false;
            else if (words.number == 83)
                e_relative = true;
            continue;
        }
        switch (words.number)
        {
        case 90:
            xy_relative = false;
            continue;
        case 91:
            xy_relative = true;
            continue;
        case 92:
        {
            const bool none = !words.has_word('X') && !words.has_word('Y') && !(e_word && words.has_word(e_word));
            if (none || words.has_word('X'))
                x = words.has_word('X') ? words.word('X') : 0.;
            if (none || words.has_word('Y'))
                y = words.has_word('Y') ? words.word('Y') : 0.;
            if (none || (e_word && words.has_word(e_word)))
                e = e_word && words.has_word(e_word) ? words.word(e_word) : 0.;
            continue;
        }
        case 28:
        {
            const bool all = !words.seen_word('X') && !words.seen_word('Y') && !words.seen_word('Z');
            if (all || words.seen_word('X'))
                x = 0.;
            if (all || words.seen_word('Y'))
                y = 0.;
            continue;
        }
        case 0:
        case 1:
        case 2:
        case 3:
            break;
        default:
            continue;
        }

        const double x1 = xy_relative ? x + (words.has_word('X') ? words.word('X') : 0.)
                                      : (words.has_word('X') ? words.word('X') : x);
        const double y1 = xy_relative ? y + (words.has_word('Y') ? words.word('Y') : 0.)
                                      : (words.has_word('Y') ? words.word('Y') : y);
        double e_delta = 0.;
        if (e_word && words.has_word(e_word))
        {
            const double value = words.word(e_word);
            const bool relative = xy_relative || e_relative;
            e_delta = relative ? value : value - e;
            e = relative ? e + value : value;
        }
        const double length = words.number >= 2 ? arc_length(x, y, x1, y1, words, words.number == 2)
                                                : std::hypot(x1 - x, y1 - y);
        x = x1;
        y = y1;

        // An extruding move: its XY length and its E both advance. Before the first layer change line it is the
        // start G-code's.
        if (!in_region || e_delta <= 0. || length <= 0.)
            continue;
        if (!placed)
        {
            if (!change_line_counted)
            {
                change_line_counted = true;
                if (++unplaced_lines == 1)
                    first_unplaced_z = change_z.has_value() ? calibration_number_token(*change_z) : "none";
            }
            unplaced_length += length;
            continue;
        }
        // A layer under the first band that is not band 0, and a band 0 held to no value, is tested against nothing
        if (tally != nullptr && tally->judged)
            add_move(*tally, held);
    }
    if (tally != nullptr)
        end_first_layer(*tally);
    if (unplaced_lines > 0)
        note_unplaced(unplaced_lines, unplaced_length, first_unplaced_z, z_offset);

    // Judge each band by the first reason below that applies, starting with band 0 when the test has one, each band
    // after its mark where it has one, and write every band's debug line before the first refusal is returned. A mark
    // has no line of its own: its refusal is in its cause.
    std::optional<CalibrationCause> failure;
    if (!layers_listed)
        failure = command_unreadable("1", action);
    // The first warned band, the line in force at its first unread move, and the warned bands counted from 1
    std::string first_warned;
    size_t first_warned_line = 0;
    size_t warned_bands = 0;
    const auto refuse = [&failure](std::optional<CalibrationCause> cause)
    {
        if (cause.has_value() && !failure.has_value())
            failure = std::move(cause);
    };
    // A band's moves that could not be read warn and refuse nothing, where nothing else refuses the band, and so do
    // its mark's. The line is the mark's where the mark has one, since the mark prints first.
    const auto warn = [&](const CommandTally &band, const CommandTally *mark)
    {
        const bool mark_unread = mark != nullptr && mark->unread > 0;
        if (band.unread == 0 && !mark_unread)
            return;
        if (first_warned.empty())
        {
            first_warned = band.number;
            first_warned_line = mark_unread ? *mark->line : *band.line;
        }
        if (&band != &first_layer)
            ++warned_bands;
    };
    const auto judge = [&](const CommandTally &band, const CommandTally *mark, bool last)
    {
        const char *why = "ok";
        std::optional<CalibrationCause> cause;
        // Without one end line after the last layer change, the walk may have run on into the end G-code or stopped
        // before the last layer's moves, so the last band's moves may not be its own
        if (last && !end_behind)
        {
            why = "no_end";
            cause = command_unreadable(band.number, action);
        }
        else if (band.moves == 0)
        {
            why = "no_move";
            cause = command_unreadable(band.number, action);
        }
        else if (band.before_command)
        {
            why = "before_command";
            cause = command_unreadable(band.number, action);
        }
        else if (band.off > 0)
        {
            why = "mismatch";
            cause = CalibrationCause{CalibrationCode::realised_mismatch,
                                     {band.number, action, band.expected, band.found}};
        }
        else if (band.fixed > 0)
        {
            // Its moves printed at its swept values with another argument at another value than the test set, such as
            // another shaper type, so the band would not show what the test set for it
            why = "fixed_arg";
            cause = CalibrationCause{CalibrationCode::realised_unreadable, {band.number, action, "fixed_arg"}};
            DBG_COUNT("CAL_REALISED_FIXED_ARG");
        }
        else if (band.unread > 0)
            // Warned, not refused: the line may not change the value
            why = "untold";
        warn(band, mark);
        if (band.skipped > 0 || (mark != nullptr && mark->skipped > 0))
            count_skipped();
        if (band.unread > 0 || (mark != nullptr && mark->unread > 0))
            count_unread();
        write_band_line(band, action, why);
        refuse(std::move(cause));
    };
    // Band 0 of a sweep read from the file's first line is judged as a cell's first layer: never as a mismatch, and a
    // line that could not be read refuses it
    const auto judge_first_layer = [&]()
    {
        const char *why = "ok";
        if (first_layer.first_layer_command)
            why = FIRST_LAYER_COMMAND;
        else if (first_layer.moves == 0)
            why = "no_move";
        else if (first_layer.before_command)
            why = "before_command";
        else if (first_layer.off > 0)
            why = FIRST_LAYER_VALUE;
        else if (first_layer.unread > 0)
            why = "untold";
        std::optional<CalibrationCause> cause;
        if (is_first_layer_reason(why))
        {
            count_first_layer_refused();
            cause = CalibrationCause{CalibrationCode::realised_unreadable, {"0", action, why}};
        }
        else if (std::string_view(why) == "no_move")
            cause = command_unreadable("0", action);
        if (first_layer.skipped > 0)
            count_skipped();
        if (first_layer.unread > 0)
            count_unread();
        write_band_line(first_layer, action, why);
        refuse(std::move(cause));
    };
    // A mark is judged against the configuration's value from its own line. A line that could not be read inside it
    // warns as its band's does, and a mark with no move refuses nothing.
    const auto judge_mark = [&](const CommandTally &mark)
    {
        const char *why = nullptr;
        if (mark.line_missing || mark.foreign_line)
            why = "mark_command";
        else if (mark.moves > 0 && (mark.before_command || mark.off > 0))
            why = "mark_value";
        if (why == nullptr)
            return;
        // A guard: the schedule writes a mark's line and value on every mark's first layer
        DBG_COUNT("CAL_MARK_LAYER_REFUSED");
        refuse(CalibrationCause{CalibrationCode::realised_unreadable, {mark.number, action, why}});
    };
    // Band 0 held to no value: its moves are not judged, and only a line of the schedule on it refuses it
    const auto judge_unvalued_first_layer = [&]()
    {
        if (!first_layer.first_layer_command)
        {
            write_band_line(first_layer, action, "not_judged");
            return;
        }
        count_first_layer_refused();
        write_band_line(first_layer, action, FIRST_LAYER_COMMAND);
        refuse(CalibrationCause{CalibrationCode::realised_unreadable, {"0", action, FIRST_LAYER_COMMAND}});
    };
    if (first_layer_band && from_first_line)
        judge_first_layer();
    else if (first_layer_unvalued)
        judge_unvalued_first_layer();
    else if (first_layer_band)
        judge(first_layer, nullptr, false);
    for (size_t b = 0; b < bands.size(); ++b)
    {
        const CommandTally *mark = b < marks.size() ? &marks[b] : nullptr;
        if (mark != nullptr)
            judge_mark(*mark);
        judge(bands[b], mark, b + 1 == bands.size());
    }
    // If extruding moves followed a layer change line that matches no layer of the print, and nothing else refused
    // the test, the test counts as not read
    if (unplaced_lines > 0 && !failure.has_value())
        failure = command_unreadable("1", action);
    // The outline of each sliced layer against the marks, after the G-code so that both write their lines
    if (ridged)
        refuse(check_marks_printed(print, calibration, false));

    if (warning != nullptr && !failure.has_value() && !first_warned.empty())
        *warning = CalibrationCause{CalibrationCode::realised_line_unread,
                                    {first_warned, action, std::to_string(first_warned_line),
                                     std::to_string(warned_bands)}};
    return failure;
}

// ---- an action swept by cell: each wall move is matched to its path in the drawn pattern

// mm: a path counts as printed in full when its moves leave no more than this much of its length uncovered
constexpr double CAL_REALISED_COVER_TOLERANCE_MM = 0.01;

// How the check treats an extruding move, by the ;TYPE: role in force when it prints
enum class CellRole
{
    Foreign, // a role the pattern does not print in, or no role line yet
    NotRead, // the skirt and custom G-code
    Wall     // a role the pattern prints in
};

CellRole cell_role_of(std::string_view type)
{
    if (type == "Skirt/Brim" || type == "Custom")
        return CellRole::NotRead;
    for (const WallRole &role : WALL_ROLES)
        if (type == role.type_line)
            return CellRole::Wall;
    return CellRole::Foreign;
}

// Counts each wall move that lies on no path of the pattern
void count_stray_move()
{
    DBG_COUNT("CAL_DRAWN_STRAY_MOVE");
}

// Counts each extruding move on the pattern's layers that prints as a role the pattern does not use
void count_foreign_move()
{
    DBG_COUNT("CAL_DRAWN_FOREIGN_MOVE");
}

double distance_to_segment(const Vec2d &point, const Vec2d &a, const Vec2d &b)
{
    const Vec2d d = b - a;
    const double squared = d.squaredNorm();
    if (squared <= 0.)
        return (point - a).norm();
    const double t = std::clamp((point - a).dot(d) / squared, 0., 1.);
    return (point - (a + t * d)).norm();
}

// The distance from a to the point's projection on the segment from a to b, kept within the segment's length in the
// pattern. A point within the position tolerance of a or of b counts as being at that end.
double foot_along(const Vec2d &point, const Vec2d &a, const Vec2d &b, double length)
{
    if ((point - a).norm() <= CAL_DRAWN_POSITION_TOLERANCE_MM)
        return 0.;
    if ((point - b).norm() <= CAL_DRAWN_POSITION_TOLERANCE_MM)
        return length;
    const Vec2d d = b - a;
    const double placed = d.norm();
    if (placed <= 0.)
        return 0.;
    return std::clamp((point - a).dot(d) / placed, 0., length);
}

// True where the straight line from a to b has a point in the box, its edge included
bool meets_box(const Vec2d &a, const Vec2d &b, const Vec2d &lowest, const Vec2d &highest)
{
    double enter = 0., leave = 1.;
    for (int axis = 0; axis < 2; ++axis)
    {
        const double d = b[axis] - a[axis];
        if (d == 0.)
        {
            if (a[axis] < lowest[axis] || a[axis] > highest[axis])
                return false;
            continue;
        }
        double t0 = (lowest[axis] - a[axis]) / d;
        double t1 = (highest[axis] - a[axis]) / d;
        if (t0 > t1)
            std::swap(t0, t1);
        enter = std::max(enter, t0);
        leave = std::min(leave, t1);
        if (enter > leave)
            return false;
    }
    return true;
}

// The length the union of stretches along one segment covers
double union_length(std::vector<std::pair<double, double>> stretches)
{
    std::sort(stretches.begin(), stretches.end());
    double total = 0.;
    for (size_t i = 0; i < stretches.size();)
    {
        const double from = stretches[i].first;
        double to = stretches[i].second;
        for (++i; i < stretches.size() && stretches[i].first <= to; ++i)
            to = std::max(to, stretches[i].second);
        total += to - from;
    }
    return total;
}

// A path of the pattern, placed where the G-code prints it, and the stretches of it the G-code's moves cover
struct PlacedPath
{
    size_t cell = 0;                                             // its cell number n; 0 for a path outside the cells
    std::vector<Vec2d> points;                                   // in G-code coordinates
    std::vector<double> lengths;                                 // per segment, from the pattern's own points
    std::vector<std::vector<std::pair<double, double>>> covered; // per segment, the stretches its moves cover,
                                                                 // measured from a
    Vec2d lowest = Vec2d::Zero(), highest = Vec2d::Zero();       // its points' box, grown by the position tolerance
    bool line_part = false;                                      // Lines pattern: one part of a line, which must
                                                                 // print at a set feed rate
    bool fast = false;                                           // that part is the fast one
    bool first_layer = false;                                    // the path is on the first layer
    double feed = 0.; // a line part's feed rate, mm/min; on the first layer, the most it may print at
};

// One cell, or cell 0 for the first layer, every path of which is outside the cells, and what the check found in its
// moves
struct CellTally
{
    CommandTally read;                        // its number and value, and the values in force at its checked moves
    size_t foreign = 0, stray = 0;            // counted on cell 0 only, whatever the layer
    bool first_layer_command = false;         // cell 0 only: the first layer has a ;CAL set line of the action
    bool uncovered = false;                   // true when its moves leave one of its paths uncovered by more than
                                              // the tolerance
    double length = 0., of = 0.;              // mm: the total length its moves cover on its paths, and the total
                                              // length of those paths
    std::optional<double> fast_feed;          // the feed rate of its first fast part move
    const char *off_part = nullptr;           // the part, fast or slow, of its first move that printed off its
                                              // part's feed rate; null when there is none
    double off_expected = 0., off_found = 0.; // that move's expected and actual feed rates, mm/min
};

// A straight wall move of a layer before the layer's first command line
struct WaitingMove
{
    size_t layer = 0;
    Vec2d from = Vec2d::Zero(), to = Vec2d::Zero();
    HeldValue held;
    double feed = 0.;
};

void write_cell_line(const CellTally &cell, const std::string &action, const char *why)
{
    if (!debug_enabled(DBG_PERIMETERS))
        return;
    const CommandTally &read = cell.read;
    const std::string line = read.line.has_value() ? std::to_string(*read.line) : std::string("none");
    // found= is the value in force at the first move that printed with another value; otherwise the cell's own value
    // if a checked move printed with it; otherwise none
    std::string found = read.found;
    if (found.empty())
        found = read.under_expected ? read.expected : std::string("none");
    // f= is the feed rate of the first move off its part's feed rate; otherwise that of the first move on a fast part;
    // otherwise none
    std::string feed = "none";
    if (cell.off_part != nullptr)
        feed = calibration_number_token(cell.off_found);
    else if (cell.fast_feed.has_value())
        feed = calibration_number_token(*cell.fast_feed);
    dbg_log(DBG_PERIMETERS, 0., "CALREAL",
            "cell=%s action=%s expected=%s found=%s moves=%zu off=%zu skipped=%zu unread=%zu line=%s length=%s of=%s "
            "f=%s why=%s",
            read.number.c_str(), action.c_str(), read.expected.c_str(), found.c_str(), read.moves, read.off,
            read.skipped, read.unread, line.c_str(), calibration_number_token(cell.length).c_str(),
            calibration_number_token(cell.of).c_str(), feed.c_str(), why);
}

std::optional<CalibrationCause> check_cell_sweep(const Print &print, const Calibration &calibration,
                                                 std::string_view gcode)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const std::string &action = resolved.swept;
    // Every cause ends with the pattern's name: pa_pattern (groups) for Corners, pa_lines (lines) for any other
    // pattern
    const bool corners = resolved.drawn.has_value() && resolved.drawn->kind == DrawnPatternKind::Corners;
    const std::string pattern_name = corners ? "pa_pattern" : "pa_lines";
    const auto unreadable_cell = [&](const std::string &cell, const char *why)
    {
        return CalibrationCause{CalibrationCode::realised_unreadable, {cell, action, why, pattern_name}};
    };

    // Validation refuses a G-code flavour with no command row before slicing, so this is a guard
    const CalibrationCommandRow *row = calibration_command_row(action, print.config().gcode_flavor.value);
    if (row == nullptr)
        return unreadable_cell("0", "no_row");

    // Cell n, counted from 1, prints with the value of band n - 1. Cell 0 is the first layer, every path of which is
    // outside the cells. It prints at the pressure advance in force at the test's extruder, which the engine writes
    // before the first layer change line.
    const size_t cell_count = resolved.bands.size();
    std::vector<CellTally> cells(cell_count + 1);
    for (size_t n = 0; n <= cell_count; ++n)
    {
        cells[n].read.number = std::to_string(n);
        cells[n].read.expected = n > 0 ? calibration_number_token(resolved.bands[n - 1].value)
                                       : first_layer_expected(print.config(), resolved.extruder);
        // The pressure advance's row has one argument, so a cell's list is its value alone
        expect_value_alone(cells[n].read);
    }
    // Guard: the check before slicing refuses a test whose pressure advance is not enabled at its extruder. Without a
    // value, every move of the first layer is off.
    if (cells[0].read.expected == "none")
        DBG_COUNT("CAL_REALISED_FIRST_LAYER_GUARD");

    // The pattern of the first object that has one, and the centre of that object's first layer
    const PrintObject *object = nullptr;
    std::optional<DrawnPattern> pattern;
    for (const PrintObject *candidate : print.objects())
    {
        pattern = calibration_drawn_pattern(print, *candidate);
        if (pattern.has_value())
        {
            object = candidate;
            break;
        }
    }
    const std::optional<Point> centre = object != nullptr ? calibration_drawn_centre(*object) : std::nullopt;
    // Guard: a test swept by cell must be drawn by a recipe that sweeps by cell, on a sliced object with an instance,
    // with one cell per band. Each path belongs to one cell or to none, and every cell needs at least one path,
    // because a value with no path would print nowhere. Every path of the first layer must be outside the cells and
    // every path above it in one, because the first layer prints at the filament's own value.
    bool drawn = calibration.recipe_ptr() != nullptr && calibration.recipe().sweep.axis == CalibrationAxis::Cell &&
                 object != nullptr && pattern.has_value() && pattern->refused == DrawnRefusal::None &&
                 !pattern->paths.empty() && centre.has_value() && !object->instances().empty() &&
                 resolved.drawn.has_value() && resolved.drawn->count >= 0 &&
                 size_t(resolved.drawn->count) == cell_count;
    std::vector<char> named(cell_count, 0);
    size_t named_cells = 0;
    for (size_t i = 0; drawn && i < pattern->paths.size(); ++i)
    {
        const int cell = pattern->paths[i].cell;
        drawn = cell >= -1 && cell < int(cell_count);
        if (drawn && cell >= 0 && named[size_t(cell)] == 0)
        {
            named[size_t(cell)] = 1;
            ++named_cells;
        }
    }
    drawn = drawn && named_cells == cell_count && drawn_first_layer_outside_cells(*pattern);
    if (!drawn)
    {
        DBG_COUNT("CAL_REALISED_NO_PATTERN");
        write_cell_line(cells[0], action, "no_pattern");
        return unreadable_cell("0", "no_pattern");
    }

    // The object's layers, listed as for a command sweep and in the order of their heights; a path's layer is an index
    // into this list
    const std::optional<std::vector<coordf_t>> object_layers = object_layers_of(*object);
    if (!object_layers.has_value())
        return unreadable_cell("0", "no_layers");
    std::vector<PrintLayer> layers;
    const double z_offset = print.config().z_offset.value + print.config().bed_type_z_offset.value;
    const coordf_t z_min = object->slicing_parameters().object_print_z_min;
    for (size_t i = 0; i + 1 < object_layers->size(); i += 2)
    {
        PrintLayer layer;
        layer.print_z = snap_print_z_whole_mm((*object_layers)[i + 1] + z_min) + z_offset;
        layer.first = i == 0;
        layers.push_back(layer);
    }

    // Lines pattern: above the first layer each part of a line must print at a set feed rate, the fast part at its
    // speed after the flow limit and the slow parts at the perimeter speed of the first layer's region. On the first
    // layer every part prints with the slow role, and the First layer speed may slow it down, so a part there must
    // print no faster than the slow parts. The Corners pattern checks no feed rate.
    const bool lines = !corners;
    double fast_feed = 0., slow_feed = 0.;
    if (lines)
    {
        const PrintRegionConfig *config = nullptr;
        if (!layers.empty())
            config = region_config_at(*object, 0.5 * ((*object_layers)[0] + (*object_layers)[1]));
        if (config == nullptr)
        {
            count_no_region();
            write_cell_line(cells[0], action, "no_pattern");
            return unreadable_cell("0", "no_pattern");
        }
        fast_feed = 60. * (resolved.fast_speed_held_by_flow > 0. ? resolved.fast_speed_held_by_flow
                                                                 : resolved.fast_speed_asked);
        slow_feed = 60. * config->get_abs_value("perimeter_speed");
    }

    // A point of the pattern appears in the G-code at origin plus that point, as the generator places it. The origin
    // is the centre of the first layer's slices plus the first instance's shift, minus the tool's offset.
    const Point &shift = object->instances().front().shift;
    const ConfigOptionPoints &tool_offsets = print.config().extruder_offset;
    // Bounds guard: when no extruder offsets are listed, no tool is offset
    const Vec2d tool_offset = tool_offsets.values.empty()
                                  ? Vec2d(0., 0.)
                                  : Vec2d(tool_offsets.get_at(size_t(std::max(resolved.extruder, 0))));
    const Vec2d origin = Vec2d(unscaled<double>(centre->x()), unscaled<double>(centre->y())) +
                         Vec2d(unscaled<double>(shift.x()), unscaled<double>(shift.y())) - tool_offset;
    const Vec2d box_lowest = origin + Vec2d(pattern->lowest.x, pattern->lowest.y);
    const Vec2d box_highest = origin + Vec2d(pattern->highest.x, pattern->highest.y);

    // Every path is placed in the pattern's order and listed on its layer when the object has that layer. A path on a
    // layer the object does not have matches no move.
    const Vec2d tolerance(CAL_DRAWN_POSITION_TOLERANCE_MM, CAL_DRAWN_POSITION_TOLERANCE_MM);
    std::vector<PlacedPath> paths(pattern->paths.size());
    std::vector<std::vector<size_t>> layer_paths(layers.size());
    for (size_t i = 0; i < pattern->paths.size(); ++i)
    {
        const DrawnPath &path = pattern->paths[i];
        PlacedPath &placed = paths[i];
        placed.cell = path.cell < 0 ? 0 : size_t(path.cell) + 1;
        for (size_t p = 0; p < path.points.size(); ++p)
        {
            const Vec2d point = origin + Vec2d(path.points[p].x, path.points[p].y);
            placed.points.push_back(point);
            placed.lowest = p == 0 ? point : Vec2d(placed.lowest.cwiseMin(point));
            placed.highest = p == 0 ? point : Vec2d(placed.highest.cwiseMax(point));
            if (p > 0)
                placed.lengths.push_back(
                    std::hypot(path.points[p].x - path.points[p - 1].x, path.points[p].y - path.points[p - 1].y));
        }
        placed.lowest -= tolerance;
        placed.highest += tolerance;
        placed.covered.resize(placed.lengths.size());
        // A line part is a path that continues the one before it, or that the next path on its layer continues
        if (lines)
        {
            const bool continued = i + 1 < pattern->paths.size() && pattern->paths[i + 1].layer == path.layer &&
                                   pattern->paths[i + 1].continues;
            placed.line_part = path.continues || continued;
            placed.fast = path.role == DrawnRole::ExternalPerimeter;
            placed.first_layer = path.layer == 0;
            placed.feed = placed.fast && !placed.first_layer ? fast_feed : slow_feed;
        }
        if (path.layer >= 0 && size_t(path.layer) < layers.size())
            layer_paths[size_t(path.layer)].push_back(i);
    }

    // A straight wall move on a placed layer belongs to the first path of its layer, in the pattern's order, that has
    // a segment within the position tolerance of both ends of the move, and it covers the stretch between the
    // projections of its ends on that segment. A move that matches no path is stray.
    const auto test_move = [&](size_t layer, const Vec2d &from, const Vec2d &to, const HeldValue &at, double at_feed)
    {
        for (const size_t index : layer_paths[layer])
        {
            PlacedPath &path = paths[index];
            const auto in_box = [&path](const Vec2d &point)
            {
                return point.x() >= path.lowest.x() && point.x() <= path.highest.x() && point.y() >= path.lowest.y() &&
                       point.y() <= path.highest.y();
            };
            if (!in_box(from) || !in_box(to))
                continue;
            for (size_t s = 0; s < path.lengths.size(); ++s)
            {
                const Vec2d &a = path.points[s];
                const Vec2d &b = path.points[s + 1];
                if (distance_to_segment(from, a, b) > CAL_DRAWN_POSITION_TOLERANCE_MM ||
                    distance_to_segment(to, a, b) > CAL_DRAWN_POSITION_TOLERANCE_MM)
                    continue;
                const double t0 = foot_along(from, a, b, path.lengths[s]);
                const double t1 = foot_along(to, a, b, path.lengths[s]);
                path.covered[s].emplace_back(std::min(t0, t1), std::max(t0, t1));
                CellTally &cell = cells[path.cell];
                test_moves(cell.read, at, 1);
                if (path.line_part)
                {
                    if (path.fast && !cell.fast_feed.has_value())
                        cell.fast_feed = at_feed;
                    const double over = at_feed - path.feed;
                    const bool off = path.first_layer ? over > CAL_REALISED_FEED_TOLERANCE_MM_MIN
                                                      : std::abs(over) > CAL_REALISED_FEED_TOLERANCE_MM_MIN;
                    if (cell.off_part == nullptr && off)
                    {
                        cell.off_part = path.fast ? "fast_part" : "slow_part";
                        cell.off_expected = path.feed;
                        cell.off_found = at_feed;
                    }
                }
                return;
            }
        }
        ++cells[0].stray;
        count_stray_move();
    };

    // Walk the G-code as a command sweep's walk does, tracking the ;TYPE: role and the feed rate in force as well as
    // the value. The commands are read from the first line, so the engine's command before the first layer change line
    // sets the first layer's value. On each placed layer above the first, the wall moves before the layer's first
    // command line are held back until that line comes. The first layer has no command line, so its wall moves are
    // checked when it ends.
    const std::string extrusion_axis = get_extrusion_axis(print.config());
    const char e_word = extrusion_axis.empty() ? char(0) : upper(extrusion_axis.front());
    bool xy_relative = false;
    bool e_relative = print.config().use_relative_e_distances.value;
    double x = 0., y = 0., e = 0., feed = 0.;
    bool in_region = false;
    bool end_behind = false; // an end line comes after the last layer change line, with no other one behind it
    HeldValue held = no_command(row->args.size());
    CellRole role = CellRole::Foreign;
    // The layer the last layer change line moved to, and whether that layer's first command line has been seen
    bool placed = false;
    size_t layer = 0;
    bool started = false;
    std::vector<WaitingMove> waiting;
    bool awaiting_z = false;
    // Extruding moves after a layer change line whose height matches no layer of the object
    bool change_line_counted = false;
    std::optional<double> change_z;
    size_t unplaced_lines = 0;
    double unplaced_length = 0.;
    std::string first_unplaced_z;
    size_t line_number = 0;
    const bool from_first_line = reads_commands_from_first_line(action);

    // When a layer ends without a command line, its held-back moves are checked against the paths
    const auto test_waiting = [&]()
    {
        for (const WaitingMove &move : waiting)
            test_move(move.layer, move.from, move.to, move.held, move.feed);
        waiting.clear();
    };

    for (size_t start = 0; start < gcode.size();)
    {
        size_t end = gcode.find('\n', start);
        if (end == std::string_view::npos)
            end = gcode.size();
        std::string_view line = gcode.substr(start, end - start);
        start = end + 1;
        ++line_number;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);

        const bool layer_change = line.substr(0, 13) == ";LAYER_CHANGE";
        in_region = in_region || layer_change;
        if (in_region && is_end_line(line, "action", action))
        {
            end_behind = end_stands_alone(gcode.substr(std::min(start, gcode.size())), "action", action);
            break;
        }
        if (in_region || from_first_line)
            take_command_line(*row, line, resolved.extruder, line_number, held);
        if (line.empty())
            continue;

        if (line.front() == ';')
        {
            if (layer_change)
            {
                test_waiting();
                placed = false;
                awaiting_z = true;
                change_line_counted = false;
                change_z.reset();
            }
            else if (awaiting_z && line.substr(0, 3) == ";Z:")
            {
                double z = 0.;
                std::string_view text = line.substr(3);
                while (!text.empty() && is_space(text.back()))
                    text.remove_suffix(1);
                const bool read = parse_number(text, z);
                const PrintLayer *at = read ? layer_at(layers, z) : nullptr;
                if (read)
                    change_z = z;
                awaiting_z = false;
                placed = at != nullptr;
                if (at != nullptr)
                    layer = size_t(at - layers.data());
                started = false;
            }
            else if (line.substr(0, 6) == ";TYPE:")
            {
                std::string_view type = line.substr(6);
                while (!type.empty() && is_space(type.back()))
                    type.remove_suffix(1);
                role = cell_role_of(type);
            }
            else if (placed && layer == 0 && line.substr(0, 9) == ";CAL set " && field_of(line, "action") == action)
            {
                // The first layer prints at the filament's own value, so a line of the schedule there refuses the test
                cells[0].first_layer_command = true;
            }
            else if (placed && !started && line.substr(0, 9) == ";CAL set " && field_of(line, "action") == action)
            {
                // A wall move before the layer's first command line that stays clear of the pattern's box comes from
                // the user's layer G-code and is skipped; one that touches the box is stray
                for (const WaitingMove &move : waiting)
                {
                    if (meets_box(move.from, move.to, box_lowest, box_highest))
                    {
                        ++cells[0].stray;
                        count_stray_move();
                    }
                    else
                        ++cells[0].read.skipped;
                }
                waiting.clear();
                started = true;
            }
            continue;
        }

        std::string_view code = line.substr(0, std::min(line.find(';'), line.find('*')));
        GCodeWords words;
        if (!read_words(code, words))
            continue;

        if (words.letter == 'M')
        {
            if (words.number == 82)
                e_relative = false;
            else if (words.number == 83)
                e_relative = true;
            continue;
        }
        switch (words.number)
        {
        case 90:
            xy_relative = false;
            continue;
        case 91:
            xy_relative = true;
            continue;
        case 92:
        {
            const bool none = !words.has_word('X') && !words.has_word('Y') && !(e_word && words.has_word(e_word));
            if (none || words.has_word('X'))
                x = words.has_word('X') ? words.word('X') : 0.;
            if (none || words.has_word('Y'))
                y = words.has_word('Y') ? words.word('Y') : 0.;
            if (none || (e_word && words.has_word(e_word)))
                e = e_word && words.has_word(e_word) ? words.word(e_word) : 0.;
            continue;
        }
        case 28:
        {
            const bool all = !words.seen_word('X') && !words.seen_word('Y') && !words.seen_word('Z');
            if (all || words.seen_word('X'))
                x = 0.;
            if (all || words.seen_word('Y'))
                y = 0.;
            continue;
        }
        case 0:
        case 1:
        case 2:
        case 3:
            break;
        default:
            continue;
        }

        if (words.has_word('F'))
            feed = words.word('F');
        const double x1 = xy_relative ? x + (words.has_word('X') ? words.word('X') : 0.)
                                      : (words.has_word('X') ? words.word('X') : x);
        const double y1 = xy_relative ? y + (words.has_word('Y') ? words.word('Y') : 0.)
                                      : (words.has_word('Y') ? words.word('Y') : y);
        double e_delta = 0.;
        if (e_word && words.has_word(e_word))
        {
            const double value = words.word(e_word);
            const bool relative = xy_relative || e_relative;
            e_delta = relative ? value : value - e;
            e = relative ? e + value : value;
        }
        const double length = words.number >= 2 ? arc_length(x, y, x1, y1, words, words.number == 2)
                                                : std::hypot(x1 - x, y1 - y);
        const Vec2d from(x, y);
        const Vec2d to(x1, y1);
        x = x1;
        y = y1;

        // An extruding move: its XY length and its E both advance. Before the first layer change line it is the
        // start G-code's.
        if (!in_region || e_delta <= 0. || length <= 0.)
            continue;
        if (!placed)
        {
            if (!change_line_counted)
            {
                change_line_counted = true;
                if (++unplaced_lines == 1)
                    first_unplaced_z = change_z.has_value() ? calibration_number_token(*change_z) : "none";
            }
            unplaced_length += length;
            continue;
        }
        if (role == CellRole::NotRead)
            continue;
        if (role == CellRole::Foreign)
        {
            ++cells[0].foreign;
            count_foreign_move();
            continue;
        }
        // An arc matches no path of the pattern, wherever it lies
        if (words.number >= 2)
        {
            ++cells[0].stray;
            count_stray_move();
            continue;
        }
        if (started)
            test_move(layer, from, to, held, feed);
        else
            waiting.push_back({layer, from, to, held, feed});
    }
    test_waiting();
    if (unplaced_lines > 0)
        note_unplaced(unplaced_lines, unplaced_length, first_unplaced_z, z_offset);

    // A path's cover is the union of its moves' stretches, segment by segment
    for (const PlacedPath &path : paths)
    {
        double length = 0., covered = 0.;
        for (size_t s = 0; s < path.lengths.size(); ++s)
        {
            length += path.lengths[s];
            covered += union_length(path.covered[s]);
        }
        CellTally &cell = cells[path.cell];
        cell.of += length;
        cell.length += covered;
        if (length - covered > CAL_REALISED_COVER_TOLERANCE_MM)
            cell.uncovered = true;
    }

    // Judge each cell by the first reason below that applies, starting with cell 0, and write every cell's debug line
    // before the first refusal is returned
    std::optional<CalibrationCause> failure;
    for (size_t n = 0; n <= cell_count; ++n)
    {
        const CellTally &cell = cells[n];
        const CommandTally &read = cell.read;
        const char *why = "ok";
        bool unreadable = true;
        std::optional<CalibrationCause> cause;
        // Without one end line after the last layer change, the walk may have run on into the end G-code or stopped
        // before the last layer's moves, so the last cell's moves may not be its own
        if (n == cell_count && !end_behind)
            why = "no_end";
        else if (cell.first_layer_command)
            why = FIRST_LAYER_COMMAND;
        else if (cell.foreign > 0)
            why = "foreign";
        else if (cell.stray > 0)
            why = "stray";
        else if (cell.uncovered)
            why = "no_move";
        else if (read.before_command)
            why = "before_command";
        else if (read.unread > 0)
            why = "untold";
        // The first layer has no value of the test, so cell 0 is never refused as a mismatch
        else if (n == 0 && read.off > 0)
            why = FIRST_LAYER_VALUE;
        else if (n == 0 && cell.off_part != nullptr)
            why = "speed";
        else
        {
            unreadable = false;
            if (read.off > 0)
            {
                why = "mismatch";
                cause = CalibrationCause{CalibrationCode::realised_mismatch,
                                         {read.number, action, read.expected, read.found, pattern_name}};
            }
            // The two speeds as mm/s
            else if (cell.off_part != nullptr)
            {
                why = "speed";
                cause = CalibrationCause{CalibrationCode::realised_mismatch,
                                         {read.number, cell.off_part, calibration_number_token(cell.off_expected / 60.),
                                          calibration_number_token(cell.off_found / 60.), pattern_name}};
            }
        }
        if (unreadable)
            cause = unreadable_cell(read.number, why);
        // One counter reads the first layer of both sweeps of the pressure advance
        if (n == 0 && unreadable && is_first_layer_reason(why))
            count_first_layer_refused();
        if (read.skipped > 0)
            count_skipped();
        if (read.unread > 0)
            count_unread();
        write_cell_line(cell, action, why);
        if (cause.has_value() && !failure.has_value())
            failure = std::move(cause);
    }
    // If extruding moves followed a layer change line that matches no layer of the object, and nothing else refused
    // the test, the test counts as not read
    if (unplaced_lines > 0 && !failure.has_value())
        failure = unreadable_cell("0", "unplaced");
    return failure;
}

// ---- a flow swept by height: each band's layers, feed and volume, read from the G-code

// True for a role line of a wall: every perimeter role the generator writes
bool is_wall_type(std::string_view type)
{
    const GCodeExtrusionRole role = string_to_gcode_extrusion_role(type);
    return role == GCodeExtrusionRole::Perimeter || role == GCodeExtrusionRole::ExternalPerimeter ||
           role == GCodeExtrusionRole::OverhangPerimeter || role == GCodeExtrusionRole::InterlockingPerimeter;
}

// A flow test's band that could not be read, as its cause carries it: band counts from 0
CalibrationCause flow_unreadable(size_t band)
{
    return {CalibrationCode::realised_unreadable, {calibration_number_token(double(band + 1)), "flow"}};
}

// One layer of a flow test's band as the G-code prints it
struct FlowLayerRead
{
    int band = -1;
    bool ridge = false;   // the layer is in its band's ridge
    double height = 0.;   // mm: its ;Z: less the one before
    double foot = 0.;     // mm: the ;Z: before it, in the object's coordinates
    double top = 0.;      // mm: its ;Z: less the Z offsets
    double expected = 0.; // mm³ for each mm: its band's wall at the layer's own height times the extrusion multiplier
    std::map<double, double> length_by_feed; // mm/min to mm of the wall moves' length
    double length = 0.;                      // mm of wall moves
    double volume = 0.;                      // mm³ those moves lay
    size_t moves = 0;                        // wall moves
    size_t skipped = 0;                      // wall moves too short to be read by themselves
    size_t off = 0;                          // wall moves read by themselves whose volume for each mm is off
    double read = 0.;                        // mm: the length of the wall moves read by themselves
    bool moved = false;                      // the tower's one layer the slicer moved onto a whole millimeter
    bool height_off = false;
};

// How much of a tally's length prints at the feed expected, and the feeds that cover the most of it
struct FeedReading
{
    double share = 0.;
    double dominant = 0.; // the feed that covers the most length, the expected one taken with its tolerance
    double other = 0.;    // of the feeds that are not the expected one, the one that covers the most length
};

FeedReading read_feed(const std::map<double, double> &length_by_feed, double length, double expected_feed)
{
    FeedReading reading;
    double at_expected = 0.;
    double expected_peak = expected_feed;
    double expected_peak_length = 0.;
    double other_length = 0.;
    for (const auto &[feed_rate, part] : length_by_feed)
        if (std::abs(feed_rate - expected_feed) <= CAL_REALISED_FEED_TOLERANCE_MM_MIN)
        {
            at_expected += part;
            if (part > expected_peak_length)
            {
                expected_peak = feed_rate;
                expected_peak_length = part;
            }
        }
        else if (part > other_length)
        {
            reading.other = feed_rate;
            other_length = part;
        }
    reading.share = length > 0. ? at_expected / length : 0.;
    reading.dominant = at_expected >= other_length ? expected_peak : reading.other;
    return reading;
}

// The check after slicing of a flow test. Each band is read against the width, the layer height and the speed it was
// resolved with, over its object's layers placed by their ;Z: lines: each layer's height, which is its ;Z: less the one
// before; the band's feed on CAL_REALISED_MIN_SHARE of its wall length and of its ridge's layers taken alone; and the
// volume for each millimeter of every wall move longer than CAL_FLOW_MOVE_READ_MM and of each layer's walls, against
// the band's wall at the layer's own height times the extrusion multiplier, with no Flow ratio. The one layer of the
// tower whose top the slicer may move onto a whole millimeter is read at its own height. A band off is refused with the
// flow it asks for and the flow found, a band with no wall move as not read, and every band writes its line before the
// first refusal is returned. The ridges are read after, as on every test with ridges.
std::optional<CalibrationCause> check_flow_sweep(const Print &print, const Calibration &calibration,
                                                 std::string_view gcode)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const size_t band_count = resolved.bands.size();

    // The layers of the test's object, each in its band and its ridge by its middle, as the speed check lists them
    std::vector<PrintLayer> layers;
    std::vector<int> band_layer_counts(band_count, 0);
    int first_layer_in = -1;
    const double z_offset = print.config().z_offset.value + print.config().bed_type_z_offset.value;
    double z_min = 0.;
    bool any_object = false;
    bool layers_listed = true;
    for (const PrintObject *object : print.objects())
    {
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration.owns(model_object->id()))
            continue;
        any_object = true;
        const std::optional<std::vector<coordf_t>> listed = object_layers_of(*object);
        if (!listed.has_value())
        {
            layers_listed = false;
            continue;
        }
        const std::vector<coordf_t> &object_layers = *listed;
        z_min = object->slicing_parameters().object_print_z_min;
        for (size_t i = 0; i + 1 < object_layers.size(); i += 2)
        {
            const coordf_t slice_z = 0.5 * (object_layers[i] + object_layers[i + 1]);
            PrintLayer layer;
            layer.print_z = snap_print_z_whole_mm(object_layers[i + 1] + z_min) + z_offset;
            layer.band = calibration_band_of(resolved, slice_z);
            layer.first = i == 0;
            // Bounds guard: the band function returns an index into resolved.bands or -1
            if (layer.band >= int(band_count))
                layer.band = -1;
            if (layer.band >= 0)
            {
                layer.mark = calibration_mark_of(resolved, slice_z) == layer.band;
                ++band_layer_counts[size_t(layer.band)];
                if (layer.first)
                    first_layer_in = layer.band;
            }
            layers.push_back(layer);
        }
    }
    if (!any_object)
    {
        // Guard: a flow test's print always holds its object
        DBG_COUNT("CAL_FLOW_NO_OBJECT");
        layers_listed = false;
    }
    std::stable_sort(layers.begin(), layers.end(),
                     [](const PrintLayer &a, const PrintLayer &b) { return a.print_z < b.print_z; });
    if (layers_listed)
        check_band_layers(resolved, band_layer_counts, first_layer_in, resolved.swept);

    // Walk the G-code as the speed check does. Each layer change line's ;Z: places the moves after it on a layer of the
    // object and gives that layer's height from the ;Z: before it. Each extruding wall move of a band's layer is tallied
    // by its feed, its length and the volume it lays.
    const std::string extrusion_axis = get_extrusion_axis(print.config());
    const char e_word = extrusion_axis.empty() ? char(0) : upper(extrusion_axis.front());
    const size_t tool = size_t(std::max(resolved.extruder, 0));
    const double multiplier = print.config().extrusion_multiplier.get_at(tool);
    const double diameter = print.config().filament_diameter.get_at(tool);
    // Under Use volumetric E an E word is the volume already
    const double mm3_per_e = print.config().use_volumetric_e.value ? 1. : 0.25 * PI * diameter * diameter;
    bool xy_relative = false;
    bool e_relative = print.config().use_relative_e_distances.value;
    double x = 0., y = 0., e = 0., feed = 0.;
    const PrintLayer *layer = nullptr;
    int layer_read = -1; // the read of the band's layer the moves are on, or -1
    bool awaiting_z = false;
    bool wall = false;
    // The ;Z: of the layer below; under the first layer the bed, at the Z offsets
    double z_below = z_offset + z_min;
    std::vector<FlowLayerRead> reads;
    bool change_line_read = false;
    bool change_line_counted = false;
    std::optional<double> change_z;
    size_t unplaced_lines = 0;
    double unplaced_length = 0.;
    std::string first_unplaced_z;

    for (size_t start = 0; start < gcode.size();)
    {
        size_t end = gcode.find('\n', start);
        if (end == std::string_view::npos)
            end = gcode.size();
        std::string_view line = gcode.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty())
            continue;

        if (line.front() == ';')
        {
            if (line.substr(0, 13) == ";LAYER_CHANGE")
            {
                layer = nullptr;
                layer_read = -1;
                awaiting_z = true;
                change_line_read = true;
                change_line_counted = false;
                change_z.reset();
            }
            else if (awaiting_z && line.substr(0, 3) == ";Z:")
            {
                double z = 0.;
                std::string_view text = line.substr(3);
                while (!text.empty() && is_space(text.back()))
                    text.remove_suffix(1);
                awaiting_z = false;
                if (!parse_number(text, z))
                    continue;
                change_z = z;
                layer = layer_at(layers, z);
                if (layer != nullptr && layer->band >= 0 && !layer->first)
                {
                    const CalibrationBand &band = resolved.bands[size_t(layer->band)];
                    FlowLayerRead read;
                    read.band = layer->band;
                    read.ridge = layer->mark;
                    read.height = z - z_below;
                    read.foot = z_below - z_offset - z_min;
                    read.top = z - z_offset;
                    read.expected = calibration_flow_area(band.width, read.height) * multiplier;
                    reads.push_back(std::move(read));
                    layer_read = int(reads.size()) - 1;
                }
                z_below = z;
            }
            else if (line.substr(0, 6) == ";TYPE:")
            {
                std::string_view type = line.substr(6);
                while (!type.empty() && is_space(type.back()))
                    type.remove_suffix(1);
                wall = is_wall_type(type);
            }
            continue;
        }

        std::string_view code = line.substr(0, std::min(line.find(';'), line.find('*')));
        GCodeWords words;
        if (!read_words(code, words))
            continue;

        if (words.letter == 'M')
        {
            if (words.number == 82)
                e_relative = false;
            else if (words.number == 83)
                e_relative = true;
            continue;
        }
        switch (words.number)
        {
        case 90:
            xy_relative = false;
            continue;
        case 91:
            xy_relative = true;
            continue;
        case 92:
        {
            const bool none = !words.has_word('X') && !words.has_word('Y') && !(e_word && words.has_word(e_word));
            if (none || words.has_word('X'))
                x = words.has_word('X') ? words.word('X') : 0.;
            if (none || words.has_word('Y'))
                y = words.has_word('Y') ? words.word('Y') : 0.;
            if (none || (e_word && words.has_word(e_word)))
                e = e_word && words.has_word(e_word) ? words.word(e_word) : 0.;
            continue;
        }
        case 28:
        {
            const bool all = !words.seen_word('X') && !words.seen_word('Y') && !words.seen_word('Z');
            if (all || words.seen_word('X'))
                x = 0.;
            if (all || words.seen_word('Y'))
                y = 0.;
            continue;
        }
        case 0:
        case 1:
        case 2:
        case 3:
            break;
        default:
            continue;
        }

        if (words.has_word('F'))
            feed = words.word('F');
        const double x1 = xy_relative ? x + (words.has_word('X') ? words.word('X') : 0.)
                                      : (words.has_word('X') ? words.word('X') : x);
        const double y1 = xy_relative ? y + (words.has_word('Y') ? words.word('Y') : 0.)
                                      : (words.has_word('Y') ? words.word('Y') : y);
        double e_delta = 0.;
        if (e_word && words.has_word(e_word))
        {
            const double value = words.word(e_word);
            const bool relative = xy_relative || e_relative;
            e_delta = relative ? value : value - e;
            e = relative ? e + value : value;
        }
        const double length = words.number >= 2 ? arc_length(x, y, x1, y1, words, words.number == 2)
                                                : std::hypot(x1 - x, y1 - y);
        x = x1;
        y = y1;

        // An extruding move of a wall role; a move with no length, such as a retraction undone, lays no wall
        if (words.number == 0 || e_delta <= 0. || length <= 0. || !wall)
            continue;
        if (layer == nullptr)
        {
            // Before the first layer change line the move comes from the start G-code; after a layer change line that
            // matches no layer of the object, it is a wall move that no band's reading counts
            if (change_line_read)
            {
                if (!change_line_counted)
                {
                    change_line_counted = true;
                    if (++unplaced_lines == 1)
                        first_unplaced_z = change_z.has_value() ? calibration_number_token(*change_z) : "none";
                }
                unplaced_length += length;
            }
            continue;
        }
        // On a band's layer above its object's first
        if (layer_read < 0)
            continue;
        FlowLayerRead &read = reads[size_t(layer_read)];
        const double volume = e_delta * mm3_per_e;
        read.length_by_feed[feed] += length;
        read.length += length;
        read.volume += volume;
        ++read.moves;
        if (length > CAL_FLOW_MOVE_READ_MM)
        {
            read.read += length;
            // A layer with no height to read a wall at is refused for its height
            if (read.expected > 0. && std::abs(volume / length / read.expected - 1.) > CAL_FLOW_VOLUME_TOLERANCE)
                ++read.off;
        }
        else
            ++read.skipped;
    }

    if (unplaced_lines > 0)
        note_unplaced(unplaced_lines, unplaced_length, first_unplaced_z, z_offset);

    // Each layer's height against its band's, in the order printed. The first layer off by no more than
    // CAL_FLOW_MOVED_LAYER_MM whose top is a whole millimeter is the one the slicer moved, read at its own height; any
    // other layer off is a miss.
    bool moved_taken = false;
    for (FlowLayerRead &read : reads)
    {
        const double off = std::abs(read.height - resolved.bands[size_t(read.band)].layer_height);
        if (off <= CAL_FLOW_HEIGHT_TOLERANCE_MM + CAL_FLOW_SLACK_MM)
            continue;
        const bool whole = std::abs(read.top - std::round(read.top)) <= CAL_FLOW_WHOLE_MM_TOLERANCE + CAL_FLOW_SLACK_MM;
        if (!moved_taken && whole && off <= CAL_FLOW_MOVED_LAYER_MM + CAL_FLOW_SLACK_MM)
        {
            moved_taken = true;
            read.moved = true;
            continue;
        }
        read.height_off = true;
    }
    if (moved_taken)
        DBG_COUNT("CAL_FLOW_LAYER_MOVED");

    // Each band's first layer against the band's bound; one that starts off it is counted once and passes
    std::vector<int> first_read(band_count, -1);
    for (size_t i = 0; i < reads.size(); ++i)
        if (first_read[size_t(reads[i].band)] < 0)
            first_read[size_t(reads[i].band)] = int(i);
    bool apart = false;
    for (size_t b = 0; b < band_count; ++b)
        if (first_read[b] >= 0 && std::abs(reads[size_t(first_read[b])].foot - resolved.bands[b].lower_mm) >
                                      CAL_FLOW_HEIGHT_TOLERANCE_MM + CAL_FLOW_SLACK_MM)
            apart = true;
    if (apart)
        DBG_COUNT("CAL_FLOW_TOPS_APART");

    // Every band is read, and writes its line, before the first refusal is returned
    std::optional<CalibrationCause> failure;
    if (!layers_listed)
        failure = flow_unreadable(0);
    for (size_t b = 0; b < band_count; ++b)
    {
        const CalibrationBand &band = resolved.bands[b];
        const double expected_feed = std::round(band.speed * 60.);
        std::map<double, double> band_feeds, ridge_feeds;
        double length = 0., volume = 0., ridge_length = 0., ridge_volume = 0., read_length = 0.;
        size_t layer_count = 0, moved = 0, moves = 0, skipped = 0, off_moves = 0;
        bool height_miss = false, total_miss = false;
        // The flow of the layer farthest from the band's, the moved layer aside
        double found = 0.;
        double worst = -1.;
        for (const FlowLayerRead &read : reads)
        {
            if (read.band != int(b))
                continue;
            ++layer_count;
            moved += read.moved ? 1 : 0;
            moves += read.moves;
            skipped += read.skipped;
            off_moves += read.off;
            read_length += read.read;
            height_miss = height_miss || read.height_off;
            for (const auto &[feed_rate, part] : read.length_by_feed)
            {
                band_feeds[feed_rate] += part;
                if (read.ridge)
                    ridge_feeds[feed_rate] += part;
            }
            length += read.length;
            volume += read.volume;
            if (read.ridge)
            {
                ridge_length += read.length;
                ridge_volume += read.volume;
            }
            if (read.length <= 0.)
                continue;
            const double per_mm = read.volume / read.length;
            if (read.expected > 0. && std::abs(per_mm / read.expected - 1.) > CAL_FLOW_VOLUME_TOLERANCE)
                total_miss = true;
            if (read.moved)
                continue;
            // As Max volumetric flow counts it: the wall before the extrusion multiplier, at the layer's dominant feed
            const double flow = per_mm / multiplier *
                                read_feed(read.length_by_feed, read.length, expected_feed).dominant / 60.;
            if (std::abs(flow - band.value) > worst)
            {
                worst = std::abs(flow - band.value);
                found = flow;
            }
        }

        std::string_view how = "ok";
        std::optional<CalibrationCause> cause;
        if (length <= 0.)
        {
            DBG_COUNT("CAL_FLOW_BAND_UNREAD");
            how = "unread";
            cause = flow_unreadable(b);
        }
        else
        {
            const FeedReading pooled = read_feed(band_feeds, length, expected_feed);
            const FeedReading ridge = read_feed(ridge_feeds, ridge_length, expected_feed);
            const bool pooled_under = pooled.share < CAL_REALISED_MIN_SHARE;
            const bool ridge_under = ridge_length > 0. && ridge.share < CAL_REALISED_MIN_SHARE;
            const bool feed_miss = pooled_under || ridge_under;
            if (feed_miss)
            {
                // Under the share, found is at the feed that covers the most length among the others, so that it never
                // repeats the band's own flow
                const double per_mm = pooled_under ? volume / length : ridge_volume / ridge_length;
                found = per_mm / multiplier * (pooled_under ? pooled.other : ridge.other) / 60.;
            }
            else if (worst < 0.)
                found = volume / length / multiplier * pooled.dominant / 60.;
            if (height_miss)
                how = "height";
            else if (feed_miss)
                how = "feed";
            else if (off_moves > 0 || total_miss)
                how = "volume";
            if (how != "ok")
            {
                DBG_COUNT("CAL_FLOW_BAND_OFF");
                cause = CalibrationCause{CalibrationCode::realised_mismatch,
                                         {calibration_number_token(double(b + 1)), "flow",
                                          calibration_number_token(band.value), calibration_number_token(found)}};
            }
        }
        if (debug_enabled(DBG_PERIMETERS))
        {
            const std::string found_text = length > 0. ? calibration_number_token(found) : std::string("none");
            dbg_log(DBG_PERIMETERS, 0., "CALFLOW",
                    "band=%d flow=%s found=%s layers=%zu moved=%zu moves=%zu off=%zu skipped=%zu read=%s how=%s",
                    int(b + 1), calibration_number_token(band.value).c_str(), found_text.c_str(), layer_count, moved,
                    moves, off_moves, skipped, calibration_number_token(read_length).c_str(), std::string(how).c_str());
        }
        if (cause.has_value() && !failure.has_value())
            failure = std::move(cause);
    }
    // If extruding wall moves followed a layer change line that matches no layer of the object, and nothing else
    // refused the test, the test counts as not read
    if (unplaced_lines > 0 && !failure.has_value())
        failure = flow_unreadable(0);
    // The outline of each sliced layer against the ridges. A ridge that misses is refused with its band and the flow,
    // the form of this check's causes, and the reason is on the miss's line.
    if (!resolved.marks.empty())
    {
        const std::optional<CalibrationCause> outline = check_marks_printed(print, calibration, true);
        if (outline.has_value() && !failure.has_value() && !outline->args.empty())
            failure = CalibrationCause{CalibrationCode::realised_unreadable, {outline->args.front(), "flow"}};
    }
    return failure;
}

// ---- a retraction set by band: every retraction read whole, as one record

// mm and mm/s: how far a retraction's length, the feed of one of its moves over 60, and its move back may be from what
// is expected
constexpr double CAL_STATE_TOLERANCE = 0.0001;
// mm: a wipe whose path is shorter has no rate read, because the rounding of its end point moves its rate too much
constexpr double CAL_STATE_WIPE_READ_MM = 0.2;
// A wipe retracts at this share of the retraction speed, and passes between the two bounds
constexpr double CAL_STATE_WIPE_SHARE = 0.95;
constexpr double CAL_STATE_WIPE_SHARE_LEAST = 0.94;
constexpr double CAL_STATE_WIPE_SHARE_MOST = 0.96;

// The number of a retraction that a mismatch names after its band
constexpr const char *STATE_LENGTH = "retraction_length";
constexpr const char *STATE_SPEED = "retraction_speed";
constexpr const char *STATE_BACK_SPEED = "deretraction_speed";
constexpr const char *STATE_BACK_EXTRA = "deretraction_extra";

// The retraction the print holds wherever no band's value is in force: the configuration the test's print was sliced
// with, at the test's tool, which has the filament's overrides and the test's print overrides laid on it
struct StateConfigured
{
    double length = 0.;      // mm
    double speed = 0.;       // mm/s, rounded as the writer rounds it
    double back_speed = 0.;  // mm/s, rounded as the writer rounds it; 0 follows the retraction speed
    double extra = 0.;       // mm
    bool extended = false;   // Extend wipe with a Wipe length above 0: a wipe is one straight move of that length
    double area = 1.;        // what one millimeter of filament is written as in E
    bool machinekit = false; // the firmware's own retraction is G22 and G23
};

// A speed as the writer writes a retraction's: rounded to a whole mm/s
double writer_speed(double speed)
{
    return std::floor(speed + 0.5);
}

// What one millimeter of filament is written as in E: the filament's cross-section under Use volumetric E, else 1
double filament_area(const PrintConfig &config, size_t tool)
{
    const double diameter = config.filament_diameter.get_at(tool);
    return config.use_volumetric_e.value ? 0.25 * PI * diameter * diameter : 1.;
}

// A retraction, or a firmware line, is read where it lies on a band's layer above the object's first, after the
// layer's first extruding move: the layer change's own retraction and the user's layer G-code come before that move
bool read_after_first_move(const PrintLayer *layer, bool started)
{
    return layer != nullptr && !layer->first && layer->band >= 0 && started;
}

// Under Extend wipe the wipe is one straight move of the Wipe length that carries the smaller of what is left of the
// retraction and its share of the speed, so a wipe that carries all that was left may be slower than that share
bool spread_wipe(bool extended, double wiped, double left)
{
    return extended && std::abs(wiped - left) <= CAL_STATE_TOLERANCE;
}

// One retraction: every move with E below 0 from the last extruding move to the next move with E above 0
struct StateRetraction
{
    int band = -1; // from 0
    bool mark = false;
    bool read = false;          // it began on a band's layer above the first, after that layer's first extruding move
    double length = 0.;         // mm of filament, every move summed
    double before_wipe = 0.;    // mm of filament retracted in place before the wipe
    std::vector<double> speeds; // mm/s of each move in place
    double wiped = 0.;          // mm of filament the wipe retracted
    double wipe_path = 0.;      // mm
    double wipe_time = 0.;      // s
    bool wipe_feed_missing = false; // a move of the wipe had no feed rate
};

// One number read for a band's [CALREAL] line: the first value read, or the first that was off once one is
struct StateFound
{
    std::optional<double> value;
    bool off = false;

    void take(double read, bool is_off)
    {
        if (off)
            return;
        if (is_off)
        {
            value = read;
            off = true;
        }
        else if (!value.has_value())
            value = read;
    }

    std::string text() const { return value.has_value() ? calibration_number_token(*value) : std::string("none"); }
};

// What the retractions of a band's layers above its ridge, or of its ridge's layers, read
struct StateTally
{
    bool has_layer = false;                // the part has a layer above the object's first
    size_t count = 0;                      // retractions read
    size_t wipes = 0;                      // wipes whose rate passed
    bool speed_read = false;               // a move in place or a wipe of CAL_STATE_WIPE_READ_MM or longer was read
    bool swept_off = false;                // the value the test sweeps was off
    bool held_off = false;                 // a value the test holds was off
    StateFound found;                      // the value the test sweeps
    StateFound speed;                      // the speed of the moves in place, or the one the wipe's rate stands for
    StateFound back;                       // the move back's speed
    StateFound extra;                      // what the move back gives more than the retraction took
    std::optional<CalibrationCause> cause; // the first refusal, in the order of the G-code
};

// The length and the speed a retraction is expected at
struct StateExpected
{
    double length = 0.;
    double speed = 0.;
};

// Judges one retraction and its move back into its part's tally. back_e is the move back's E in mm of filament,
// back_path its length in X and Y and back_speed its feed over 60; has_back is false where no move back was found.
void judge_retraction(StateTally &tally, const StateRetraction &retraction, const StateExpected &expected,
                      const StateConfigured &configured, bool length_test, const std::string &state, bool has_back,
                      double back_e, double back_path, double back_speed)
{
    const std::string band = calibration_number_token(double(retraction.band + 1));
    ++tally.count;
    // The first refusal is the part's cause. A value the test sweeps and a value it holds are counted apart.
    const auto refuse = [&](const char *what, double wanted, double found, bool swept)
    {
        (swept ? tally.swept_off : tally.held_off) = true;
        if (!tally.cause.has_value())
            tally.cause = CalibrationCause{CalibrationCode::realised_mismatch,
                                           {band, what, calibration_number_token(wanted),
                                            calibration_number_token(found)}};
    };

    // The length: every move summed; where 0 is expected there must be no retraction at all
    const bool length_off = std::abs(retraction.length - expected.length) > CAL_STATE_TOLERANCE;
    if (length_test)
        tally.found.take(retraction.length, length_off);
    if (length_off)
    {
        refuse(STATE_LENGTH, expected.length, retraction.length, length_test);
        return;
    }

    // The speed of each move in place
    for (const double speed : retraction.speeds)
    {
        const bool off = std::abs(speed - expected.speed) > CAL_STATE_TOLERANCE;
        tally.speed_read = true;
        tally.speed.take(speed, off);
        if (!length_test)
            tally.found.take(speed, off);
        if (off)
        {
            refuse(STATE_SPEED, expected.speed, speed, !length_test);
            return;
        }
    }

    // The wipe's rate, as a share of the speed; a wipe that refuses names the speed its rate stands for
    if (retraction.wipe_path > 0.)
    {
        if (retraction.wipe_path < CAL_STATE_WIPE_READ_MM || retraction.wipe_feed_missing ||
            retraction.wipe_time <= 0. || expected.speed <= 0.)
            DBG_COUNT("CAL_STATE_WIPE_RATE_UNREAD");
        else
        {
            const double rate = retraction.wiped / retraction.wipe_time;
            const double share = rate / expected.speed;
            const double stands_for = rate / CAL_STATE_WIPE_SHARE;
            const bool in_share = share >= CAL_STATE_WIPE_SHARE_LEAST && share <= CAL_STATE_WIPE_SHARE_MOST;
            const bool spread = !in_share && share < CAL_STATE_WIPE_SHARE_LEAST &&
                                spread_wipe(configured.extended, retraction.wiped,
                                            expected.length - retraction.before_wipe);
            if (!in_share && !spread)
            {
                tally.speed.take(stands_for, true);
                if (!length_test)
                    tally.found.take(stands_for, true);
                refuse(STATE_SPEED, expected.speed, stands_for, !length_test);
                return;
            }
            if (spread)
                DBG_COUNT("CAL_STATE_WIPE_SPREAD");
            else if (retraction.speeds.empty())
            {
                tally.speed.take(stands_for, false);
                if (!length_test)
                    tally.found.take(stands_for, false);
            }
            ++tally.wipes;
            tally.speed_read = true;
        }
    }

    // The move back: in place, at Deretraction speed or at the retraction's speed where that is 0, giving the length
    // and Deretraction extra length
    if (!has_back || back_path > 0.)
    {
        // Guard: the writer moves back in place before every extruding move after a retraction
        DBG_COUNT("CAL_STATE_BACK_MISSING");
        if (!tally.cause.has_value())
            tally.cause = CalibrationCause{CalibrationCode::realised_unreadable, {band, state, "back"}};
        return;
    }
    const double wanted_back = configured.back_speed > 0. ? configured.back_speed : expected.speed;
    const bool back_off = std::abs(back_speed - wanted_back) > CAL_STATE_TOLERANCE;
    tally.back.take(back_speed, back_off);
    if (back_off)
    {
        refuse(STATE_BACK_SPEED, wanted_back, back_speed, false);
        return;
    }
    const double extra = back_e - retraction.length;
    const bool extra_off = std::abs(extra - configured.extra) > CAL_STATE_TOLERANCE;
    tally.extra.take(extra, extra_off);
    if (extra_off)
        refuse(STATE_BACK_EXTRA, configured.extra, extra, false);
}

void write_state_line(const StateTally &tally, size_t band, const std::string &state, bool mark, double expected)
{
    if (!debug_enabled(DBG_PERIMETERS))
        return;
    dbg_log(DBG_PERIMETERS, 0., "CALREAL",
            "band=%d state=%s%s expected=%s found=%s count=%zu speed=%s back=%s extra=%s wipes=%zu", int(band + 1),
            state.c_str(), mark ? " part=mark" : "", calibration_number_token(expected).c_str(),
            tally.found.text().c_str(), tally.count, tally.speed.text().c_str(), tally.back.text().c_str(),
            tally.extra.text().c_str(), tally.wipes);
}

// The check of a test that sets a retraction by band. Every retraction that begins after its layer's first extruding
// move is read whole, whichever state the test sweeps: its length, the speed of its moves in place, its wipe's rate and
// its move back, each against the band's value on the band's layers above its ridge and against the configuration's
// on the ridge's layers. The first layer and a base's layers under the first band are in no band and are not read, and
// the walk ends at the state's own ;CAL end line, which must come after the last layer change line.
std::optional<CalibrationCause> check_state_sweep(const Print &print, const Calibration &calibration,
                                                  std::string_view gcode)
{
    const CalibrationResolved &resolved = calibration.resolved();
    const std::string &state = resolved.swept;
    const CalibrationStateRow *row = nullptr;
    for (const CalibrationStateRow &each : calibration_states())
        if (state == each.name)
            row = &each;
    if (row == nullptr)
    {
        // Guard: the resolver refuses a state the table has no row of
        DBG_COUNT("CAL_STATE_GUARD");
        return std::nullopt;
    }
    const bool length_test = row->read == CalibrationStateRead::RetractedLength;
    const size_t band_count = resolved.bands.size();
    const PrintConfig &config = print.config();
    const size_t tool = size_t(std::max(resolved.extruder, 0));

    StateConfigured configured;
    configured.length = config.retract_length.get_at(tool);
    configured.speed = writer_speed(config.retract_speed.get_at(tool));
    configured.back_speed = writer_speed(config.deretract_speed.get_at(tool));
    configured.extra = config.retract_restart_extra.get_at(tool);
    configured.extended = config.wipe.get_at(tool) && config.wipe_extend.get_at(tool) &&
                          config.wipe_length.get_at(tool) > 0.;
    configured.area = filament_area(config, tool);
    configured.machinekit = config.gcode_flavor.value == gcfMachinekit;

    // The layers of the test's object, each in its band and its ridge, as the speed check lists them
    std::vector<PrintLayer> layers;
    std::vector<int> band_layer_counts(band_count, 0);
    int first_layer_in = -1;
    std::vector<StateTally> plain(band_count), ridges(band_count);
    const double z_offset = config.z_offset.value + config.bed_type_z_offset.value;
    bool layers_listed = true;
    for (const PrintObject *object : print.objects())
    {
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration.owns(model_object->id()))
            continue;
        const std::optional<std::vector<coordf_t>> listed = object_layers_of(*object);
        if (!listed.has_value())
        {
            layers_listed = false;
            continue;
        }
        const std::vector<coordf_t> &object_layers = *listed;
        const coordf_t z_min = object->slicing_parameters().object_print_z_min;
        for (size_t i = 0; i + 1 < object_layers.size(); i += 2)
        {
            const coordf_t slice_z = 0.5 * (object_layers[i] + object_layers[i + 1]);
            PrintLayer layer;
            layer.print_z = snap_print_z_whole_mm(object_layers[i + 1] + z_min) + z_offset;
            layer.band = calibration_band_of(resolved, slice_z);
            layer.first = i == 0;
            // Bounds guard: the band function returns an index into resolved.bands or -1
            if (layer.band >= int(band_count))
                layer.band = -1;
            if (layer.band >= 0)
            {
                layer.mark = calibration_mark_of(resolved, slice_z) == layer.band;
                ++band_layer_counts[size_t(layer.band)];
                if (layer.first)
                    first_layer_in = layer.band;
                else
                    (layer.mark ? ridges : plain)[size_t(layer.band)].has_layer = true;
            }
            layers.push_back(layer);
        }
    }
    std::stable_sort(layers.begin(), layers.end(),
                     [](const PrintLayer &a, const PrintLayer &b) { return a.print_z < b.print_z; });
    if (layers_listed)
        check_band_layers(resolved, band_layer_counts, first_layer_in, state);

    // What a retraction is expected at on its band's layers above the ridge, or on the ridge's layers
    const auto expected_of = [&](int band, bool mark)
    {
        StateExpected expected{configured.length, configured.speed};
        if (!mark && band >= 0 && size_t(band) < band_count)
        {
            if (length_test)
                expected.length = resolved.bands[size_t(band)].value;
            else
                expected.speed = resolved.bands[size_t(band)].value;
        }
        return expected;
    };
    const auto tally_of = [&](int band, bool mark) -> StateTally &
    {
        return (mark ? ridges : plain)[size_t(band)];
    };

    // Walk the G-code from the first layer change line to the ;CAL end line. Positions and E are followed from the
    // file's first line, so that absolute E and G92 read as the printer reads them.
    const std::string extrusion_axis = get_extrusion_axis(config);
    const char e_word = extrusion_axis.empty() ? char(0) : upper(extrusion_axis.front());
    const int firmware_retract = configured.machinekit ? 22 : 10;
    const int firmware_unretract = configured.machinekit ? 23 : 11;
    bool xy_relative = false;
    bool e_relative = config.use_relative_e_distances.value;
    double x = 0., y = 0., e = 0., feed = 0.;
    const PrintLayer *layer = nullptr;
    bool awaiting_z = false;
    bool walking = false;   // from the first layer change line
    bool ended = false;     // the state's ;CAL end line was read
    bool end_alone = false; // no layer change line and no other end line of the state comes after it
    bool started = false;   // the layer has had its first extruding move
    std::optional<StateRetraction> open;
    std::optional<double> change_z;
    bool change_line_counted = false;
    size_t unplaced_lines = 0;
    double unplaced_length = 0.;
    std::string first_unplaced_z;

    for (size_t start = 0; start < gcode.size() && !ended;)
    {
        size_t end = gcode.find('\n', start);
        if (end == std::string_view::npos)
            end = gcode.size();
        std::string_view line = gcode.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty())
            continue;

        if (line.front() == ';')
        {
            if (line.substr(0, 13) == ";LAYER_CHANGE")
            {
                walking = true;
                layer = nullptr;
                awaiting_z = true;
                started = false;
                change_line_counted = false;
                change_z.reset();
            }
            else if (awaiting_z && line.substr(0, 3) == ";Z:")
            {
                double z = 0.;
                std::string_view text = line.substr(3);
                while (!text.empty() && is_space(text.back()))
                    text.remove_suffix(1);
                const bool read = parse_number(text, z);
                layer = read ? layer_at(layers, z) : nullptr;
                if (read)
                    change_z = z;
                awaiting_z = false;
            }
            else if (walking && is_end_line(line, "state", state))
            {
                ended = true;
                end_alone = end_stands_alone(gcode.substr(std::min(start, gcode.size())), "state", state);
            }
            continue;
        }

        std::string_view code = line.substr(0, std::min(line.find(';'), line.find('*')));
        GCodeWords words;
        if (!read_words(code, words))
            continue;

        // The firmware's own retraction or move back, the command word alone on its line: the test's print writes
        // none, because it is sliced with Use firmware retraction off
        if (walking && words.letter == 'G' &&
            (words.number == firmware_retract || words.number == firmware_unretract) &&
            std::none_of(std::begin(words.seen), std::end(words.seen), [](bool seen) { return seen; }))
        {
            if (read_after_first_move(layer, started))
            {
                // Guard: held at 0
                DBG_COUNT("CAL_STATE_FIRMWARE_LINE");
                StateTally &tally = tally_of(layer->band, layer->mark);
                if (!tally.cause.has_value())
                    tally.cause = CalibrationCause{CalibrationCode::realised_unreadable,
                                                   {calibration_number_token(double(layer->band + 1)), state,
                                                    "firmware"}};
            }
            continue;
        }

        if (words.letter == 'M')
        {
            if (words.number == 82)
                e_relative = false;
            else if (words.number == 83)
                e_relative = true;
            continue;
        }
        switch (words.number)
        {
        case 90:
            xy_relative = false;
            continue;
        case 91:
            xy_relative = true;
            continue;
        case 92:
        {
            const bool none = !words.has_word('X') && !words.has_word('Y') && !(e_word && words.has_word(e_word));
            if (none || words.has_word('X'))
                x = words.has_word('X') ? words.word('X') : 0.;
            if (none || words.has_word('Y'))
                y = words.has_word('Y') ? words.word('Y') : 0.;
            if (none || (e_word && words.has_word(e_word)))
                e = e_word && words.has_word(e_word) ? words.word(e_word) : 0.;
            continue;
        }
        case 28:
        {
            const bool all = !words.seen_word('X') && !words.seen_word('Y') && !words.seen_word('Z');
            if (all || words.seen_word('X'))
                x = 0.;
            if (all || words.seen_word('Y'))
                y = 0.;
            continue;
        }
        case 0:
        case 1:
        case 2:
        case 3:
            break;
        default:
            continue;
        }

        if (words.has_word('F'))
            feed = words.word('F');
        const double x1 = xy_relative ? x + (words.has_word('X') ? words.word('X') : 0.)
                                      : (words.has_word('X') ? words.word('X') : x);
        const double y1 = xy_relative ? y + (words.has_word('Y') ? words.word('Y') : 0.)
                                      : (words.has_word('Y') ? words.word('Y') : y);
        double e_delta = 0.;
        if (e_word && words.has_word(e_word))
        {
            const double value = words.word(e_word);
            const bool relative = xy_relative || e_relative;
            e_delta = relative ? value : value - e;
            e = relative ? e + value : value;
        }
        const double length = words.number >= 2 ? arc_length(x, y, x1, y1, words, words.number == 2)
                                                : std::hypot(x1 - x, y1 - y);
        x = x1;
        y = y1;
        if (!walking)
            continue;

        if (e_delta < 0.)
        {
            if (!open.has_value())
            {
                open = StateRetraction{};
                open->band = layer != nullptr ? layer->band : -1;
                open->mark = layer != nullptr && layer->mark;
                open->read = read_after_first_move(layer, started);
                // The layer change's retraction and the user's layer G-code, which the check cannot tell apart
                if (!open->read && layer != nullptr && !layer->first && layer->band >= 0)
                    DBG_COUNT("CAL_STATE_BEFORE_FIRST_MOVE");
            }
            const double taken = -e_delta / configured.area;
            open->length += taken;
            if (length > 0.)
            {
                open->wiped += taken;
                open->wipe_path += length;
                if (feed > 0.)
                    open->wipe_time += length / (feed / 60.);
                else
                    open->wipe_feed_missing = true;
            }
            else
            {
                open->speeds.push_back(feed / 60.);
                if (open->wipe_path <= 0.)
                    open->before_wipe += taken;
            }
            continue;
        }
        if (e_delta <= 0.)
            continue;

        // A move with E above 0 ends the retraction: it is its move back
        if (open.has_value())
        {
            if (open->read)
                judge_retraction(tally_of(open->band, open->mark), *open, expected_of(open->band, open->mark),
                                 configured, length_test, state, true, e_delta / configured.area, length, feed / 60.);
            open.reset();
        }
        if (words.number == 0 || length <= 0.)
            continue;
        started = true;
        // An extruding move after a layer change line that matches no layer of the print
        if (layer == nullptr)
        {
            if (!change_line_counted)
            {
                change_line_counted = true;
                if (++unplaced_lines == 1)
                    first_unplaced_z = change_z.has_value() ? calibration_number_token(*change_z) : "none";
            }
            unplaced_length += length;
        }
    }
    // A retraction still open at the ;CAL end line has no move back
    if (ended && open.has_value() && open->read)
        judge_retraction(tally_of(open->band, open->mark), *open, expected_of(open->band, open->mark), configured,
                         length_test, state, false, 0., 0., 0.);
    if (unplaced_lines > 0)
        note_unplaced(unplaced_lines, unplaced_length, first_unplaced_z, z_offset);

    // A missing ;CAL end line comes first, since the walk then reads the print's last retraction and its end G-code as
    // the last band's. An end line that a layer change line or another end line of the state comes after is refused the
    // same way, since the walk may have stopped before the last band. Then each band in order, its ridge before its
    // layers above the ridge.
    std::optional<CalibrationCause> failure;
    if (!ended)
    {
        DBG_COUNT("CAL_STATE_END_MISSING");
        failure = CalibrationCause{CalibrationCode::realised_unreadable, {"1", state, "end"}};
    }
    else if (!end_alone)
    {
        // An end line of the state typed in a custom G-code
        DBG_COUNT("CAL_STATE_END_NOT_ALONE");
        failure = CalibrationCause{CalibrationCode::realised_unreadable, {"1", state, "end"}};
    }
    if (!layers_listed && !failure.has_value())
        failure = CalibrationCause{CalibrationCode::realised_unreadable, {"0", state, "unread"}};
    for (size_t b = 0; b < band_count; ++b)
    {
        const std::string band = calibration_number_token(double(b + 1));
        for (const bool mark : {true, false})
        {
            StateTally &tally = mark ? ridges[b] : plain[b];
            const StateExpected expected = expected_of(int(b), mark);
            if (tally.swept_off)
                DBG_COUNT("CAL_STATE_BAND_OFF");
            if (tally.held_off)
                DBG_COUNT("CAL_STATE_HELD_OFF");
            // A band that should retract and has no retraction read tests nothing, and a speed test's band whose
            // retractions have neither a move in place nor a wipe read does not test its speed. A ridge is not held to
            // either.
            if (!mark && tally.has_layer && !tally.cause.has_value())
            {
                if (tally.count == 0 && expected.length > 0.)
                {
                    DBG_COUNT("CAL_STATE_UNREAD");
                    tally.cause = CalibrationCause{CalibrationCode::realised_unreadable, {band, state, "unread"}};
                }
                else if (!length_test && tally.count > 0 && !tally.speed_read)
                {
                    DBG_COUNT("CAL_STATE_SPEED_UNREAD");
                    tally.cause = CalibrationCause{CalibrationCode::realised_unreadable, {band, state, "unread"}};
                }
            }
            if (tally.has_layer)
                write_state_line(tally, b, state, mark, length_test ? expected.length : expected.speed);
            if (tally.cause.has_value() && !failure.has_value())
                failure = tally.cause;
        }
    }
    // If extruding moves followed a layer change line that matches no layer of the print, and nothing else refused the
    // test, the test counts as not read
    if (unplaced_lines > 0 && !failure.has_value())
        failure = CalibrationCause{CalibrationCode::realised_unreadable, {"0", state, "unread"}};
    // The outline of each sliced layer against the ridges; a ridge that misses carries its band, the state and mark
    if (!resolved.marks.empty())
    {
        std::optional<CalibrationCause> outline = check_marks_printed(print, calibration, false);
        if (!failure.has_value())
            failure = std::move(outline);
    }
    return failure;
}

} // namespace

std::optional<CalibrationCause> check_calibration_realised(const Print &print, std::string_view gcode,
                                                           std::optional<CalibrationCause> *warning)
{
    if (warning != nullptr)
        *warning = std::nullopt;
    const CalibrationPtr &calibration = print.model().calibration();
    if (calibration == nullptr)
        return std::nullopt;
    const CalibrationResolved &resolved = calibration->resolved();
    // A sweep by cell refuses the cases a command sweep only warns about, so it never sets a warning
    if (resolved.sweep == CalibrationSweep::Cells)
        return resolved.bands.empty() ? std::nullopt : check_cell_sweep(print, *calibration, gcode);
    if (is_command_sweep(*calibration))
        return resolved.bands.empty() ? std::nullopt : check_command_sweep(print, *calibration, gcode, warning);
    // A flow test sets no warning: a band it cannot read is refused
    if (resolved.flow_test)
        return resolved.bands.empty() ? std::nullopt : check_flow_sweep(print, *calibration, gcode);
    // Nor does a test that sets a retraction by band
    if (resolved.sweep == CalibrationSweep::State)
        return resolved.bands.empty() ? std::nullopt : check_state_sweep(print, *calibration, gcode);
    if (!is_checked_sweep(resolved) || resolved.bands.empty())
        return std::nullopt;

    // The print's own layers, listed as Print::validate lists them, each in its band by the band function. On a test
    // with marks each band's mark is a tally of its own, read at the object's own speed, since a band's height range
    // begins above its mark, and the band above its mark is read as any band is.
    const bool with_marks = !resolved.marks.empty();
    std::vector<BandTally> bands(resolved.bands.size());
    std::vector<BandTally> marks(with_marks ? bands.size() : 0);
    // The object layers in each band, and the band of the object's first layer where it is in one; for the guard of a
    // test whose bands are a number of layers
    std::vector<int> band_layer_counts(bands.size(), 0);
    int first_layer_in = -1;
    std::vector<PrintLayer> layers;
    // Every Z in the G-code includes the printer's Z offset and the installed build plate's Z offset, because the
    // generator adds the two to each layer's print height
    const double z_offset = print.config().z_offset.value + print.config().bed_type_z_offset.value;
    // An object whose layers cannot be listed would leave its moves in no band, so the test is refused instead
    bool layers_listed = true;
    for (const PrintObject *object : print.objects())
    {
        // Only the test's own objects have bands
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration->owns(model_object->id()))
        {
            // Guard: the check before slicing refuses a printable object the test does not own
            DBG_COUNT("CAL_REALISED_FOREIGN_OBJECT");
            continue;
        }
        const std::optional<std::vector<coordf_t>> listed = object_layers_of(*object);
        if (!listed.has_value())
        {
            layers_listed = false;
            continue;
        }
        const std::vector<coordf_t> &object_layers = *listed;
        const coordf_t z_min = object->slicing_parameters().object_print_z_min;
        for (size_t i = 0; i + 1 < object_layers.size(); i += 2)
        {
            const coordf_t slice_z = 0.5 * (object_layers[i] + object_layers[i + 1]);
            PrintLayer layer;
            layer.print_z = snap_print_z_whole_mm(object_layers[i + 1] + z_min) + z_offset;
            layer.band = calibration_band_of(resolved, slice_z);
            layer.first = i == 0;
            // Bounds guard: the band function returns an index into resolved.bands or -1
            if (layer.band >= int(bands.size()))
                layer.band = -1;
            if (with_marks && layer.band >= 0)
                layer.mark = calibration_mark_of(resolved, slice_z) == layer.band;
            if (layer.band >= 0)
            {
                ++band_layer_counts[size_t(layer.band)];
                if (layer.first)
                    first_layer_in = layer.band;
            }
            layers.push_back(layer);
            if (layer.band >= 0 && !layer.first)
            {
                BandTally &tally = layer.mark ? marks[size_t(layer.band)] : bands[size_t(layer.band)];
                if (!tally.has_layer_above_first)
                {
                    tally.has_layer_above_first = true;
                    tally.config = region_config_at(*object, slice_z);
                    // Guard: a band's layer of an applied print always falls in one of the print's regions
                    if (tally.config == nullptr)
                        count_no_region();
                }
            }
        }
    }
    std::stable_sort(layers.begin(), layers.end(),
                     [](const PrintLayer &a, const PrintLayer &b) { return a.print_z < b.print_z; });
    if (layers_listed)
        check_band_layers(resolved, band_layer_counts, first_layer_in, resolved.swept);

    // Walk the G-code. Each move is placed on a layer by the last layer change line and its ;Z:, and given the role of
    // the last role line; a move after a layer change line that matches no layer of the print is in no band, and is
    // counted when it is an extruding wall move.
    const std::string extrusion_axis = get_extrusion_axis(print.config());
    const char e_word = extrusion_axis.empty() ? char(0) : upper(extrusion_axis.front());
    bool xy_relative = false;
    bool e_relative = print.config().use_relative_e_distances.value;
    double x = 0., y = 0., e = 0., feed = 0.;
    const PrintLayer *layer = nullptr;
    bool awaiting_z = false;
    int role = -1;
    // Extruding wall moves after a layer change line whose height matches no layer of the print
    bool change_line_read = false;
    bool change_line_counted = false;
    std::optional<double> change_z;
    size_t unplaced_lines = 0;
    double unplaced_length = 0.;
    std::string first_unplaced_z;

    for (size_t start = 0; start < gcode.size();)
    {
        size_t end = gcode.find('\n', start);
        if (end == std::string_view::npos)
            end = gcode.size();
        std::string_view line = gcode.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty())
            continue;

        if (line.front() == ';')
        {
            if (line.substr(0, 13) == ";LAYER_CHANGE")
            {
                layer = nullptr;
                awaiting_z = true;
                change_line_read = true;
                change_line_counted = false;
                change_z.reset();
            }
            else if (awaiting_z && line.substr(0, 3) == ";Z:")
            {
                double z = 0.;
                std::string_view text = line.substr(3);
                while (!text.empty() && is_space(text.back()))
                    text.remove_suffix(1);
                const bool read = parse_number(text, z);
                layer = read ? layer_at(layers, z) : nullptr;
                if (read)
                    change_z = z;
                awaiting_z = false;
            }
            else if (line.substr(0, 6) == ";TYPE:")
            {
                std::string_view type = line.substr(6);
                while (!type.empty() && is_space(type.back()))
                    type.remove_suffix(1);
                role = -1;
                for (size_t r = 0; r < WALL_ROLE_COUNT; ++r)
                    if (type == WALL_ROLES[r].type_line)
                        role = int(r);
            }
            continue;
        }

        std::string_view code = line.substr(0, std::min(line.find(';'), line.find('*')));
        GCodeWords words;
        if (!read_words(code, words))
            continue;

        if (words.letter == 'M')
        {
            if (words.number == 82)
                e_relative = false;
            else if (words.number == 83)
                e_relative = true;
            continue;
        }
        switch (words.number)
        {
        case 90:
            xy_relative = false;
            continue;
        case 91:
            xy_relative = true;
            continue;
        case 92:
        {
            const bool none = !words.has_word('X') && !words.has_word('Y') && !(e_word && words.has_word(e_word));
            if (none || words.has_word('X'))
                x = words.has_word('X') ? words.word('X') : 0.;
            if (none || words.has_word('Y'))
                y = words.has_word('Y') ? words.word('Y') : 0.;
            if (none || (e_word && words.has_word(e_word)))
                e = e_word && words.has_word(e_word) ? words.word(e_word) : 0.;
            continue;
        }
        case 28:
        {
            const bool all = !words.seen_word('X') && !words.seen_word('Y') && !words.seen_word('Z');
            if (all || words.seen_word('X'))
                x = 0.;
            if (all || words.seen_word('Y'))
                y = 0.;
            continue;
        }
        case 0:
        case 1:
        case 2:
        case 3:
            break;
        default:
            continue;
        }

        if (words.has_word('F'))
            feed = words.word('F');
        const double x1 = xy_relative ? x + (words.has_word('X') ? words.word('X') : 0.)
                                      : (words.has_word('X') ? words.word('X') : x);
        const double y1 = xy_relative ? y + (words.has_word('Y') ? words.word('Y') : 0.)
                                      : (words.has_word('Y') ? words.word('Y') : y);
        double e_delta = 0.;
        if (e_word && words.has_word(e_word))
        {
            const double value = words.word(e_word);
            const bool relative = xy_relative || e_relative;
            e_delta = relative ? value : value - e;
            e = relative ? e + value : value;
        }
        const double length = words.number >= 2 ? arc_length(x, y, x1, y1, words, words.number == 2)
                                                : std::hypot(x1 - x, y1 - y);
        x = x1;
        y = y1;

        // An extruding move of a wall role
        if (words.number == 0 || e_delta <= 0. || length <= 0. || role < 0)
            continue;
        if (layer == nullptr)
        {
            // Before the first layer change line the move comes from the start G-code; after a layer change line that
            // matches no layer of the print, it is a wall move that no band's tally counts
            if (change_line_read)
            {
                if (!change_line_counted)
                {
                    change_line_counted = true;
                    if (++unplaced_lines == 1)
                        first_unplaced_z = change_z.has_value() ? calibration_number_token(*change_z) : "none";
                }
                unplaced_length += length;
            }
            continue;
        }
        // On a layer of a band above its object's first layer, in its mark or above it
        if (layer->first || layer->band < 0)
            continue;
        RoleTally &tally = (layer->mark ? marks : bands)[size_t(layer->band)].roles[size_t(role)];
        tally.length_by_feed[feed] += length;
        tally.length += length;
    }

    if (unplaced_lines > 0)
        note_unplaced(unplaced_lines, unplaced_length, first_unplaced_z, z_offset);

    // Compare every band, each after its mark where it has one, before the first failure is returned, so that the debug
    // output has a line for every role compared
    std::optional<CalibrationCause> failure;
    if (!layers_listed)
        failure = unreadable(0);
    // What comparing a band or a mark found: whether a role was compared, and whether one printed under the share
    struct Compared
    {
        bool any = false;
        bool under = false;
    };
    // Compares the moves of band b, or of its mark, with the speed its region sets for each wall role. A band under the
    // share is a mismatch. A mark prints at the object's own speed, which is no value of the test, so its refusal is
    // left to the caller and its lines carry the reason.
    const auto compare = [&](const BandTally &band, size_t b, bool mark) -> Compared
    {
        Compared result;
        for (size_t r = 0; band.config != nullptr && r < WALL_ROLE_COUNT; ++r)
        {
            // A role the sweep does not drive, and a role with no move in the band, is not compared
            const RoleTally &tally = band.roles[r];
            if (!role_follows_sweep(*band.config, WALL_ROLES[r].speed_key, resolved.swept) || tally.length <= 0.)
                continue;
            result.any = true;

            const double expected = band.config->get_abs_value(WALL_ROLES[r].speed_key);
            const double expected_feed = expected * 60.;
            double at_expected = 0.;
            double expected_peak_feed = expected_feed, expected_peak_length = 0.;
            double other_feed = 0., other_length = 0.;
            for (const auto &[feed_rate, length] : tally.length_by_feed)
                if (std::abs(feed_rate - expected_feed) <= CAL_REALISED_FEED_TOLERANCE_MM_MIN)
                {
                    at_expected += length;
                    if (length > expected_peak_length)
                    {
                        expected_peak_feed = feed_rate;
                        expected_peak_length = length;
                    }
                }
                else if (length > other_length)
                {
                    other_feed = feed_rate;
                    other_length = length;
                }
            const double share = at_expected / tally.length;
            const double dominant_feed = at_expected >= other_length ? expected_peak_feed : other_feed;
            const bool under = share < CAL_REALISED_MIN_SHARE;

            if (debug_enabled(DBG_PERIMETERS))
            {
                if (mark)
                    dbg_log(DBG_PERIMETERS, 0., "CALREAL",
                            "band=%d role=%s part=mark expected=%s dominant=%s share=%.4f length=%s why=%s", int(b + 1),
                            WALL_ROLES[r].token, calibration_number_token(expected).c_str(),
                            calibration_number_token(dominant_feed / 60.).c_str(), share,
                            calibration_number_token(tally.length).c_str(), under ? "mark_value" : "ok");
                else
                    dbg_log(DBG_PERIMETERS, 0., "CALREAL",
                            "band=%d role=%s expected=%s dominant=%s share=%.4f length=%s", int(b + 1),
                            WALL_ROLES[r].token, calibration_number_token(expected).c_str(),
                            calibration_number_token(dominant_feed / 60.).c_str(), share,
                            calibration_number_token(tally.length).c_str());
            }
            if (!under)
                continue;
            result.under = true;
            // Under the share, found is the feed rate that covers the most length among the others, so that it
            // never repeats the expected one when that is the dominant feed rate
            if (!mark && !failure.has_value())
                failure = CalibrationCause{CalibrationCode::realised_mismatch,
                                           {calibration_number_token(double(b + 1)), WALL_ROLES[r].token,
                                            calibration_number_token(expected),
                                            calibration_number_token(other_feed / 60.)}};
        }
        return result;
    };
    for (size_t b = 0; b < bands.size(); ++b)
    {
        const bool has_mark = b < marks.size() && marks[b].has_layer_above_first;
        if (has_mark)
        {
            const Compared mark = compare(marks[b], b, true);
            // A mark's layer under the share is refused with the band alone, the form of the speed check's causes
            if (mark.under)
            {
                DBG_COUNT("CAL_MARK_LAYER_REFUSED");
                if (!failure.has_value())
                    failure = unreadable(b);
            }
            // Guard: a mark's layers print the walls the swept key drives. Its outline is still read by
            // check_marks_printed.
            else if (!mark.any)
            {
                DBG_COUNT("CAL_MARK_NOT_COMPARED");
                if (debug_enabled(DBG_PERIMETERS))
                    dbg_log(DBG_PERIMETERS, 0., "CALREAL", "band=%d part=mark why=mark_not_compared", int(b + 1));
            }
        }
        const BandTally &band = bands[b];
        if (!band.has_layer_above_first)
        {
            // A band whose every layer above its object's first is in its mark has no layer at the band's speed. A
            // band with no layer above its object's first at all has nothing to read.
            if (has_mark)
            {
                if (debug_enabled(DBG_PERIMETERS))
                    dbg_log(DBG_PERIMETERS, 0., "CALREAL", "band=%d why=no_plain_layer", int(b + 1));
                if (!failure.has_value())
                    failure = unreadable(b);
            }
            continue;
        }
        // A band with a layer above its object's first in which nothing was compared has not passed
        if (!compare(band, b, false).any && !failure.has_value())
            failure = unreadable(b);
    }
    // If extruding wall moves followed a layer change line that matches no layer of the print, and nothing else
    // refused the test, the test counts as not read
    if (unplaced_lines > 0 && !failure.has_value())
        failure = unreadable(0);
    // The outline of each sliced layer against the marks, after the G-code so that both write their lines
    if (with_marks)
    {
        std::optional<CalibrationCause> outline = check_marks_printed(print, *calibration, true);
        if (!failure.has_value())
            failure = std::move(outline);
    }
    return failure;
}

} // namespace Luminary
