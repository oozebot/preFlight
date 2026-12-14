///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "CalibrationCause.hpp"
#include "CalibrationRecipe.hpp"
#include "luminary/core/ObjectID.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/toolpath/drawn/DrawnPatterns.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

class Model;
class Print;
class DynamicPrintConfig;
class ConfigBase;

struct CalibrationParamValue
{
    std::string id;      // a parameter's id, "flow_limit" or "flow_floor"
    double value = 0.;   // not used while text is not empty
    std::string text;    // a committed text that is not a number; empty otherwise
    std::string option;  // a choice parameter's token; not used yet
    bool edited = false; // false while the value is the default and follows the presets
    bool operator==(const CalibrationParamValue &) const = default;
};

struct CalibrationCommitted
{
    std::vector<CalibrationParamValue> params; // the edited ones; an id that is absent is unedited
    std::string variant;                       // empty for the first variant
    int extruder = 0;                          // the test's tool, counted from 0
    std::string build;                         // empty for the default firmware build of the profile
    bool operator==(const CalibrationCommitted &) const = default;
};

struct CalibrationBand
{
    double lower_mm = 0.;     // nominal, in the object's coordinates, included
    double upper_mm = 0.;     // excluded; +infinity for the last band
    double value = 0.;        // the swept value; a flow test's flow, mm3/s
    std::string shown;        // what the print, the window and the run row show for it
    double width = 0.;        // mm: a flow test's wall width in the band; 0 for every other test
    double layer_height = 0.; // mm: a flow test's layer height in the band; 0 for every other test
    double speed = 0.;        // mm/s: a flow test's wall speed in the band; 0 for every other test
    int layers = 0;           // the band's object layers where the bands are laid on layers; else 0
    bool operator==(const CalibrationBand &) const = default;
};

// One band's ridge: the layer tops it lies between
struct CalibrationMark
{
    double lower_mm = 0.;
    double upper_mm = 0.;
    bool operator==(const CalibrationMark &) const = default;
};

// Why a sized tower has the size it is built at
enum class CalibrationSizeWhy
{
    Recipe,  // the recipe's size, which already holds the walls' speed
    Reach,   // grown so that the walls hold their speed
    Bed,     // held under the size wanted by the bed
    Unknown, // the recipe's size, because the wall speed is not known
};

// Where the acceleration a sized test is sized with comes from, in the words of the [CALACCEL] line's from=
enum class CalibrationAccelerationFrom
{
    none,    // a test that is not sized
    recipe,  // the walls' acceleration the test's file sets
    profile, // the profile's own wall acceleration, under the printer's limit or with no limit
    limit,   // the printer's acceleration limit, wherever it is the value in use
    assumed, // CAL_ASSUMED_ACCELERATION: neither the file, the profile nor the printer sets one
};

struct CalibrationObjectOverride
{
    std::string key;
    std::string value; // as ConfigOption::serialize writes it
    bool operator==(const CalibrationObjectOverride &) const = default;
};

struct CalibrationPrintOverride
{
    std::string key;
    int index = -1;    // -1 for a scalar key; otherwise the test's tool
    double value = 0.; // a switch is 0 or 1
    bool operator==(const CalibrationPrintOverride &) const = default;
};

// One argument of an action sweep, resolved.
struct CalibrationActionArg
{
    std::string name;   // its name in the command table
    bool swept = false; // true when the argument is the band's value
    double value = 0.;  // not used when swept, nor for a choice
    std::string token;  // a choice's token; empty for a number
    bool operator==(const CalibrationActionArg &) const = default;
};

enum class CalibrationSweep
{
    SettingByHeight,
    SettingByCopy,
    Action,
    State,
    Cells,
    FlowByHeight
};

// How a test's objects are laid out on the bed. Two equal layouts put every object in the same place.
struct CalibrationLayout
{
    int columns = 1;    // how many objects stand side by side in one row; 1 for a test with one object
    double gap_mm = 0.; // the least space between two neighbouring objects; 0 for a test with one object
    // mm: from one object's center to the next along X and along Y; zero for one object
    Vec2d pitch = Vec2d::Zero();
    // the center of the first object's footprint, at the front left, as the resolver placed it
    Vec2d first = Vec2d::Zero();
    Vec2d bed_lowest = Vec2d::Zero();  // the front left corner of the bed's bounding box
    Vec2d bed_highest = Vec2d::Zero(); // its rear right corner; both are the origin for a bed with no usable outline
    bool operator==(const CalibrationLayout &) const = default;
};

// An engine value a test sets by band: a state
enum class CalibrationStateId
{
    RetractionLength,
    RetractionSpeed
};
// which number of a retraction the check after slicing compares with the band's value
enum class CalibrationStateRead
{
    RetractedLength,
    RetractionSpeed
};

struct CalibrationStateRow
{
    const char *name; // as a recipe writes it
    CalibrationStateId id;
    const char *unit;
    double min, max;                    // both included
    int decimals;                       // a band's value is rounded to this many decimals before anything reads it
    std::vector<const char *> replaces; // the settings the state takes the place of
    const char *result_key;             // the setting a result is entered in: the filament's override
    CalibrationStateRead read;
    const char *printed; // msgid: what a run printed in a band
};
const std::vector<CalibrationStateRow> &calibration_states();

// Default: the setting's own default, used only under firmware retraction where nothing else is known.
// Printer: the printer's setting, used only where it is what the user's prints use.
enum class CalibrationRetractionSource
{
    Firmware,
    Filament,
    Printer,
    Default
};
// Why a value is not the firmware's, or how it is
enum class CalibrationFirmwareMiss
{
    None,          // it is the firmware's, read from its letter
    NotAsked,      // Use firmware retraction is off
    NoField,       // this firmware has no field for its retraction settings
    LimitsIgnored, // it has one, greyed out because How to apply limits is Ignore
    FieldEmpty,
    NotTheCommand, // the field's first word is not M207
    OtherTool,     // the command's P is not the test's tool
    WordUnread,    // the command has a word that is not one letter and a number, so none of it is used
    LetterMissing, // the command has no S or no F
    LetterDefault, // the command has no T, R or Z: the value is what the firmware does without the letter
    OutOfRange     // the letter's number is not one the setting takes
};
struct CalibrationHeldValue
{
    double value = 0.;
    CalibrationRetractionSource source = CalibrationRetractionSource::Printer;
    CalibrationFirmwareMiss miss = CalibrationFirmwareMiss::NotAsked;
    // The filament's override, where the firmware's value was used and the override has another
    std::optional<double> filament_differs;
    bool operator==(const CalibrationHeldValue &) const = default;
};
// The retraction a test's print runs with wherever the test sets no value of its own
struct CalibrationRetraction
{
    bool firmware_retraction = false;     // Use firmware retraction, as the printer's profile has it
    CalibrationHeldValue length;          // mm
    CalibrationHeldValue speed;           // mm/s, a whole number
    CalibrationHeldValue deretract_speed; // mm/s, a whole number; 0 for the retraction speed
    CalibrationHeldValue restart_extra;   // mm
    CalibrationHeldValue lift;            // mm: the lift height the travel uses
    bool operator==(const CalibrationRetraction &) const = default;
};
CalibrationRetraction calibration_retraction(const DynamicPrintConfig &presets, int extruder);

// The acceleration the firmware holds a move of the extruder alone to, and the setting it was read from
struct CalibrationExtruderAcceleration
{
    double value = 0.; // mm/s²
    std::string key;
};
// None on Klipper, on a firmware with no Machine limits page, and where the limits are not in use
std::optional<CalibrationExtruderAcceleration> calibration_extruder_acceleration(const DynamicPrintConfig &presets);

struct CalibrationResolved
{
    int extruder = 0;                                      // the test's tool, counted from 0
    std::vector<CalibrationParamValue> params;             // every parameter, its value in force
    std::vector<CalibrationObjectOverride> overrides;      // the recipe's, then the engine's; for a test stopped over
                                                           // the objects it built, those the objects were built with
    std::vector<CalibrationPrintOverride> print_overrides; // the recipe's and the engine's
    CalibrationSweep sweep = CalibrationSweep::SettingByHeight;
    std::string swept;                             // the setting, the action or the state
    std::vector<CalibrationActionArg> action_args; // an action sweep's arguments, in the table's order
    bool speed_sweep = false;                      // a wall speed sweep, whose printed speed is checked
    bool flow_test = false;                        // a sweep of the walls' flow by height: vary.flow
    bool marks_at_band_value = false;   // a ridge's layer prints its band's value, inside its band's height range
    std::vector<CalibrationBand> bands; // or copies, or cells: one per value
    std::optional<double> base;         // the value outside the bands, when given
    // the object's first layer is outside the bands: it takes base where the sweep has a first layer value, on a
    // pressure advance sweep the test writes no command there, and on a sweep by copy each object's value starts on a
    // height range from the first layer's top. Never set on a copy of a key no height range can carry.
    bool bands_from_second_layer = false;
    // the object layers of each band where a band is a number of layers (a pressure advance sweep by height); 0 for
    // every other test, and for a flow test, whose bands each have their own count
    int band_layers = 0;
    // mm: band_layers times the layer height the slicer prints with; a band's own bounds are layer tops and may differ
    // from it by 0.005 mm for each top the slicer moved onto a whole millimeter; 0 for every other test, and for a flow
    // test
    double band_height = 0.;
    std::vector<CalibrationMark> marks; // one per band of a test with ridges, in the order of the bands; else empty
    double mark_out = 0.; // mm: how far a ridge stands out past the body on every side; 0 for a test with no ridges
    // a test with ridges whose file marks its body as leaning: the check leaves out the place its leaning faces pass
    bool body_leans = false;
    std::optional<DrawnInput> drawn;             // every number a drawn body's pattern is made from;
                                                 // empty for any other body
    std::optional<DrawnInput> drawn_built;       // the pattern the objects were last built from;
                                                 // set by update_calibration
    double fast_speed_asked = 0.;                // mm/s: the speed set for the fast part of a drawn line;
                                                 // 0 when the test has no drawn lines
    double fast_speed_held_by_flow = 0.;         // mm/s: that speed after the flow limit;
                                                 // 0 when the limit does not lower it
    double fast_speed_held_by_acceleration = 0.; // mm/s: the speed the printer can reach on that part, when that
                                                 // is below the speed after the flow limit; otherwise 0
    Vec3d body_size = Vec3d::Zero();             // one object, before placement, in mm; a sized tower's size built
    // how much larger in X and Y the body is built than its recipe has it; 1 for a box and for a body that is not
    // resized
    double body_scale = 1.;
    // mm, from the middle of the body's box at the size built: the body's seam spots, one for each loop they mark;
    // empty where the body declares none
    std::vector<Vec2d> seam_spots;
    // The retraction a test that sets one by band holds wherever it sets no value; none for every other test
    std::optional<CalibrationRetraction> retraction;
    // mm: the shorter of the two straight stretches of the body's outline that leave a seam spot's point, the least
    // over the spots, for a test that sets a retraction by band; none for every other test
    std::optional<double> wipe_stretch;
    // mm/s, on a test that sweeps the retraction speed: the speed a retraction of the held length reaches from rest to
    // rest at the extruder's acceleration, where the whole retraction is one move of the extruder alone and that
    // acceleration is known; 0 where it is not worked out and on every other test
    double retraction_speed_reach = 0.;
    // the first band, counted from 1, set faster than retraction_speed_reach; 0 where none is or it is not worked out
    int first_band_above_retraction_reach = 0;
    // On a test that sweeps the retraction speed with an extended wipe, in the test's configuration at its extruder:
    // the Wipe length (mm), what is left of the held length for the wipe to retract (mm), and the rate at which the
    // wipe takes it (mm/s); each 0 where the wipe is not extended and on every other test
    double wipe_length = 0.;
    double wipe_retraction_left = 0.;
    double wipe_retraction_rate = 0.;
    // the first band, counted from 1, whose speed is at or above wipe_retraction_rate over 0.95, so the wipe holds it
    // to that rate; 0 where none is and on every other test
    int first_band_held_by_wipe = 0;
    CalibrationSizeWhy size_why = CalibrationSizeWhy::Recipe; // why a sized tower is built at body_size
    Vec2d size_wanted = Vec2d::Zero(); // mm: the X and Y size a sized tower is wanted at, before the bed holds it
                                       // smaller; zero for a test that is not sized
    // mm: the X and Y size at which the walls of a sized tower hold their speed as designed; zero where it is not
    // worked out
    Vec2d size_needed = Vec2d::Zero();
    // degrees: how far each object is turned on the bed about the center of its own box, counterclockwise seen from
    // above
    double rotation = 0.;
    // mm: the box one object takes on the bed turned by rotation, with its ridges
    Vec2d footprint = Vec2d::Zero();
    // mm: where that box's center is from the object's origin; zero at 0 degrees
    Vec2d footprint_center = Vec2d::Zero();
    // a sized body that the bed keeps smaller would be built larger at 0 degrees
    bool larger_unturned = false;
    CalibrationLayout layout;              // where the resolver places the objects
    std::optional<CalibrationLayout> laid; // the layout the objects on the plate were placed by;
                                           // none until a build
    double layer_height = 0.;              // the objects': an override's, else the presets'
    double first_layer_height = 0.;        // as the presets set it
    double fastest_flow = 0.;              // mm3/s; 0 when not a speed sweep
    double slowest_flow = 0.;              // mm3/s; 0 when not a speed sweep
    double flow_limit = 0.;                // mm3/s, the Max flow field; 0 when not a speed sweep
    double flow_floor = 0.;                // mm3/s, the Min flow field; 0 when Min flow is not set
    bool filament_flow_unset = false;      // a speed sweep whose filament sets no flow limit
    // mm/s²: the acceleration the printer runs the test's walls at above the first layer where the recipe sets one:
    // the recipe's value, lowered to the limit of the printer's own firmware where one is set; 0 for every other test
    double wall_acceleration = 0.;
    // mm/s²: the recipe's value that wall_acceleration is lowered from, before any limit of the printer; equal to
    // wall_acceleration where no limit lowers it; 0 wherever wall_acceleration is 0
    double wall_acceleration_asked = 0.;
    // the key of the printer's limit that holds wall_acceleration under the recipe's value, as
    // calibration_machine_limits names it; empty where none does
    std::string wall_acceleration_limit;
    // the key of the printer's limit that holds the walls' speed under the feed the G-code gives them; empty where
    // none does
    std::string wall_speed_limit;
    // mm/s: the faster of the two feeds the G-code gives a sized tower's walls above the first layer; 0 for every other
    // test and where that feed is not known
    double wall_feed = 0.;
    // mm/s: the speed the printer runs those walls at: wall_feed, lowered to the maximum speed of the printer's own
    // firmware where one is set; 0 wherever wall_feed is 0
    double wall_speed = 0.;
    // where the acceleration a sized test is sized with comes from; none for a test that is not sized
    CalibrationAccelerationFrom acceleration_from = CalibrationAccelerationFrom::none;
    // mm/s²: the acceleration a sized test is sized with; 0 for a test that is not sized
    double sizing_acceleration = 0.;
    // the key calibration_machine_limits names for the printer's limit that holds sizing_acceleration, where
    // acceleration_from is limit; empty otherwise
    std::string acceleration_limit;
    // the key of the setting where the printer's print acceleration limit is entered on its firmware:
    // machine_max_acceleration_extruding, machine_klipper_max_accel or machine_rrf_m204; empty where the firmware has
    // no Machine limits, where How to apply limits is Ignore, and for a test that is not sized
    std::string acceleration_limit_field;
    // mm/s, on a sized test swept by wall speed: the fastest speed at which the walls built run at their speed over a
    // third of their length, by their length and sizing_acceleration alone; 0 for every other test
    double wall_speed_held = 0.;
    // the first band, counted from 1, whose value is above wall_speed_held by more than 1e-6 mm/s; 0 where none is,
    // on a sweep whose values do not rise and on every other test
    int first_band_above_held = 0;
    // mm/s, on a sized test swept by wall speed: the fastest speed the printer touches on the longest wall built, by
    // the walls' length and sizing_acceleration alone; 0 for every other test
    double wall_speed_reach = 0.;
    // the first band, counted from 1, whose value is above wall_speed_reach by more than 1e-6 mm/s; 0 where none is,
    // on a sweep whose values do not rise and on every other test
    int first_band_above_reach = 0;
    // the first band, counted from 1, whose value is above wall_speed by more than 1e-6 mm/s where wall_speed_limit
    // is not empty; 0 where none is, where no limit holds the walls' speed, on a sweep whose values do not rise and on
    // every other test
    int first_band_above_limit = 0;
    bool operator==(const CalibrationResolved &) const = default;
};

class Calibration
{
public:
    // file is the recipe of the test's file where recipe is a copy made from it for the printer's firmware. Where
    // recipe is the file's own recipe, file is that recipe or null
    Calibration(std::shared_ptr<const CalibrationRecipe> recipe, CalibrationCommitted committed,
                CalibrationResolved resolved, std::vector<CalibrationCause> causes, std::vector<ObjectID> object_ids,
                std::shared_ptr<const CalibrationRecipe> file = nullptr);

    const CalibrationRecipe &recipe() const;
    const std::shared_ptr<const CalibrationRecipe> &recipe_ptr() const;
    // The file's own recipe: the one recipe() was made from, or recipe() itself
    const CalibrationRecipe &file() const;
    const std::shared_ptr<const CalibrationRecipe> &file_ptr() const;
    const CalibrationCommitted &committed() const;
    const CalibrationResolved &resolved() const;
    const std::vector<CalibrationCause> &causes() const; // the resolver's and the builder's
    const std::vector<ObjectID> &object_ids() const;     // as the builder made them
    bool owns(ObjectID id) const;

    // What Print::apply compares: the resolved test, the committed values, the causes, the offering's id
    // (calibration_offering_id: the test's id and the number of its file's object) and the file's version. Not the
    // object ids: Print::apply compares those beside it.
    bool equal_for_print(const Calibration &other) const;

private:
    // What the constructor was given, kept unchanged.
    std::shared_ptr<const CalibrationRecipe> m_recipe;
    CalibrationCommitted m_committed;
    CalibrationResolved m_resolved;
    std::vector<CalibrationCause> m_causes;
    std::vector<ObjectID> m_object_ids;
    std::shared_ptr<const CalibrationRecipe> m_file; // null where the constructor was given no file
};

using CalibrationPtr = std::shared_ptr<const Calibration>;

// ---- the reader (CalibrationReader.cpp, CalibrationRecipe.cpp) ------------------------------

// A calibration file this release opens: the id of its test, the versions of the file that it opens, the file's name
// in the release's calibration folder, the number of the file's object in its test's submenu, and the submenu of
// several tests that lists the file, if any. The first version is the one this release ships.
struct CalibrationSupportedTest
{
    std::string id;
    std::vector<std::string> versions;
    std::string file; // with no folder; empty for a test whose file does not ship
    int object = 1;   // the number of this file's object among the files of its test, as the Calibration menu shows it
    // the English label of the submenu of several tests that lists this file's test, itself or as a submenu of its
    // objects; the same on every row of the test, and empty for none
    std::string family;
};
using CalibrationSupported = std::vector<CalibrationSupportedTest>;

// The files this release opens, one row per file (CalibrationSupported.cpp).
const CalibrationSupported &calibration_supported_tests();

struct CalibrationFile
{
    std::shared_ptr<const CalibrationRecipe> recipe; // with the translations and the meshes it carried
    size_t parts_dropped = 0;                        // CAL_PART_DROPPED rose by this much
};

// Exactly one of the two is set.
struct CalibrationFileResult
{
    std::optional<CalibrationFile> file;
    std::optional<CalibrationCause> refused;
};

// Reads a calibration file: the archive's directory and its caps before anything is inflated,
// the allowlist of parts, the recipe, the translations, and from the model part the meshes the
// recipe uses. supported is calibration_supported_tests() in the application and the console; a unit case passes
// its own.
CalibrationFileResult load_calibration_file(const std::string &path, const CalibrationSupported &supported);

// The recipe part's text against schema 1: every field known, every name from its compiled list,
// every expression parsed. No file access. Used by the reader and by unit cases.
struct CalibrationRecipeResult
{
    std::shared_ptr<const CalibrationRecipe> recipe;
    std::optional<CalibrationCause> refused;
};
CalibrationRecipeResult parse_calibration_recipe(std::string_view json, const CalibrationSupported &supported);

// The recipes in force of a recipe with by_flavor, one for each entry in the file's order: a copy of the recipe with the
// entry's sweep, the entry's requirements after the recipe's and only the parameters the copy reads, marked
// in_force_copy. None for a plain sweep. The file's reader makes them once the translations and the meshes are read,
// so that each copy has them.
std::vector<CalibrationRecipeInForce> calibration_in_force_copies(const CalibrationRecipe &recipe);

// The recipe in force of a test's file for these presets: the file's copy whose firmware list has the printer's
// G-code flavor and whose build is the build in force; for a plain sweep, the file's own recipe. The build in force is
// the first of these that an entry of the printer's flavor has: the committed one, junction deviation where Maximum
// junction deviation is above 0, junction deviation on Marlin 2 and classic jerk on legacy Marlin, and the build of
// the flavor's first entry that has one. A flavor no entry lists takes the first entry's copy. A committed build that
// no entry of the printer's flavor has is passed over and counted.
std::shared_ptr<const CalibrationRecipe> calibration_recipe_in_force(
    const std::shared_ptr<const CalibrationRecipe> &file, const DynamicPrintConfig &presets,
    const CalibrationCommitted &committed);

// The keys that choose an extruder: refused in overrides and as a swept setting.
const std::vector<std::string> &calibration_extruder_keys();

// mm: how far a body's seam's spot may lie outside the body's box, on either axis
inline constexpr double CAL_SEAM_PAST_BOX_MM = 1.;

// How many splits deep a piece of a triangle's seam paint may lie in a calibration file
inline constexpr int CAL_PAINT_DEPTH_MOST = 20;

// True for a key that moves the outer wall off the body's surface, where its seam line lies: a body whose seam line is
// a spot or its file's paint may not name it, as an override or as the swept setting
bool calibration_moves_wall_off_seam_line(std::string_view key);

// ---- the resolver and the bands (CalibrationResolver.cpp, CalibrationBands.cpp, CalibrationLayout.cpp) ---------

enum class CalibrationPreset
{
    Print,
    Filament,
    Printer
};

struct CalibrationPrintKey
{
    const char *key;
    CalibrationPreset preset;
    bool at_tool;          // a filament key: written at the test's tool
    double min, max;       // the values allowed; equal for a key with one value
    bool recipe_may_write; // false when only the engine writes the key
};
// The compiled list of keys a test sets for its own print, twenty-three rows.
const std::vector<CalibrationPrintKey> &calibration_print_keys();

struct CalibrationDrawnKey
{
    std::string key;
    bool unused = false;
};
// The keys the engine sets on the objects of a drawn body, in the order it writes them. A recipe may not override them.
// unused is true for a setting that acts on nothing a drawn test prints.
const std::vector<CalibrationDrawnKey> &calibration_drawn_keys();

enum class CalibrationObjectKeyClass
{
    Allowed,        // a recipe may write the key, inside the row's bounds
    Extruder,       // refused with extruder_key: the key chooses an extruder
    SecondExtruder, // refused: it prints with, or acts between, extruders that no recipe may refer to
    OutsideTheBody, // refused: a support or a raft key
    Engine          // refused: the engine writes it for every test
};

struct CalibrationObjectKey
{
    const char *key;
    CalibrationObjectKeyClass key_class;
    double min, max;                 // a number, a count or a percentage; a switch: 0 or 1
    double percent_min, percent_max; // a number-or-percentage key's percentage; min above max: none
};
// The compiled list of object keys: one row for every object-level key. A row of the class Allowed
// says what a recipe may use in overrides or sweep as a setting; a row of any other class refuses
// its key, and its bounds are not read.
// The setting's own type says how a row is read. A choice key carries no bounds: any of the
// setting's own names is allowed.
const std::vector<CalibrationObjectKey> &calibration_object_keys();

struct CalibrationResolveResult
{
    CalibrationResolved resolved;
    std::vector<CalibrationCause> causes; // empty when the test can be built and is in bounds
};

// From the recipe, the committed values and the active presets as they are (no print override
// laid over them). Pure but for its counters: no model, no file, no other global. The bed and the
// printer's height are read from presets (bed_shape, max_print_height). Reads the font nowhere.
// The Rotation field turns each object about the center of its own box. The resolver works out the box one object
// then takes on the bed and where that box's center lies from the object's origin. One object fits where its turned
// outline lies on the bed with the objects' margin all round it (calibration_outline_on_bed), and several objects fit
// where the box of their grid does. A test that does not fit is refused with body_does_not_fit_bed and the room it
// needs, and where Rotation is not 0 with the angle as a third value. A text committed for a parameter that
// calibration_param_takes_percent accepts is read by calibration_parse_percent, and the number it gives is tested and
// put in force as a typed number is; any other text is value_not_a_number. A setting's values from a start and whole
// steps go through calibration_snapped_to_bounds with the bounds of the setting's row before they are tested.
// A parameter is known where the file's recipe has it. An edited value of a parameter the file has and the recipe in
// force does not read is passed over and kept.
CalibrationResolveResult resolve_calibration(const CalibrationRecipe &recipe, const CalibrationCommitted &committed,
                                             const DynamicPrintConfig &presets,
                                             const CalibrationRecipe *file = nullptr);

// True when id may be the id of a committed value for this recipe: a parameter the recipe lists and does not hide,
// flow_limit or flow_floor when the recipe's sweep is a speed sweep, or rotation for any recipe. The one test the
// resolver's unknown_parameter and Restore both make.
bool calibration_has_parameter(const CalibrationRecipe &recipe, const std::string &id);

// degrees: the step of the Rotation field's - and + buttons, and its two stops. No recipe declares the field: the
// engine makes it for every test, and no expression reads it.
inline constexpr double CAL_ROTATION_STEP_DEG = 5.;
inline constexpr double CAL_ROTATION_LOWEST_DEG = -180.;
inline constexpr double CAL_ROTATION_HIGHEST_DEG = 180.;

// Where the step buttons of a parameter's field stop: the narrowest of the bounds that the resolver keeps the
// parameter's value within and that are known without evaluating anything. Those are the recipe's min and max where
// each is written as a number, the bounds of the setting the parameter is bound to, and those of that setting's row in
// the list of object keys when the row is of the class Allowed. A bound the recipe writes as an expression is not among
// them, so a value inside the stops can still be outside that bound. A side with no such bound has no stop.
struct CalibrationParamStops
{
    std::optional<double> lowest, highest;
};
CalibrationParamStops calibration_param_stops(const CalibrationParam &param);

// True for a parameter whose field reads a typed percent as hundredths: a field of decimal numbers that shows no unit,
// because the recipe gives the parameter none and the setting it is bound to, where it has one, shows none either. A
// field of whole numbers and a field with a unit read no percent, and neither do Max flow, Min flow and Rotation,
// which are no parameter of the recipe.
bool calibration_param_takes_percent(const CalibrationParam &param);

// How near a swept value may be to its setting's bound and still be read as that bound: far above the rounding the sums
// of a sweep's values carry, and far under the smallest step of any field.
inline constexpr double CAL_SNAP_TO_BOUND = 1e-9;

// The value put on lowest or on highest where it is within CAL_SNAP_TO_BOUND of it, from either side, and otherwise
// returned as it is. A bound that is not finite takes no value, and a value that is not a number stays as it is.
double calibration_snapped_to_bounds(double value, double lowest, double highest);

// The band of an object layer: the index of the band whose [lower_mm, upper_mm) contains slice_z, the layer's mid
// height in the object's coordinates. When bands_from_second_layer is set, it returns -1 for a slice_z below
// first_layer_height, and band 0 for a layer above the first and below the first band, such as a layer of a base, or
// -1 for such a layer under a state, whose base prints with the configuration's own value.
// Without the flag it returns -1 for a layer below the first band, and a setting sweep prints that layer with the first
// band's value through its first height range, or with the sweep's base value when the sweep has one. The function
// casts slice_z to float before it compares, as the engine's layer ranges do, so a caller passes the layer's own
// slice_z and casts nothing. For a test swept by copy it returns -1 at every height: its values belong to objects, not
// to heights.
int calibration_band_of(const CalibrationResolved &resolved, double slice_z);

// Where one copy of a stacked mesh lies between two heights, in mm from the body's bottom
struct CalibrationSpan
{
    double lower_mm = 0.;
    double upper_mm = 0.;
    bool operator==(const CalibrationSpan &) const = default;
};

// The copies of a stack whose bands are laid on layers, one for each band, from the lowest up. The first copy runs
// from the body's bottom to the second band's lower bound, so it takes the first layer and the first band. Every
// other copy runs from its own band's lower bound to the next band's, and the last copy to top_mm, the body's
// height. A band's upper bound is not read, because the last band's is infinite. Nothing where there is no band,
// where a lower bound or top_mm is not a finite number, where the first band's lower bound is below 0, where a
// band's lower bound is not above the one before it, and where top_mm is not above the last band's lower bound.
std::vector<CalibrationSpan> calibration_stack_spans(const std::vector<CalibrationBand> &bands, double top_mm);

// Per band, the print height at which it starts on these layers: the bottom of the first layer
// whose band it is; NaN for a band no layer falls in. Where bands_from_second_layer is set, the
// first band therefore starts at the first layer's top, not where its mesh begins over a base.
// object_layers is what generate_object_layers returns: the bottom and the top of each layer, in
// pairs. It forms each mid height as 0.5 * (bottom + top), as the engine does, and asks
// calibration_band_of.
std::vector<double> calibration_band_starts(const CalibrationResolved &resolved,
                                            const std::vector<coordf_t> &object_layers);

// The fewest layers of a band that print at the band's own value. A band with ridges has its ridge's layers besides.
inline constexpr int CAL_BAND_VALUE_LAYERS_LEAST = 2;
static_assert(CAL_BAND_VALUE_LAYERS_LEAST >= 1);

// The range of a band's height in a recipe, in mm, as a number of the file or as the value of an expression
inline constexpr double CAL_BAND_MM_LEAST = 0.2;
inline constexpr double CAL_BAND_MM_MOST = 100.;

// The most layers one band may have: a band of 20 mm at layers of 0.01 mm. With the 60 bands a sweep by height may
// have, the resolver never lays more than 120,001 layer tops for a file.
inline constexpr int CAL_BAND_LAYERS_MOST = 2000;

// The object layers of one band that is to be band_mm tall: the whole number of layers whose height is closest to
// band_mm at the layer height the slicer prints with (exact_layer_height), a half going up, and never fewer than
// CAL_BAND_VALUE_LAYERS_LEAST, plus CAL_RIDGE.layers where the test has ridges. The 1e-6 keeps a quotient that doubles
// put a hair under a half from being rounded down. Nothing where band_mm or the layer height is not above 0, or where
// the number is above CAL_BAND_LAYERS_MOST, which is tested before the number is converted to a whole one.
std::optional<int> calibration_band_layers(double band_mm, double layer_height, bool ridges);

// The tops of the first object layers of an object printed at one layer height with no raft, as the slicer lays them:
// both heights go through exact_layer_height, a first layer height of 0 is the layer height, the first top is the
// first layer height, and each later top is the one before it plus the layer height, passed through
// snap_print_z_whole_mm. It returns nothing for a layer height that is not above 0.
std::vector<double> calibration_layer_tops(double first_layer_height, double layer_height, size_t layers);

// The tops of an object's first layers at a height for each band: the first layer's top, then each band's count of
// layers at its height, each top the one before plus the height through snap_print_z_whole_mm, every height through
// exact_layer_height. Nothing where a height is not above 0 or the counts pass CAL_BAND_LAYERS_MOST.
std::vector<double> calibration_layer_tops(double first_layer_height,
                                           const std::vector<std::pair<double, int>> &heights_and_counts);

// Counted from 1, by each band's speed: the lowest band above speed by more than 1e-6 mm/s; 0 where none is
int calibration_lowest_band_above(const std::vector<CalibrationBand> &bands, double speed);
// The lowest band from which every band up is above speed, else the lowest band above it; 0 where none is.
// out_of_order is set where the bands above are not exactly the bands from the one returned up.
int calibration_band_above_reach(const std::vector<CalibrationBand> &bands, double speed, bool &out_of_order);

// The Max volumetric flow test's bead (CalibrationFlow.hpp): the smallest is CAL_FLOW_BASE_WIDTH_NOZZLES wide and
// CAL_FLOW_BASE_HEIGHT_NOZZLES tall, the largest CAL_FLOW_WIDEST_NOZZLES wide and CAL_FLOW_TALLEST_NOZZLES tall, and
// while the bead grows the walls print at the speed at which the smallest bead lays CAL_FLOW_BASE_FLOW, never above
// CAL_FLOW_BASE_SPEED_MOST. CAL_FLOW_BASE_FLOW is the one to turn, safe from 5 to 8 mm3/s.
inline constexpr double CAL_FLOW_BASE_WIDTH_NOZZLES = 1.125;
inline constexpr double CAL_FLOW_BASE_HEIGHT_NOZZLES = 0.5;
inline constexpr double CAL_FLOW_WIDEST_NOZZLES = 2.5;   // safe range 2 to 3
inline constexpr double CAL_FLOW_TALLEST_NOZZLES = 0.75; // safe range 0.6 to 0.8
inline constexpr double CAL_FLOW_BASE_FLOW = 8.;         // mm3/s
inline constexpr double CAL_FLOW_BASE_SPEED_MOST = 100.; // mm/s
inline constexpr double CAL_FLOW_HEIGHT_GRID_MM = 0.01;
// A flow test's band range starts this share of the band below's layer height under the band's bound, so the band's
// first layer takes its own height even where the slicer's layer tops and the resolver's are 0.01 mm apart. Safe from
// 0.15 to 0.3.
inline constexpr double CAL_FLOW_RANGE_LEAD = 0.25;

// The ridge at the start of each band, for every calibration test that has ridges. A number changed here changes all
// of them.
struct CalibrationRidge
{
    double out_of_wall; // how far a ridge stands out past the wall under it, as a share of the External perimeters width
    int layers;         // how many layers tall a ridge is
};
inline constexpr CalibrationRidge CAL_RIDGE = {0.40, 1};
static_assert(CAL_RIDGE.out_of_wall >= 0.25 && CAL_RIDGE.out_of_wall < 0.50);
static_assert(CAL_RIDGE.layers >= 1 && CAL_RIDGE.layers <= 3);

// mm: how far a side of a sliced layer's outline may lie from where a ridge puts it, in the check after slicing
inline constexpr double CAL_MARK_TOLERANCE_MM = 0.02;

// how far a ridge's round corner may be from a true arc, in mm, and how far a point of a cut may be from the line
// between its neighbours to be dropped before the cut is grown
inline constexpr double CAL_RIDGE_ARC_MM = 0.0005;

// the longest stretch of an outline's edge that one sample stands for
inline constexpr double CAL_MARK_SAMPLE_MM = 5.;

// degrees: a wall of a layer is read at a sample if its normal is no farther than this from the normal of the
// sample's wall
inline constexpr double CAL_MARK_FACING_DEG = 10.;
// mm: a point of an outline is left out before the outline is read if it lies no farther than this from the straight
// line between the points kept around it. Two outlines read against each other are then off by twice this at most.
inline constexpr double CAL_MARK_EDGE_NOISE_MM = 0.002;
// mm: an edge shorter than this has no sample. Such an edge can face more than CAL_MARK_FACING_DEG away from the wall
// it is part of while the outline stays within CAL_MARK_TOLERANCE_MM, so its direction is not read.
inline constexpr double CAL_MARK_EDGE_READ_MM = 0.12;
// mm: how far from a corner the sample next to that corner is
inline constexpr double CAL_MARK_CORNER_MM = 0.5;
// mm: a wall is read at a sample only if its nearest point is no farther than this from the sample
inline constexpr double CAL_MARK_REACH_MM = 5.;
// how far a corner's point may be from its corner, in multiples of the growth, when the plain layer below a layer
// is grown with sharp corners. A corner of 11.5 degrees or wider keeps its point.
inline constexpr double CAL_MARK_MITER_LIMIT = 10.;
// 0.1736 is the sine of CAL_MARK_FACING_DEG
static_assert(CAL_MARK_FACING_DEG == 10. && CAL_MARK_EDGE_READ_MM * 0.1736 >= CAL_MARK_TOLERANCE_MM);

// A face of a body leans where the part of its normal along Z and the part across Z are each more than this share of
// the normal's length. The share keeps the rounding of a turned or stretched mesh from making an upright wall lean,
// and it is not a knob.
inline constexpr double CAL_MARK_LEAN_SHARE = 0.001;
// mm: how far past the slicer's own cut the place that the check after slicing leaves out reaches around a body's
// leaning faces. It is the one knob of that rule, safe from 0 to 0.2 mm at the default closing radius.
inline constexpr double CAL_MARK_LEAN_BESIDE_MM = 0.02;
// A layer of a leaning body is counted in CAL_MARK_LEAN_UNREAD where the check reads less than this share of its
// outline. The count refuses nothing, so the share changes no verdict of the check, and it is not a knob.
inline constexpr double CAL_MARK_LEAN_UNREAD_SHARE = 0.5;

// The band, counted from 0, whose ridge a layer of that slice height is in: the height is at or above the ridge's
// lower bound and below its upper one, compared as calibration_band_of compares. -1 for a layer in no ridge and for a
// test with no ridges.
int calibration_mark_of(const CalibrationResolved &resolved, double slice_z);

// True where the printer's Extruder type chooses the recipe's variant: the recipe has two variants, one with the id
// direct and one with the id bowden.
bool calibration_variants_by_extruder_type(const CalibrationRecipe &recipe);

// The axes a move runs along, for the limits of the printer's firmware
enum class CalibrationAxes
{
    X,
    XY
};

// The limits of the printer's firmware on a print move, each with the key of the setting it was read from
struct CalibrationMachineLimits
{
    double acceleration = 0.; // mm/s²
    double speed = 0.;        // mm/s
    std::string acceleration_key;
    std::string speed_key;
};

// The acceleration, in mm/s², and the speed, in mm/s, that the printer's firmware holds a print move along those axes
// to, as the Machine limits page of that firmware has them, each with the key of the setting it was read from. Marlin,
// both kinds: Maximum acceleration when extruding, and where the machine limits are written to the G-code the lowest
// of it and the Maximum acceleration of each axis; the lowest Maximum feedrate of the axes. On Marlin the first of a
// limit's two values is read, the normal mode's, as the writer reads it. Klipper: Max acceleration and Max velocity.
// RepRapFirmware and Rapid: the lowest of the P of M204 (Accel), where that field has one, and the M201 (Max accel)
// values of the axes; the lowest M203 (Max speed) value of the axes, divided by 60. A RepRapFirmware field is read up
// to a semicolon and only where it starts with its own command word, an axis the field has no number for is not
// limited by that field, and a field that still has its setting's default text reads as not set. A member is 0 and
// its key empty where the firmware has no Machine limits, where How to apply limits is Ignore, and where no value
// above 0 can be read. Of equal values the key is the first in the order given here. It asks machine_limits_family,
// machine_limits_in_use and machine_limits_written, and tests no firmware and no mode itself.
CalibrationMachineLimits calibration_machine_limits(const DynamicPrintConfig &presets, CalibrationAxes axes);

struct CalibrationLimit
{
    double value = 0.; // 0 where it is not known
    std::string key;   // the setting it was read from; empty where it is not known
};
// The profile's value of a cornering limit, as the Machine limits page of its firmware has it. It is counted
// against and never written to the printer: on most profiles it is a shipped default.
// square_corner_velocity: Klipper's Square corner velocity. junction_deviation: Marlin's Maximum junction
// deviation, its first value. jerk_xy: on Marlin the lower of Maximum jerk X and Y, their first values; on
// RepRapFirmware and Rapid the lower of the X and the Y of the M566 field, divided by 60. Not known where the
// firmware has no such setting, where How to apply limits is Ignore, where the value is not above 0 and where an
// M-code field still has its default text.
CalibrationLimit calibration_limit(const ConfigBase &config, std::string_view name);

// M566 takes X and Y in mm/min: this many to one mm/s
inline constexpr double CAL_M566_PER_MM_S = 60.;

// A sized tower's wall is at least this many times v * v / a long, so that it holds the wall speed v at the
// acceleration a over at least a third of its length
inline constexpr double CAL_REACH_FACE_FACTOR = 1.5;

// mm/s²: what a sized test works with where its file sets no wall acceleration, the profile sets no Default
// acceleration and the printer has no acceleration limit
inline constexpr double CAL_ASSUMED_ACCELERATION = 1500.;

// the tolerance an outline is tidied with before its runs are read
inline constexpr double CAL_RUN_TIDY_MM = 0.01;

// The length of a wall on which the printer just reaches a speed v from a stop and stops again, as a multiple of
// v * v / a. It is 1 where the firmware speeds up and slows down with nothing between. Klipper plans every move so that
// at least its minimum cruise ratio is travelled at the move's top speed, so there it is 1 / (1 - ratio), with the
// ratio of the printer's Klipper machine limits, and with Klipper's own 0.5 where the machine limits are ignored.
double calibration_bare_face_factor(const DynamicPrintConfig &presets);

// mm: the least side a sized tower is lowered to when the bed cannot hold its size
inline constexpr double CAL_TOWER_LEAST_MM = 20.;

// The least space a test leaves between two neighbouring objects, in mm. It does not include what an object prints
// outside its own outline, such as a brim.
inline constexpr double CAL_COPY_GAP_MM = 4.;

// The places of objects laid out in a grid, as calibration_grid returns them.
struct CalibrationGrid
{
    std::vector<Vec2d> places;  // each object's centre, measured from the first object's centre, in the order given
    Vec2d size = Vec2d::Zero(); // the width and the depth of all the objects together, with no margin
    double outline_mm = 0.;     // the length of the shortest line around all the objects, with no margin
    // mm: from one object's center to the next along X and along Y. Zero along an axis on which no object has a
    // neighbour: X for one column, Y for one row, and both for one object.
    Vec2d pitch = Vec2d::Zero();
};

// Lays count objects of one footprint out in a grid. The first is at the front left, the next is to its right,
// and a new row starts behind the first row when a row is full. The distance from one object's centre to the next
// is the footprint plus gap_mm, rounded up to a whole millimetre, along X and along Y. Two neighbours are
// therefore gap_mm apart or up to 1 mm more, and every place is a whole number of millimetres from the first. A
// count of 0 returns no place, a size of zero and an outline of 0. A columns value under 1 is used as 1, and one
// above count is used as count. The function reads no bed, no preset and no model.
CalibrationGrid calibration_grid(const Vec2d &footprint, size_t count, int columns, double gap_mm);

// Returns the origin of each of the test's objects on the bed, in the order of the values: the layout's first place
// plus the object's place in the grid of resolved.footprint, less resolved.footprint_center. A test swept by copy has
// one object for each band. Every other test has one object, however many bands it has, and that object is at the
// layout's first place less footprint_center. A test with no band has no object, and the function returns no place.
// No other function decides where an object is placed.
std::vector<Vec2d> calibration_places(const CalibrationResolved &resolved);

// The tolerance of a flow, in mm3/s. Every comparison of a flow with a limit and every rounding of
// a flow uses it: the engine forms a wall's cross-section in single precision.
inline constexpr double CAL_FLOW_TOLERANCE_MM3_S = 1e-4;

// mm/s: the fast part of a drawn line must print at least this much faster than its slow parts, or the test is refused.
inline constexpr double CAL_DRAWN_MIN_SPEED_STEP_MM_S = 5.;

// How far a wall move of a drawn test's G-code may lie from its path.
inline constexpr double CAL_DRAWN_POSITION_TOLERANCE_MM = 0.002;

// The warnings of a speed sweep, in this order. flow_above_ceiling, where flow_test is false:
// fastest_flow - tolerance > flow_limit. flow_below_floor: flow_floor is above 0 and
// slowest_flow + tolerance < flow_floor, and where flow_test is true flow_floor is not above
// flow_limit. filament_flow_limit_unset: filament_flow_unset is true. The tolerance is
// CAL_FLOW_TOLERANCE_MM3_S, and each comparison is made exactly as it is written here. For a drawn body two more
// follow: fast_speed_capped (fast_speed_asked, fast_speed_held_by_flow) when fast_speed_held_by_flow is above 0, then
// fast_speed_not_reached (fast_speed_asked, fast_speed_held_by_acceleration) when fast_speed_held_by_acceleration is
// above 0. A sized test whose acceleration_from is assumed then gives acceleration_assumed (default_acceleration,
// CAL_ASSUMED_ACCELERATION, and acceleration_limit_field or _ where it is empty). On a speed sweep the one band warning
// calibration_band_warning chooses follows, and nothing else: band_speed_above_limit (wall_speed_limit, wall_speed,
// first_band_above_limit); a band not reached, with the X and Y of body_size, wall_speed_reach and
// first_band_above_reach, as band_speed_not_reached where acceleration_from is profile, as
// band_speed_not_reached_at_limit with acceleration_limit and sizing_acceleration after them where it is limit, and as
// band_speed_not_reached_bands_only where it is assumed or recipe; or band_speed_held_briefly (the X and Y of
// body_size, the X and Y of size_needed). On any other sized tower three more follow: wall_acceleration_limited
// (wall_acceleration_limit, wall_acceleration, wall_acceleration_asked) when wall_acceleration_limit is not empty,
// wall_speed_limited (wall_speed_limit, wall_speed, wall_feed) when wall_speed_limit is not empty, then
// tower_smaller_than_ideal (the X and Y of body_size, the X and Y of size_needed, and rotation as a fifth where
// larger_unturned is set) when body_size is under size_needed on X or on Y. On a test that sweeps the retraction
// speed: retraction_speed_not_reached (the held length, retraction_speed_reach rounded down to a whole mm/s, the band,
// the key of the field the length was read from) where first_band_above_retraction_reach is above 0, then retraction_speed_held_by_wipe (wipe_length,
// wipe_retraction_left, wipe_retraction_rate rounded down to a whole mm/s, the band) where first_band_held_by_wipe is
// above 0; the sentence puts Extend wipe's label in front of these. Empty for every other test and while the resolved
// test has no bands. A refused test that kept its bands still returns its warnings, because the function is
// not passed the causes. Pure: it reads nothing but its argument and counts nothing. A warning stops nothing and is in
// no list of causes. calibration_reason_text makes its sentence.
std::vector<CalibrationCause> calibration_flow_warnings(const CalibrationResolved &resolved);

// Which band warning a sized test swept by wall speed shows
enum class CalibrationBandWarning
{
    none,
    above_limit,  // a band is set faster than the printer's maximum speed
    not_reached,  // a band is set faster than the walls built ever reach
    held_briefly, // a band is set faster than the walls built hold over a third of their length
};

// The one band warning calibration_flow_warnings gives a sized test swept by wall speed, at most one; none on every
// other test. The body is smaller where body_size is under size_needed on X or on Y. above_limit where
// first_band_above_limit is above 0 and either the body is not smaller or wall_speed is at or under wall_speed_reach;
// otherwise not_reached where the body is smaller and first_band_above_reach is above 0; otherwise held_briefly where
// the body is smaller and first_band_above_held is above 0. It reads those members and never the bands themselves.
// Pure: it reads nothing but its argument. The resolver counts by it and calibration_flow_warnings builds its band
// warning from it, so the two never disagree.
CalibrationBandWarning calibration_band_warning(const CalibrationResolved &resolved);

// ---- the builder (CalibrationBuilder.cpp) ---------------------------------------------------

// mm: how wide the seam line is that the builder paints up a body that declares a seam spot
inline constexpr double CAL_SEAM_LINE_MM = 1.;
// mm: how near the painted seam line a wall's point must be to count as painted, on a test's print
inline constexpr double CAL_SEAM_REACH_MM = 0.05;

struct CalibrationBuildResult
{
    std::vector<ObjectID> object_ids;        // in the order of the sweep
    std::optional<CalibrationCause> refused; // when set, no object was changed
};

// Makes the test's objects in model: meshes, one instance each, every entry of resolved.overrides and no key of its
// own, the extruder key from resolved.extruder + 1, the numbers, and for a setting sweep the height ranges, each with
// resolved.layer_height and the swept key's value there. A test swept by copy gets one object for each band, with that
// band's number and the swept key at that band's value: where bands_from_second_layer is set, on one height range from
// the top of the first layer, which is the first layer height or the layer height where that is 0, to 1 mm above
// body_size's height, with resolved.layer_height; otherwise on the object, with no height range. A flow test gets one
// height range for each band with the band's layer height, External perimeters width and Perimeters speed, taking in
// the band's ridge layer: band 1's from the first layer's top, every other band's CAL_FLOW_RANGE_LEAD of the layer
// height of the band below under the band's lower bound, each ending where the next starts. An action sweep gets
// no height range: its values are written into the G-code. A stack may stand on a base: the base's mesh once, with the
// bands and their numbers lifted to its top, built only for an action swept with a first layer. A box tower with ridges
// is one stepped box: between each ridge's two bounds its outline is mark_out larger on every side. A column tower is
// a prism of its corners at the recipe's diameter times body_scale, body_size's height tall. One fixed mesh with ridges
// is centred, scaled in X and Y by body_scale and stretched in Z to body_size's height. A column or a fixed mesh with
// ridges gets a second part after its body, with no settings of its own and named Ridges: calibration_ridges of the
// body's mesh as built, the marks counted from the body's bottom; there is no such part where no layer gives a ridge.
// A drawn body is one box of body_size with every override, no numbers and no height ranges. If its pattern is refused
// or has no paths, it is refused by the guard described below. Each object's one instance is turned by
// resolved.rotation about Z, in radians, counterclockwise seen from above; at 0 no rotation is set, so the instance is
// as it is with no turn.
// The seam paint goes on the first object's body: the file's own paint on the triangles it names, a stacked band's
// once for every band, and over it the seam line where the body has a spot, on the Ridges part too. Every later object
// copies the first object's paint.
// It removes the objects whose ids are in previous_ids. With keep_places, when every one of them is still in the model
// with an instance and as many objects are built as are removed, each new object keeps the center of the footprint of
// the object it replaces, in the order of previous_ids: it is placed at the XY offset of that object's first instance
// plus the footprint_center of the model's calibration less resolved.footprint_center. In every other case the objects
// are placed by calibration_places, each moved by moved: zero, but where update_calibration keeps a group the user
// moved where it was, and then CAL_PLACES_MOVED rises. Touches no other object and nothing else in the model. Refuses,
// with no object changed and no exception, for font_unreadable and for what the resolver should have refused before
// it: not_in_this_build with the field at fault, for a mechanism this build does not make, a column of fewer than three
// sides or with no diameter, a stack, a base or a fixed mesh whose mesh is not in the recipe, a fixed mesh with ridges
// that has no height to stretch, a number anchored on any object but the body's own, a raised number anywhere but on
// the top face of one fixed mesh, a number on the bottom face of anything but one fixed mesh, a layout whose columns
// are under 1 or above the number of bands, a resolved test
// with no bands, a flow swept by a recipe whose resolved test is no flow test or the reverse, a flow test's band whose
// width, layer height or speed is not a finite number above 0, a setting swept by a key whose value is not a number, a
// copy whose value is to start on the second
// layer on a key no height range can carry, or an override that does not read back as written once it is set. Such a
// guard is checked before the numbers are made and raises the counter CAL_BUILDER_GUARD.
CalibrationBuildResult build_calibration_objects(Model &model, const CalibrationRecipe &recipe,
                                                 const CalibrationResolved &resolved,
                                                 const std::vector<ObjectID> &previous_ids, bool keep_places,
                                                 const Vec2d &moved = Vec2d::Zero());

// True when the two would build different objects: the build part of a resolved test. Compared: overrides,
// extruder, sweep, swept, body_size, body_scale, seam_spots, size_why, size_wanted, size_needed, rotation, footprint,
// layout, drawn, layer_height, bands_from_second_layer, base where bands_from_second_layer is not set, the number of
// bands and each band's lower_mm and upper_mm; the number of marks, each mark's lower_mm and upper_mm, and mark_out;
// each band's value when the sweep is SettingByHeight or SettingByCopy, and its value, width, layer_height and speed when
// it is FlowByHeight, because a flow test's band range carries the last three; each band's shown when the recipe has
// labels;
// first_layer_height when the sweep is SettingByCopy and bands_from_second_layer is set, because each object's height
// range starts at the first layer's top, and when the recipe's numbers are on the bottom face, because each is cut up
// to a layer's top counted from the bed.
// Not compared: params, print_overrides, action_args, speed_sweep, flow_test, first_layer_height on any other test, the
// flow numbers, filament_flow_unset, drawn_built, laid, the three fast speeds, band_layers and band_height, which the
// bands' bounds and body_size carry, wall_acceleration, wall_acceleration_asked, wall_feed, wall_speed and the two
// limits' keys, acceleration_from, sizing_acceleration, acceleration_limit and acceleration_limit_field, whose size
// body_size carries, the speeds the walls hold and reach and the first bands above them and above the limit, which only
// the warnings read, footprint_center, which rotation and body_size carry, larger_unturned, which only a warning reads,
// and base where bands_from_second_layer is set, because it is then the first layer's value, which is written into the
// G-code and not stored on any object. laid is not compared, because it says how the objects on the plate were placed
// and not what would be built. body_leans is not compared, because no object is built from it.
bool calibration_build_differs(const CalibrationRecipe &recipe, const CalibrationResolved &a,
                               const CalibrationResolved &b);

// The one sequence the console and the plater run when values are committed. file is the recipe of the test's file
// itself, as the reader made it or as file_ptr() returns it. The recipe in force is the one calibration_recipe_in_force
// gives for file, presets and committed. The test is resolved and built with the recipe in force, and the calibration
// is stored with it and with file. It resolves, then builds when there is no calibration yet, when the recipe in force
// is not the object the current calibration was built from, or when the build part differs, unless the causes include a
// code that builds nothing (then nothing is built and the model keeps its
// objects). It builds with keep_places when the model's calibration already has a laid equal to the new layout. A
// changed number of objects, a changed bed or a changed margin therefore lays the objects out again, and a changed
// value does not. A changed Rotation that lays the objects out again keeps a group the user moved where it is: when
// the rotation differs from the model's calibration's, the number of objects is the same, every one of them is still
// on the plate and the bed's box is the same, it builds with moved set to the middle of the box of the objects'
// footprints as they are on the plate less that middle as they were laid. In every other case moved is zero. It sets
// the stored calibration's laid: where it built, the layout it built by; in every other case the laid of the
// calibration before it, and none where there was none. It then sets model.calibration, unless the new calibration
// would equal the model's current one in everything, object ids included, in which case the model keeps its pointer.
// When the builder refuses, the calibration is stored with the builder's cause after the resolver's, with the resolved
// test's bands emptied as for every code that builds nothing, and with the object ids the model had, so the next update
// finds the build part different and builds again. When it builds, it sets drawn_built on the stored calibration to the
// pattern it built from; otherwise it keeps the drawn_built of the calibration before it, or leaves it empty if there
// was none. When a cause stops the build and the calibration before it has objects, the stored calibration keeps that
// calibration's overrides, the ones the objects were built with. When a cause stops the build or the builder refuses,
// and the calibration before it has objects, the stored calibration keeps that calibration's rotation, footprint and
// footprint_center, the ones the objects on the plate were built with. Returns true when the objects were replaced. A
// null file, or a file that is a copy made for a firmware (in_force_copy), changes nothing, returns false and raises
// the counter CAL_BUILDER_GUARD.
bool update_calibration(Model &model, std::shared_ptr<const CalibrationRecipe> file,
                        const CalibrationCommitted &committed, const DynamicPrintConfig &presets);

// ---- the print (CalibrationCheck.cpp, CalibrationRealised.cpp) ------------------------------

// Writes every print override of the resolved test into config: a scalar key as it is, a
// filament key at the test's tool after filling a shorter vector by repeating its first value.
// A key that config does not have is skipped, except a filament's override of a retraction setting, which is added
// with no value at every extruder before the tool's value is written, so Print::apply lays it on the printer's
// setting as it lays every filament override (a console fixture's configuration holds no such key). When it writes
// filament_max_volumetric_flow it writes
// the same value at the same index to the legacy alias filament_max_volumetric_speed, when
// config has that key; the alias is on no list and the check does not compare it. It writes
// nothing at all when the test's tool is not an extruder of config (its index is at or past the
// size of nozzle_diameter): filling a short vector up to that index would grow every filament
// vector past the extruder count. The one function for Print::apply, the window's row builder
// and the plater's copy of the scene's keys.
void apply_calibration_print_overrides(DynamicPrintConfig &config, const Calibration &calibration);

// True when model has a calibration and at least one object that the calibration owns.
// Calibration.cpp.
bool model_holds_calibration_objects(const Model &model);

// Returns the calibration the print of this model carries: the model's own, when model_holds_calibration_objects is
// true or when that calibration owns no object at all, and nothing otherwise.
// Calibration.cpp.
CalibrationPtr calibration_for_print(const Model &model);

struct CalibrationCheckObject
{
    ObjectID id;
    std::string name;
    size_t printable_instances = 0;
    int raft_layers = 0;
};

// Every reason the print must refuse the test: the calibration's own causes first, then what the check computes. config
// is the print's own configuration in Print::validate, or the presets with the print overrides laid over them in the
// window. extruders_in_use is Print::extruders(). An empty list means the test may slice. Raises the check's counters.
// When extruder_not_present is among the calibration's causes, it does not compare the print overrides, because the
// overlay wrote none. A raft is refused under a test read by height or built with ridges. A nozzle temperature test
// requires the Maximum nozzle temperature to be set at its extruder, and a test that sweeps the pressure advance by
// cell or by height requires the switch calibration_pressure_advance_switch_to_enable names on config to be on there;
// the cause names that switch. The high flow switch is read as config has it. The ordinary
// switch is read as the engine prints with it, so config must have the high flow pair laid over the ordinary one, as
// Print::apply does. Neither requirement is checked where calibration_requirements_asked is false. A retraction
// override the test writes at a filament's key is compared at the printer's key of that name, at the test's tool,
// where config has no filament key: the print's own configuration holds the override there.
std::vector<CalibrationCause> check_calibration(const Calibration &calibration, const ConfigBase &config,
                                                const std::vector<CalibrationCheckObject> &objects,
                                                const std::vector<unsigned int> &extruders_in_use);

// False where the test's own causes hold flavor_not_supported or extruder_not_present, and true otherwise. No setting
// can make a test run on a firmware with no command for it or on an extruder the printer does not have, so the check
// raises no requirement there and the window lists no Requirement row.
bool calibration_requirements_asked(const Calibration &calibration);

// The key of the switch a pressure advance test requires at extruder, counted from 0, whatever the two switches are.
// It is filament_enable_pressure_advance_high_flow where all of these hold: the nozzle there is high flow, config has
// both high flow keys, and filament_enable_pressure_advance and filament_pressure_advance each have a value for every
// extruder. It is filament_enable_pressure_advance otherwise. Every key is read as the engine reads a value by
// extruder, and a missing key reads as off or as a plain nozzle. It reads no value the high flow resolution writes, so
// the presets and the engine's configuration give the same key.
std::string calibration_pressure_advance_switch_to_enable(const ConfigBase &config, int extruder);

// The pressure advance pair the user edits for one extruder, and what its two fields hold there
struct CalibrationPressureAdvancePair
{
    std::string switch_key;
    std::string value_key;
    bool enabled = false; // the switch the test requires is on, so the check raises no cause
    std::string value;    // the number in value_key's field, as the writer's command carries it
};

// The pair of the presets as they are, not resolved, at extruder, counted from 0. Where
// calibration_pressure_advance_switch_to_enable names the high flow switch, the pair is the high flow pair in every
// state of the two switches, and enabled is that switch at extruder. Otherwise enabled is
// filament_enable_pressure_advance at extruder in a copy of the presets that resolve_high_flow_overrides_into has
// resolved, as Print::apply does, and the keys are the high flow pair's only where the engine took that pair: the
// nozzle there is high flow, filament_enable_pressure_advance_high_flow is on there, and the copy's switch there is on
// with the high flow field's number. value is value_key's field at extruder in the presets:
// GCodeWriter::pressure_advance_number of it, read back and written as calibration_number_token writes a number, so a
// field of 0.04567 reads "0.0457" and one of 0.00004 reads "0". A missing key reads as off, as a plain nozzle or as 0.
CalibrationPressureAdvancePair calibration_pressure_advance_pair(const DynamicPrintConfig &presets, int extruder);

// Reads the finished G-code of a print that carries a calibration and returns the first band that did not print its
// value (realised_mismatch) or could not be read (realised_unreadable). Returns nothing for a sweep the engine does not
// check. For a sweep by cell each cell counts as a band, and cell 0 is the first layer, which is outside the cells:
// each extruding wall move must lie on a path of the drawn pattern and print with its cell's value, and a move of the
// first layer with the pressure advance the engine writes before it, as the writer's command writes that number. A
// sweep by cell reads pressure advance commands from the file's first line and moves from the first layer change. A
// pressure advance sweep by height does the same, and its band 0, the object's first layer, is judged as cell 0 is:
// at the pressure advance the engine writes before it, and never as a mismatch. The layers and their heights are
// listed from the applied print with generate_object_layers, as the band starts are; a sweep by cell also reads the
// first sliced layer of its object to place the pattern. For a test with ridges it also reads the outline of each
// sliced layer of the test's object. A test that sets a retraction by band has each retraction after a layer's first
// extruding move read whole, with its move back, against the value the layer holds (the band's above its ridge, the
// held one on a ridge), the first layer not read; a missing ;CAL end line is refused first, then each band in order,
// its ridge before its plain layers.
// Changes nothing. If warning is passed, it is set to a realised_line_unread cause for the first band with a move after
// a line the check could not read, or left empty. A warning stops nothing, and a refusal leaves it empty.
std::optional<CalibrationCause> check_calibration_realised(const Print &print, std::string_view gcode,
                                                           std::optional<CalibrationCause> *warning = nullptr);

} // namespace Luminary
