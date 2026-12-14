///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas, Tomáš Mészáros @tamasmeszaros, Pavel Mikuš @Godrak, David Kocík @kocikdav, Oleksandra Iushchenko @YuSanka, Vojtěch Král @vojtechkral, Enrico Turri @enricoturri1966
///|/ Copyright (c) 2023 Pedro Lamas @PedroLamas
///|/ Copyright (c) 2020 Sergey Kovalev @RandoMan70
///|/ Copyright (c) 2021 Martin Budden
///|/ Copyright (c) 2021 Ilya @xorza
///|/ Copyright (c) 2020 Paul Arden @ardenpm
///|/ Copyright (c) 2019 Spencer Owen @spuder
///|/ Copyright (c) 2019 Stephan Reichhelm @stephanr
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/ Copyright (c) SuperSlicer 2018 Remi Durand @supermerill
///|/ Copyright (c) 2016 - 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2013 - 2015 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2015 Maksim Derbasov @ntfshard
///|/ Copyright (c) 2015 Alexander Rössler @machinekoder
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
// Configuration store of preFlight.
//
// The configuration store is either static or dynamic.
// DynamicPrintConfig is used mainly at the user interface. while the StaticPrintConfig is used
// during the slicing and the g-code generation.
//
// The classes derived from StaticPrintConfig form a following hierarchy.
//
// FullPrintConfig
//    PrintObjectConfig
//    PrintRegionConfig
//    PrintConfig
//        GCodeConfig
//

#pragma once

#include <boost/preprocessor/facilities/empty.hpp>
#include <boost/preprocessor/punctuation/comma_if.hpp>
#include <boost/preprocessor/seq/for_each.hpp>
#include <boost/preprocessor/seq/for_each_i.hpp>
#include <boost/preprocessor/stringize.hpp>
#include <boost/preprocessor/tuple/elem.hpp>
#include <boost/preprocessor/tuple/to_seq.hpp>
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <boost/container_hash/hash.hpp>
#include <cereal/cereal.hpp>
#include <algorithm>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "luminary/core/Prelude.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary
{
class FullPrintConfig;
class GCodeConfig;
class MachineEnvelopeConfig;
class PrintConfig;
class PrintObjectConfig;
class PrintRegionConfig;

enum GCodeFlavor : unsigned char
{
    gcfRapid,
    gcfRepRapFirmware,
    gcfRepRapSprinter,
    gcfRepetier,
    gcfTeacup,
    gcfMakerWare,
    gcfMarlinLegacy,
    gcfMarlinFirmware,
    gcfKlipper,
    gcfSailfish,
    gcfMach3,
    gcfMachinekit,
    gcfSmoothie,
    gcfNoExtrusion,
};

enum class MachineLimitsUsage
{
    EmitToGCode,
    TimeEstimateOnly,
    Ignore,
    Count,
};

enum PrintHostType
{
    htRapid,
    htDuet,
    htMoonraker,
    htPrusaLink,
    htOctoPrint,
    htFlashAir,
    htAstroBox,
    htRepetier,
    htMKS,
};

enum AuthorizationType
{
    atKeyPassword,
    atUserPassword
};

enum class FuzzySkinType
{
    None,
    // No holes options
    External,      // External perimeters (no holes)
    ExternalPlus1, // External perimeters +1 (no holes)
    ExternalPlus2, // External perimeters +2 (no holes)
    ExternalPlus3, // External perimeters +3 (no holes)
    All,           // All perimeters (no holes)
    // With holes options
    ExternalWithHoles,      // External perimeters (incl holes)
    ExternalPlus1WithHoles, // External perimeters +1 (incl holes)
    ExternalPlus2WithHoles, // External perimeters +2 (incl holes)
    ExternalPlus3WithHoles, // External perimeters +3 (incl holes)
    AllWalls,               // All perimeters (incl holes)
};

enum class FuzzySkinNoiseType
{
    Classic,     // Original random noise (default)
    Perlin,      // Coherent Perlin noise
    Billow,      // Softer, cloud-like noise
    RidgedMulti, // Sharp, jagged features
    Voronoi,     // Cell-based patchwork
};

enum class FuzzySkinMode
{
    Displacement, // Offset path perpendicular to surface (default)
    Extrusion,    // Vary extrusion width instead of path
    Combined,     // Both displacement and extrusion
};

enum class FuzzySkinPointPlacement
{
    Standard,       // Original algorithm - faster, may cut corners at large point distances
    ShapeFollowing, // Preserves corner vertices for better accuracy at larger point distances
};

enum class FuzzySkinPaintedPerimeters
{
    External,      // Only outermost perimeter (perimeter 0)
    ExternalPlus1, // External + 1 inner perimeter (perimeters 0-1)
    ExternalPlus2, // External + 2 inner perimeters (perimeters 0-2)
    ExternalPlus3, // External + 3 inner perimeters (perimeters 0-3)
    All,           // All perimeters
};

enum class FuzzySkinVisibilityDetection
{
    fsvdPrecise,  // 1mm sampling - highest accuracy
    fsvdStandard, // 2mm sampling - good balance (default)
    fsvdRelaxed,  // 4mm sampling - faster
    fsvdMinimal,  // 8mm sampling - fastest
};

enum class TopSurfaceVisibilityDetection
{
    tsvdPrecise,  // 1mm sampling - highest accuracy
    tsvdStandard, // 2mm sampling - good balance (default)
    tsvdRelaxed,  // 4mm sampling - faster
    tsvdMinimal,  // 8mm sampling - fastest
};

enum PerimeterCompression
{
    pcMinimal = 0,    // 75% of bead width (minimal compression)
    pcModerate = 1,   // 50% of bead width (moderate compression)
    pcAggressive = 2, // 25% of bead width (aggressive compression)
};

enum ThinWallPrecision
{
    twp001, // 0.001mm (1 micron)
    twp005, // 0.005mm (5 microns)
    twp01,  // 0.01mm  (10 microns) - default
    twp05,  // 0.05mm  (50 microns)
    twp1,   // 0.1mm   (100 microns)
};

enum class FanSpinupResponseType
{
    fsrtAxial,       // Fast response (small axial fans) - exponent 0.7
    fsrtBlower,      // Moderate response (typical blowers) - exponent 0.5
    fsrtHighInertia, // Slow response (high-inertia blowers) - exponent 0.4
};

enum InfillPattern : int
{
    ipRectilinear,
    ipMonotonic,
    ipMonotonicLines,
    ipAlignedRectilinear,
    ipAlignedMonotonic,
    ipGrid,
    ipTriangles,
    ipStars,
    ipCubic,
    ipLine,
    ipConcentric,
    ipHoneycomb,
    ip3DHoneycomb,
    ipGyroid,
    ipHilbertCurve,
    ipArchimedeanChords,
    ipOctagramSpiral,
    ipAdaptiveCubic,
    ipSupportCubic,
    ipSupportBase,
    ipLightning,
    ipEnsuring,
    ipZigZag,
    ipCount,
};

enum class IroningType
{
    TopSurfaces,
    TopmostOnly,
    AllSolid,
    Count,
};

enum class SlicingMode
{
    // Regular, applying the FillRule::NonZero rule when creating ExPolygons.
    Regular,
    // Compatible with 3DLabPrint models, applying the FillRule::EvenOdd rule when creating ExPolygons.
    EvenOdd,
    // Orienting all contours CCW, thus closing all holes.
    CloseHoles,
};

enum SupportMaterialPattern
{
    smpRectilinear,
    smpRectilinearGrid,
    smpHoneycomb,
};

enum SupportMaterialStyle
{
    smsGrid,
    smsSnug,
    smsOrganic,
    smsBaobab,
};

enum SupportMaterialInterfacePattern
{
    smipAuto,
    smipRectilinear,
    smipConcentric,
};

enum SupportBottomContactGap
{
    sbcgNoGap,     // No gap (0)
    sbcgHalfLayer, // Half layer height gap
    sbcgFullLayer, // Full layer height gap
};

enum SupportTopContactGap
{
    stcgNoGap,     // No gap (0) - soluble mode
    stcgHalfLayer, // Half layer height gap (requires interface layers)
    stcgFullLayer, // Full layer height gap
    stcgCustom,    // Custom gap value (uses support_material_contact_distance_custom)
};

enum InterlockFlowDetection
{
    ifdPrecise,  // 1mm sampling - highest accuracy, more CPU
    ifdStandard, // 2mm sampling - good balance
    ifdRelaxed,  // 4mm sampling - faster, less precise at boundaries
    ifdMinimal,  // 8mm sampling - fastest, least precise
};

enum SerpentineRidges
{
    srAligned,   // mouths stack vertically: straight external ridges
    srStaggered, // half-tooth stagger per layer (brickwork)
    srRandom,    // deterministic per-layer hash
};

enum SerpentineAimType
{
    satConvergent,    // depth teeth aim at the part anchor (smooth radial fan)
    satPerpendicular, // depth teeth aim square to the inner boundary
};

enum SeamPosition
{
    spRandom,
    spNearest,
    spAligned,
    spRear
};

// Which filament to use for the first N layers when color mixing is active.
// Bottom face of the print is visually exposed (glass beds, flipped prints) and color-mixing
// dither produces visible striping there before the cycle has had room to converge. Picking a
// dedicated base filament keeps the bed-adhesion layers uniform and hides the dither.
enum ColorMixingBaseExtruder
{
    cmbeDarkest,       // auto-pick the darkest loaded filament (hides dither artifacts best)
    cmbeLightest,      // auto-pick the brightest loaded filament
    cmbeVolumeDefault, // use whatever extruder the volume is assigned to
};

enum SeamNotchType
{
    sntRegular,
    sntNipTuck,
    sntNip,
    sntTuck,
    sntAlternating
};

enum class ScarfSeamPlacement
{
    nowhere,
    countours,
    everywhere
};

// Ported from OrcaSlicer (originally from SuperSlicer)
enum BrimType
{
    btOuterOnly,
    btInnerOnly,
    btOuterAndInner,
    btEar,     // Mouse ears - only at sharp corners
    btPainted, // Manually painted brim areas
};

enum DraftShield
{
    dsDisabled,
    dsLimited,
    dsEnabled
};

enum class LabelObjectsStyle
{
    Disabled,
    Octoprint,
    Firmware
};

enum class PerimeterGeneratorType
{
    // Perimeter generator with variable extrusion width based on the paper
    // "A framework for adaptive width control of dense contour-parallel toolpaths in fused deposition modeling" ported from Cura.
    Arachne,
    // Athena produces precise perimeters with exact user-specified widths
    // for maximum dimensional accuracy
    Athena
};

enum class TopOnePerimeterType
{
    None,
    TopSurfaces,
    TopmostOnly,
    Count
};

enum class GCodeThumbnailsFormat
{
    PNG,
    JPG,
    QOI,
    // BTT_TFT: RGB565 hex-text preview consumed by BigTreeTech TFT touchscreens
    BTT_TFT,
    // COLPIC: Elegoo/Chitu palette-encoded preview consumed by Neptune-series firmware (;gimage:/;simage: markers)
    COLPIC
};

enum class EnsureVerticalShellThickness
{
    Disabled,
    Partial,
    Enabled,
};

enum class CoolingSlowdownLogicType
{
    UniformCooling,
    ConsistentSurface,
    Proportional,
};

// Whether an extruder is direct drive or Bowden; calibration tests read it to choose their default values
enum class ExtruderType
{
    DirectDrive,
    Bowden,
};

#define CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(NAME)                     \
    template<>                                                           \
    const t_config_enum_names &ConfigOptionEnum<NAME>::get_enum_names(); \
    template<>                                                           \
    const t_config_enum_values &ConfigOptionEnum<NAME>::get_enum_values();

CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PrinterTechnology)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(GCodeFlavor)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(MachineLimitsUsage)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PrintHostType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(AuthorizationType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinNoiseType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinPointPlacement)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinPaintedPerimeters)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinVisibilityDetection)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(TopSurfaceVisibilityDetection)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(InfillPattern)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(IroningType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SlicingMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialPattern)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialStyle)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialInterfacePattern)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportBottomContactGap)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportTopContactGap)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SeamPosition)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ScarfSeamPlacement)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(BrimType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(DraftShield)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(LabelObjectsStyle)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(GCodeThumbnailsFormat)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ForwardCompatibilitySubstitutionRule)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PerimeterGeneratorType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(TopOnePerimeterType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(EnsureVerticalShellThickness)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(CoolingSlowdownLogicType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FanSpinupResponseType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ExtruderType)

#undef CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS

class DynamicPrintConfig;
class ModelConfig;

// The most extruders a printer may have: the extruder count inputs stop there, and a config
// loaded with more keeps its first ones (Preset::cap_extruders)
static constexpr size_t MAX_EXTRUDERS = 24;

// Defines every configuration option, including the properties of the GUI dialogs.
// Does not store the actual values, but defines default values.
class PrintConfigDef : public ConfigDef
{
public:
    PrintConfigDef();

    static void handle_legacy(t_config_option_key &opt_key, std::string &value);
    static void handle_legacy_composite(DynamicPrintConfig &config);
    // The same upgrades on a config laid over base as a set of overrides (a console --load file or --reslice
    // delta): a step that reads whether a key is present reads base where the config lacks the key, so a key the
    // config does not carry keeps base's value. An empty base gives the one-argument form.
    static void handle_legacy_composite(DynamicPrintConfig &config, const ConfigBase &base);
    // What a load can judge only once a config is read as a whole. A config that holds both the firmware and
    // How to apply limits, with a mode the firmware does not keep (machine_limits_usage_for), takes the mode it
    // keeps. The change is counted and logged and goes into the context's quiet records, under every rule. It
    // is listed in no substitutions. A config that lacks either setting is left as it is.
    static void hold_loaded_config(DynamicPrintConfig &config, ConfigSubstitutionContext &substitutions);

    // The overhang perimeter settings a config written before they existed lacks, taken from the
    // values those perimeters printed with: the speeds and accelerations from the bridge values, the
    // external overhang fan and spin-up rows from the inner overhang rows, each external dynamic
    // overhang speed band from its inner band as written. The external seam gap and its filament
    // override are the same kind of split: each takes a copy of the seam gap that served every loop.
    // Read from what the config carries: a config that has either key of a pair (the external key of
    // a fan row, a band or a seam gap), or lacks the source key, keeps that row or band as it is.
    // Returns the keys to write, empty when nothing applies.
    static DynamicPrintConfig legacy_overhang_roles(const ConfigBase &config);
    // Writes legacy_overhang_roles() into a whole config, counted; returns whether it wrote.
    static bool handle_legacy_overhang_roles(DynamicPrintConfig &config);
    // Which rows of the upgrade the partial configs of a project (objects, parts, layer ranges)
    // take. A partial config cannot be judged by its own keys (an override of the bridge speed alone
    // is also what a current file writes), so the project config decides: a row applies when the
    // project config, as the file holds it, lacks that row's keys. Without a project config every
    // row applies; the 3MF reader closes every row itself for a file preFlight 1.5.0 or later wrote
    // without one.
    // The rows are decided apart: a project saved with the speeds but before the accelerations
    // opens the acceleration row only, and one saved before the external overhang fan rows opens
    // those rows alone. The band row opens when the project config carries no external band.
    struct OverhangRolesGate
    {
        bool speed{true};
        bool accel{true};
        bool fan{true};
        bool spinup{true};
        bool bands{true};
        bool seam_gap{true};
    };
    static OverhangRolesGate overhang_roles_gate(const ConfigBase *project_config_as_read);
    // Writes the rows the gate opens into a partial config, counted; returns whether it wrote. A seam
    // gap row the gate closes is counted as withheld: by the project config for a partial config, by
    // the config it is laid over for a whole one.
    static bool handle_legacy_overhang_roles(ModelConfig &config, const OverhangRolesGate &gate);
    static bool handle_legacy_overhang_roles(DynamicPrintConfig &config, const OverhangRolesGate &gate);
    // Writes both overhang perimeter speeds from the config's bridge speed and both overhang
    // perimeter accelerations from its bridge acceleration whatever the config carries, each row
    // counted, for an imported profile whose source has no such settings.
    static void overhang_roles_from_bridge(DynamicPrintConfig &config);
    // Writes each external dynamic overhang speed band from its inner band as written, whatever the
    // config carries, counted, for an imported profile whose source has one set of bands.
    static void overhang_bands_to_external(DynamicPrintConfig &config);

    // Array options growing with the number of extruders
    const std::vector<std::string> &extruder_option_keys() const { return m_extruder_option_keys; }
    // Options defining the extruder retract properties. These keys are sorted lexicographically.
    // The extruder retract keys could be overidden by the same values defined at the Filament level
    // (then the key is further prefixed with the "filament_" prefix).
    const std::vector<std::string> &extruder_retract_keys() const { return m_extruder_retract_keys; }
    // Integer options naming one extruder, 1 based; 0 means the default where the option allows it.
    // "extruder" is an object's, a part's or a layer range's own extruder.
    const std::vector<std::string> &extruder_assignment_keys() const { return m_extruder_assignment_keys; }

private:
    void init_common_params();
    void init_fff_params();
    void init_extruder_option_keys();
    // The scope reason of every print-level FFF key (why it is not per object)
    void init_scope_reasons();

    std::vector<std::string> m_extruder_option_keys;
    std::vector<std::string> m_extruder_retract_keys;
    std::vector<std::string> m_extruder_assignment_keys;
};

// The one and only global definition of the configuration options.
// This definition is constant.
extern const PrintConfigDef print_config_def;

class StaticPrintConfig;

// Minimum object distance for arrangement, based on printer technology.
double min_object_distance(const ConfigBase &cfg);

// Dynamic configuration, used to override the configuration
// per object, per modification volume or per printing material.
// The dynamic configuration is also used to store user modifications of the print global parameters,
// so the modified configuration values may be diffed against the active configuration
// to invalidate the proper slicing resp. g-code generation processing steps.
class DynamicPrintConfig : public DynamicConfig
{
public:
    DynamicPrintConfig() {}
    DynamicPrintConfig(const DynamicPrintConfig &rhs) : DynamicConfig(rhs) {}
    DynamicPrintConfig(DynamicPrintConfig &&rhs) noexcept : DynamicConfig(std::move(rhs)) {}
    explicit DynamicPrintConfig(const StaticPrintConfig &rhs);
    explicit DynamicPrintConfig(const ConfigBase &rhs) : DynamicConfig(rhs) {}

    DynamicPrintConfig &operator=(const DynamicPrintConfig &rhs)
    {
        DynamicConfig::operator=(rhs);
        return *this;
    }
    DynamicPrintConfig &operator=(DynamicPrintConfig &&rhs) noexcept
    {
        DynamicConfig::operator=(std::move(rhs));
        return *this;
    }

    static DynamicPrintConfig full_print_config();
    static DynamicPrintConfig full_print_config_with(const t_config_option_key &opt_key, const std::string &str,
                                                     bool append = false)
    {
        auto config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict(opt_key, str, append);
        return config;
    }
    static DynamicPrintConfig full_print_config_with(std::initializer_list<SetDeserializeItem> items)
    {
        auto config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict(items);
        return config;
    }
    static DynamicPrintConfig new_with(const t_config_option_key &opt_key, const std::string &str, bool append = false)
    {
        DynamicPrintConfig config;
        config.set_deserialize_strict(opt_key, str, append);
        return config;
    }
    static DynamicPrintConfig new_with(std::initializer_list<SetDeserializeItem> items)
    {
        DynamicPrintConfig config;
        config.set_deserialize_strict(items);
        return config;
    }
    static DynamicPrintConfig *new_from_defaults_keys(const std::vector<std::string> &keys);

    // Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here.
    const ConfigDef *def() const override { return &print_config_def; }

    void normalize_fdm();
    // The same on a config laid over base as a set of overrides (a console --load file): the per-extruder settings
    // spiral vase turns off keep base's extruder count. An empty base gives the form without one.
    void normalize_fdm(const ConfigBase &base);

    void set_num_extruders(unsigned int num_extruders);

    // Sets every extruder assignment naming an extruder above extruder_count to its default.
    // Returns the number of assignments reset.
    size_t reset_extruders_above(size_t extruder_count);
    // Removes every extruder assignment naming an extruder above extruder_count, so the value comes
    // from the level below (an object's from the print's). Returns the number removed.
    size_t erase_extruders_above(size_t extruder_count);

    // Validate the PrintConfig. Returns an empty string on success, otherwise an error message is returned.
    std::string validate();

    // Verify whether the opt_key has not been obsoleted or renamed.
    // Both opt_key and value may be modified by handle_legacy().
    // If the opt_key is no longer valid in this version, opt_key is cleared by handle_legacy().
    // handle_legacy() is called internally by set_deserialize().
    // The two keys of the legacy tuned nozzle pin are held on this config instead, for handle_legacy_composite().
    void handle_legacy(t_config_option_key &opt_key, std::string &value) const override;

    // Called after a config is loaded as a whole.
    // Perform composite conversions, for example merging multiple keys into one key.
    // For conversion of single options, the handle_legacy() method above is called.
    void handle_legacy_composite() override { PrintConfigDef::handle_legacy_composite(*this); }

    // A loaded number beyond its option's declared limits takes the limit. A bridge flow ratio above 20
    // and up to 200 is read as a percent. A seam notch angle above its maximum takes the option's default.
    // The three shrinkage keys are left to the whole-config step, which converts them first.
    void hold_loaded_option(const t_config_option_key &opt_key, const ConfigOptionDef &def, const std::string &loaded,
                            ConfigOption &option, ConfigSubstitutionContext &substitutions) override;

    // The whole-config hold of a load (PrintConfigDef::hold_loaded_config)
    void hold_loaded_config(ConfigSubstitutionContext &substitutions) override
    {
        PrintConfigDef::hold_loaded_config(*this, substitutions);
    }

    // Makes every value savable before it is written: a text loses its control bytes but tab, line feed and
    // carriage return, and a number that is not finite (nil aside) takes its setting's default. Each repaired number
    // is listed in `listed` with its text before; a text is not listed. Returns how many options it changed.
    size_t repair_for_saving(ConfigSubstitutions &listed);

    // Gives this config the values a load of its saved text reads: the text write_ini gives is loaded under the rule
    // Enable into a new config, which replaces this one. `listed` gets the load's own records, then one for each
    // number or list of numbers that the load did not list and whose saved text changed. Returns false, with the
    // config as it was and nothing added to `listed`, when a value has no saved text or the text does not load.
    // Never throws.
    bool reload_from_saved_text(ConfigSubstitutions &listed);

    // Beside a build plate list, z_offset is written as the installed plate's Z offset, which is what a version
    // without build plate lists adds to every Z. Every other key is written as it is.
    std::string opt_saved_text(const t_config_option_key &opt_key) const override;

private:
    friend class PrintConfigDef;

    // The legacy tuned nozzle pin as the file wrote it, each key held only when the file carried it. The two keys
    // arrive one at a time and in any order, so they are held from handle_legacy() until the whole-config step reads
    // them into print_nozzles and clears them. Never copied or moved with the config.
    struct LegacyNozzlePin
    {
        std::optional<std::string> diameters; // print_nozzle_diameters
        std::optional<std::string> high_flow; // print_high_flow_nozzle
    };
    mutable std::unique_ptr<LegacyNozzlePin> m_legacy_nozzle_pin;
};

class StaticPrintConfig : public StaticConfig
{
public:
    StaticPrintConfig() {}

    // Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here.
    const ConfigDef *def() const override { return &print_config_def; }
    // Reference to the cached list of keys.
    virtual const t_config_option_keys &keys_ref() const = 0;

protected:
    // Verify whether the opt_key has not been obsoleted or renamed.
    // Both opt_key and value may be modified by handle_legacy().
    // If the opt_key is no longer valid in this version, opt_key is cleared by handle_legacy().
    // handle_legacy() is called internally by set_deserialize().
    void handle_legacy(t_config_option_key &opt_key, std::string &value) const override
    {
        PrintConfigDef::handle_legacy(opt_key, value);
    }

    // Internal class for keeping a dynamic map to static options.
    class StaticCacheBase
    {
    public:
        // To be called during the StaticCache setup.
        // Add one ConfigOption into m_map_name_to_offset.
        template<typename T>
        void opt_add(const std::string &name, const char *base_ptr, const T &opt)
        {
            assert(m_map_name_to_offset.find(name) == m_map_name_to_offset.end());
            m_map_name_to_offset[name] = (const char *) &opt - base_ptr;
        }

    protected:
        std::map<std::string, ptrdiff_t> m_map_name_to_offset;
    };

    // Parametrized by the type of the topmost class owning the options.
    template<typename T>
    class StaticCache : public StaticCacheBase
    {
    public:
        // Calling the constructor of m_defaults with 0 forces m_defaults to not run the initialization.
        StaticCache() : m_defaults(nullptr) {}
        ~StaticCache()
        {
            delete m_defaults;
            m_defaults = nullptr;
        }

        bool initialized() const { return !m_keys.empty(); }

        ConfigOption *optptr(const std::string &name, T *owner) const
        {
            const auto it = m_map_name_to_offset.find(name);
            return (it == m_map_name_to_offset.end()) ? nullptr
                                                      : reinterpret_cast<ConfigOption *>((char *) owner + it->second);
        }

        const ConfigOption *optptr(const std::string &name, const T *owner) const
        {
            const auto it = m_map_name_to_offset.find(name);
            return (it == m_map_name_to_offset.end())
                       ? nullptr
                       : reinterpret_cast<const ConfigOption *>((const char *) owner + it->second);
        }

        const std::vector<std::string> &keys() const { return m_keys; }
        const T &defaults() const { return *m_defaults; }

        // To be called during the StaticCache setup.
        // Collect option keys from m_map_name_to_offset,
        // assign default values to m_defaults.
        void finalize(T *defaults, const ConfigDef *defs)
        {
            assert(defs != nullptr);
            m_defaults = defaults;
            m_keys.clear();
            m_keys.reserve(m_map_name_to_offset.size());
            for (const auto &kvp : defs->options)
            {
                // Find the option given the option name kvp.first by an offset from (char*)m_defaults.
                ConfigOption *opt = this->optptr(kvp.first, m_defaults);
                if (opt == nullptr)
                    // This option is not defined by the ConfigBase of type T.
                    continue;
                m_keys.emplace_back(kvp.first);
                const ConfigOptionDef *def = defs->get(kvp.first);
                assert(def != nullptr);
                if (def->default_value)
                    opt->set(def->default_value.get());
            }
        }

    private:
        T *m_defaults;
        std::vector<std::string> m_keys;
    };
};

#define STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME)                                                                                     \
public:                                                                                                                                \
    /* Overrides ConfigBase::optptr(). Find ando/or create a ConfigOption instance for a given name. */                                \
    const ConfigOption *optptr(const t_config_option_key &opt_key) const override                                                      \
    {                                                                                                                                  \
        return s_cache_##CLASS_NAME.optptr(opt_key, this);                                                                             \
    }                                                                                                                                  \
    /* Overrides ConfigBase::optptr(). Find ando/or create a ConfigOption instance for a given name. */                                \
    ConfigOption *optptr(const t_config_option_key &opt_key, bool create = false) override                                             \
    {                                                                                                                                  \
        return s_cache_##CLASS_NAME.optptr(opt_key, this);                                                                             \
    }                                                                                                                                  \
    /* Overrides ConfigBase::keys(). Collect names of all configuration values maintained by this configuration store. */              \
    t_config_option_keys keys() const override                                                                                         \
    {                                                                                                                                  \
        return s_cache_##CLASS_NAME.keys();                                                                                            \
    }                                                                                                                                  \
    const t_config_option_keys &keys_ref() const override                                                                              \
    {                                                                                                                                  \
        return s_cache_##CLASS_NAME.keys();                                                                                            \
    }                                                                                                                                  \
    static const CLASS_NAME &defaults()                                                                                                \
    {                                                                                                                                  \
        assert(s_cache_##CLASS_NAME.initialized());                                                                                    \
        return s_cache_##CLASS_NAME.defaults();                                                                                        \
    }                                                                                                                                  \
                                                                                                                                       \
private:                                                                                                                               \
    friend int print_config_static_initializer();                                                                                      \
    static void initialize_cache()                                                                                                     \
    {                                                                                                                                  \
        assert(!s_cache_##CLASS_NAME.initialized());                                                                                   \
        if (!s_cache_##CLASS_NAME.initialized())                                                                                       \
        {                                                                                                                              \
            CLASS_NAME *inst = new CLASS_NAME(1);                                                                                      \
            inst->initialize(s_cache_##CLASS_NAME, (const char *) inst);                                                               \
            s_cache_##CLASS_NAME.finalize(inst, inst->def());                                                                          \
        }                                                                                                                              \
    }                                                                                                                                  \
    /* Cache object holding a key/option map, a list of option keys and a copy of this static config initialized with the defaults. */ \
    static StaticPrintConfig::StaticCache<CLASS_NAME> s_cache_##CLASS_NAME;

#define STATIC_PRINT_CONFIG_CACHE(CLASS_NAME)                                                                    \
    STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME)                                                                   \
public:                                                                                                          \
    /* Public default constructor will initialize the key/option cache and the default object copy if needed. */ \
    CLASS_NAME()                                                                                                 \
    {                                                                                                            \
        assert(s_cache_##CLASS_NAME.initialized());                                                              \
        *this = s_cache_##CLASS_NAME.defaults();                                                                 \
    }                                                                                                            \
                                                                                                                 \
protected:                                                                                                       \
    /* Protected constructor to be called when compounded. */                                                    \
    CLASS_NAME(int) {}

#define STATIC_PRINT_CONFIG_CACHE_DERIVED(CLASS_NAME)                                                                                         \
    STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME)                                                                                                \
public:                                                                                                                                       \
    /* Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here. */ \
    const ConfigDef *def() const override                                                                                                     \
    {                                                                                                                                         \
        return &print_config_def;                                                                                                             \
    }                                                                                                                                         \
    /* Handle legacy and obsoleted config keys */                                                                                             \
    void handle_legacy(t_config_option_key &opt_key, std::string &value) const override                                                       \
    {                                                                                                                                         \
        PrintConfigDef::handle_legacy(opt_key, value);                                                                                        \
    }

#define PRINT_CONFIG_CLASS_ELEMENT_DEFINITION(r, data, elem) BOOST_PP_TUPLE_ELEM(0, elem) BOOST_PP_TUPLE_ELEM(1, elem);
#define PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION2(KEY) cache.opt_add(BOOST_PP_STRINGIZE(KEY), base_ptr, this->KEY);
#define PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION(r, data, elem) \
    PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION2(BOOST_PP_TUPLE_ELEM(1, elem))
#define PRINT_CONFIG_CLASS_ELEMENT_HASH(r, data, elem) boost::hash_combine(seed, BOOST_PP_TUPLE_ELEM(1, elem).hash());
#define PRINT_CONFIG_CLASS_ELEMENT_EQUAL(r, data, elem)                      \
    if (!(BOOST_PP_TUPLE_ELEM(1, elem) == rhs.BOOST_PP_TUPLE_ELEM(1, elem))) \
        return false;
#define PRINT_CONFIG_CLASS_ELEMENT_LOWER(r, data, elem)                      \
    if (BOOST_PP_TUPLE_ELEM(1, elem) < rhs.BOOST_PP_TUPLE_ELEM(1, elem))     \
        return true;                                                         \
    if (!(BOOST_PP_TUPLE_ELEM(1, elem) == rhs.BOOST_PP_TUPLE_ELEM(1, elem))) \
        return false;

#define PRINT_CONFIG_CLASS_DEFINE(CLASS_NAME, PARAMETER_DEFINITION_SEQ)                                   \
    class CLASS_NAME : public StaticPrintConfig                                                           \
    {                                                                                                     \
        STATIC_PRINT_CONFIG_CACHE(CLASS_NAME)                                                             \
    public:                                                                                               \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_DEFINITION, _, PARAMETER_DEFINITION_SEQ)         \
        size_t hash() const throw()                                                                       \
        {                                                                                                 \
            size_t seed = 0;                                                                              \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_HASH, _, PARAMETER_DEFINITION_SEQ)           \
            return seed;                                                                                  \
        }                                                                                                 \
        bool operator==(const CLASS_NAME &rhs) const throw()                                              \
        {                                                                                                 \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_EQUAL, _, PARAMETER_DEFINITION_SEQ)          \
            return true;                                                                                  \
        }                                                                                                 \
        bool operator!=(const CLASS_NAME &rhs) const throw() { return !(*this == rhs); }                  \
        bool operator<(const CLASS_NAME &rhs) const throw()                                               \
        {                                                                                                 \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_LOWER, _, PARAMETER_DEFINITION_SEQ)          \
            return false;                                                                                 \
        }                                                                                                 \
                                                                                                          \
    protected:                                                                                            \
        void initialize(StaticCacheBase &cache, const char *base_ptr)                                     \
        {                                                                                                 \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION, _, PARAMETER_DEFINITION_SEQ) \
        }                                                                                                 \
    };

#define PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM(r, data, i, elem) BOOST_PP_COMMA_IF(i) public elem
#define PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST(CLASSES_PARENTS_TUPLE) \
    BOOST_PP_SEQ_FOR_EACH_I(PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM(r, VALUE, i, elem) BOOST_PP_COMMA_IF(i) elem(VALUE)
#define PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, VALUE)    \
    BOOST_PP_SEQ_FOR_EACH_I(PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM, VALUE, \
                            BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM(r, data, elem) this->elem::initialize(cache, base_ptr);
#define PRINT_CONFIG_CLASS_DERIVED_INITCACHE(CLASSES_PARENTS_TUPLE) \
    BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_HASH(r, data, elem) \
    boost::hash_combine(seed, static_cast<const elem *>(this)->hash());
#define PRINT_CONFIG_CLASS_DERIVED_EQUAL(r, data, elem)                        \
    if (!(*static_cast<const elem *>(this) == static_cast<const elem &>(rhs))) \
        return false;

// Generic version, with or without new parameters. Don't use this directly.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE1(CLASS_NAME, CLASSES_PARENTS_TUPLE, PARAMETER_DEFINITION,                  \
                                           PARAMETER_REGISTRATION, PARAMETER_HASHES, PARAMETER_EQUALS)               \
    class CLASS_NAME : PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST(CLASSES_PARENTS_TUPLE)                                  \
    {                                                                                                                \
        STATIC_PRINT_CONFIG_CACHE_DERIVED(CLASS_NAME)                                                                \
        CLASS_NAME() : PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, 0)                              \
        {                                                                                                            \
            assert(s_cache_##CLASS_NAME.initialized());                                                              \
            *this = s_cache_##CLASS_NAME.defaults();                                                                 \
        }                                                                                                            \
                                                                                                                     \
    public:                                                                                                          \
        PARAMETER_DEFINITION                                                                                         \
        size_t hash() const throw()                                                                                  \
        {                                                                                                            \
            size_t seed = 0;                                                                                         \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_HASH, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))  \
            PARAMETER_HASHES                                                                                         \
            return seed;                                                                                             \
        }                                                                                                            \
        bool operator==(const CLASS_NAME &rhs) const throw()                                                         \
        {                                                                                                            \
            BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_EQUAL, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE)) \
            PARAMETER_EQUALS                                                                                         \
            return true;                                                                                             \
        }                                                                                                            \
        bool operator!=(const CLASS_NAME &rhs) const throw() { return !(*this == rhs); }                             \
                                                                                                                     \
    protected:                                                                                                       \
        CLASS_NAME(int) : PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, 1) {}                        \
        void initialize(StaticCacheBase &cache, const char *base_ptr)                                                \
        {                                                                                                            \
            PRINT_CONFIG_CLASS_DERIVED_INITCACHE(CLASSES_PARENTS_TUPLE)                                              \
            PARAMETER_REGISTRATION                                                                                   \
        }                                                                                                            \
    };
// Variant without adding new parameters.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE0(CLASS_NAME, CLASSES_PARENTS_TUPLE)                                 \
    PRINT_CONFIG_CLASS_DERIVED_DEFINE1(CLASS_NAME, CLASSES_PARENTS_TUPLE, BOOST_PP_EMPTY(), BOOST_PP_EMPTY(), \
                                       BOOST_PP_EMPTY(), BOOST_PP_EMPTY())
// Variant with adding new parameters.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE(CLASS_NAME, CLASSES_PARENTS_TUPLE, PARAMETER_DEFINITION_SEQ) \
    PRINT_CONFIG_CLASS_DERIVED_DEFINE1(                                                                \
        CLASS_NAME, CLASSES_PARENTS_TUPLE,                                                             \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_DEFINITION, _, PARAMETER_DEFINITION_SEQ),     \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION, _, PARAMETER_DEFINITION_SEQ), \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_HASH, _, PARAMETER_DEFINITION_SEQ),           \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_EQUAL, _, PARAMETER_DEFINITION_SEQ))

PRINT_CONFIG_CLASS_DEFINE(
    PrintObjectConfig,

    ((ConfigOptionFloat, brim_separation))((ConfigOptionEnum<BrimType>, brim_type))((ConfigOptionFloat, brim_width))(
        (ConfigOptionFloat, brim_ears_max_angle))((ConfigOptionFloat, brim_ears_detection_length))(
        (ConfigOptionEnum<ColorMixingBaseExtruder>, color_mixing_base_extruder))((ConfigOptionInt,
                                                                                  color_mixing_base_layers))(
        (ConfigOptionBool, dont_support_bridges))((ConfigOptionFloat, elefant_foot_compensation))(
        (ConfigOptionBool, extrusion_width_percent_of_nozzle))((ConfigOptionFloatOrPercent, extrusion_width))
    // Accelerations, the first-layer speed ceilings, the speed and flow caps, the seam gap, the
    // infill-first order, the two resolutions, the first-layer width and the travel routers are
    // chosen per extrusion path, travel, island or slice from the owning object's config; the
    // filament ceilings and the filament seam gap override apply on top. The skirt, brim and wipe
    // tower take the project's values; a travel between objects is routed by its destination.
    ((ConfigOptionBool, avoid_crossing_perimeters))((ConfigOptionFloatOrPercent, avoid_crossing_perimeters_max_detour))(
        (ConfigOptionBool, only_retract_when_crossing_perimeters))((ConfigOptionBool, avoid_crossing_curled_overhangs))(
        (ConfigOptionFloatOrPercent, first_layer_extrusion_width))((ConfigOptionFloat, resolution))(
        (ConfigOptionFloat, gcode_resolution))((ConfigOptionBool, infill_first))(
        (ConfigOptionFloatOrPercent, external_seam_gap_distance))((ConfigOptionFloatOrPercent, seam_gap_distance))((
        ConfigOptionBool, auto_speed))((ConfigOptionFloat, max_print_speed))((ConfigOptionFloat, max_volumetric_speed))(
        (ConfigOptionFloat, max_volumetric_flow))((ConfigOptionFloat, bridge_acceleration))(
        (ConfigOptionFloat, default_acceleration))((ConfigOptionFloat, external_perimeter_acceleration))(
        (ConfigOptionFloat, first_layer_acceleration))((ConfigOptionFloat, first_layer_acceleration_over_raft))(
        (ConfigOptionFloatOrPercent, first_layer_speed_over_raft))((ConfigOptionFloatOrPercent, first_layer_speed))(
        (ConfigOptionFloatOrPercent, first_layer_infill_speed))((ConfigOptionFloat, infill_acceleration))(
        (ConfigOptionFloat, overhang_external_perimeter_acceleration))(
        (ConfigOptionFloat, overhang_perimeter_acceleration))((ConfigOptionFloat, perimeter_acceleration))(
        (ConfigOptionFloat, solid_infill_acceleration))((ConfigOptionFloat, top_solid_infill_acceleration))
    // Force the generation of solid shells between adjacent materials/volumes.
    ((ConfigOptionBool, interface_shells))((ConfigOptionFloat, layer_height))((ConfigOptionFloat,
                                                                               mmu_segmented_region_max_width))(
        (ConfigOptionFloat, mmu_segmented_region_interlocking_depth))((ConfigOptionFloat, raft_contact_distance))(
        (ConfigOptionFloat, raft_expansion))((ConfigOptionPercent, raft_first_layer_density))(
        (ConfigOptionFloat, raft_first_layer_expansion))((ConfigOptionInt, raft_layers))(
        (ConfigOptionEnum<SeamPosition>, seam_position))((ConfigOptionBool, staggered_inner_seams))(
        (ConfigOptionFloat, slice_closing_radius))((ConfigOptionEnum<SlicingMode>, slicing_mode))(
        (ConfigOptionEnum<PerimeterGeneratorType>, perimeter_generator))((ConfigOptionFloatOrPercent,
                                                                          wall_transition_length))(
        (ConfigOptionFloatOrPercent, wall_transition_filter_deviation))((ConfigOptionFloat, wall_transition_angle))(
        (ConfigOptionInt, wall_distribution_count))((ConfigOptionFloatOrPercent, min_feature_size))(
        (ConfigOptionFloatOrPercent, min_bead_width))((ConfigOptionFloatOrPercent, min_wall_length))((ConfigOptionBool,
                                                                                                      support_material))
    // Automatic supports (generated based fdm support point generator).
    ((ConfigOptionBool, support_material_auto))
    // Direction of the support pattern (in XY plane).`
    ((ConfigOptionFloat, support_material_angle))((ConfigOptionBool, support_material_buildplate_only))(
        (ConfigOptionEnum<SupportTopContactGap>,
         support_material_contact_distance))((ConfigOptionFloat, support_material_contact_distance_custom))((
        ConfigOptionPercent, support_material_top_contact_extrusion_width))((ConfigOptionEnum<SupportBottomContactGap>,
                                                                             support_material_bottom_contact_distance))(
        (ConfigOptionPercent, support_material_bottom_contact_extrusion_width))((ConfigOptionInt,
                                                                                 support_material_enforce_layers))(
        (ConfigOptionInt, support_material_extruder))((ConfigOptionFloatOrPercent, support_material_extrusion_width))(
        (ConfigOptionFloatOrPercent,
         support_material_interface_extrusion_width))((ConfigOptionBool, support_material_interface_contact_loops))(
        (ConfigOptionInt, support_material_interface_extruder))((ConfigOptionInt, support_material_interface_layers))(
        (ConfigOptionInt, support_material_bottom_interface_layers))
    // Spacing between interface lines (the hatching distance). Set zero to get a solid interface.
    ((ConfigOptionFloat, support_material_interface_spacing))(
        (ConfigOptionFloatOrPercent, support_material_interface_speed))((ConfigOptionEnum<SupportMaterialPattern>,
                                                                         support_material_pattern))(
        (ConfigOptionBool, support_material_bridge_no_gap))((ConfigOptionEnum<SupportMaterialInterfacePattern>,
                                                             support_material_interface_pattern))
    // Morphological closing of support areas. Only used for "sung" supports.
    ((ConfigOptionFloat, support_material_closing_radius))((ConfigOptionFloat, support_material_min_area))
    // Spacing between support material lines (the hatching distance).
    ((ConfigOptionFloat, support_material_spacing))((ConfigOptionFloat, support_material_speed))(
        (ConfigOptionEnum<SupportMaterialStyle>, support_material_style))
    // Overhang angle threshold.
    ((ConfigOptionBool, support_alerts))((ConfigOptionInt, support_material_threshold))(
        (ConfigOptionBool, support_material_with_sheath))((ConfigOptionFloatOrPercent, support_material_xy_spacing))
    // Baobab supports
    ((ConfigOptionFloat, support_baobab_angle))((ConfigOptionFloat, support_baobab_angle_slow))(
        (ConfigOptionFloat, support_baobab_trunk_consolidation))((ConfigOptionPercent, support_baobab_canopy_density))(
        (ConfigOptionFloat, support_baobab_max_canopy_angle))((ConfigOptionBool, support_baobab_plant_on_model))(
        (ConfigOptionFloat, support_baobab_trunk_diameter))((ConfigOptionFloat, support_baobab_trunk_diameter_angle))(
        (ConfigOptionFloat, support_baobab_trunk_distance))((ConfigOptionFloat, support_baobab_min_opening))
    // Tree supports
    ((ConfigOptionFloat, support_tree_angle))((ConfigOptionFloat, support_tree_angle_slow))(
        (ConfigOptionFloat, support_tree_branch_diameter))((ConfigOptionFloat, support_tree_branch_diameter_angle))(
        (ConfigOptionFloat, support_tree_branch_diameter_double_wall))((ConfigOptionPercent, support_tree_top_rate))(
        (ConfigOptionFloat, support_tree_branch_distance))((ConfigOptionFloat, support_tree_tip_diameter))(
        (ConfigOptionFloat, support_tree_min_opening))
    // The rest
    ((ConfigOptionFloat, xy_size_compensation))((ConfigOptionBool, wipe_into_objects))

        ((ConfigOptionBool, interlocking_beam))((ConfigOptionFloat, interlocking_beam_width))(
            (ConfigOptionFloat, interlocking_orientation))((ConfigOptionInt, interlocking_beam_layer_count))(
            (ConfigOptionInt, interlocking_depth))((ConfigOptionInt, interlocking_boundary_avoidance)))

PRINT_CONFIG_CLASS_DEFINE(
    PrintRegionConfig,

    ((ConfigOptionBool, automatic_infill_combination))(
        (ConfigOptionFloatOrPercent, automatic_infill_combination_max_layer_height))((ConfigOptionFloat, bridge_angle))(
        (ConfigOptionFloatOrPercent, bridge_extrusion_width))((ConfigOptionInt, bottom_solid_layers))(
        (ConfigOptionFloat, bottom_solid_min_thickness))((ConfigOptionFloat, bridge_flow_ratio))(
        (ConfigOptionFloat, bridge_speed))((ConfigOptionFloatOrPercent, overhang_external_perimeter_speed))(
        (ConfigOptionFloatOrPercent,
         overhang_perimeter_speed))((ConfigOptionEnum<EnsureVerticalShellThickness>,
                                     ensure_vertical_shell_thickness))((ConfigOptionFloatOrPercent, over_bridge_speed))(
        (ConfigOptionEnum<InfillPattern>, top_fill_pattern))((ConfigOptionEnum<InfillPattern>, bottom_fill_pattern))(
        (ConfigOptionFloatOrPercent, external_perimeter_extrusion_width))((ConfigOptionFloatOrPercent,
                                                                           external_perimeter_speed))(
        (ConfigOptionBool, enable_dynamic_overhang_speeds))((ConfigOptionFloatOrPercent, overhang_speed_0))(
        (ConfigOptionFloatOrPercent, overhang_speed_1))((ConfigOptionFloatOrPercent, overhang_speed_2))(
        (ConfigOptionFloatOrPercent, overhang_speed_3))((ConfigOptionFloatOrPercent, external_overhang_speed_0))(
        (ConfigOptionFloatOrPercent, external_overhang_speed_1))((ConfigOptionFloatOrPercent,
                                                                  external_overhang_speed_2))(
        (ConfigOptionFloatOrPercent, external_overhang_speed_3))((ConfigOptionBool, external_perimeters_first))(
        (ConfigOptionBool, extra_perimeters))((ConfigOptionBool, extra_perimeters_on_overhangs))(
        (ConfigOptionFloat, fill_angle))((ConfigOptionPercent, fill_density))(
        (ConfigOptionEnum<InfillPattern>, fill_pattern))((ConfigOptionEnum<FuzzySkinType>, fuzzy_skin))(
        (ConfigOptionFloat, fuzzy_skin_thickness))((ConfigOptionFloat, fuzzy_skin_point_dist))(
        (ConfigOptionBool, fuzzy_skin_first_layer))((ConfigOptionEnum<FuzzySkinNoiseType>, fuzzy_skin_noise_type))(
        (ConfigOptionEnum<FuzzySkinMode>, fuzzy_skin_mode))((ConfigOptionFloat, fuzzy_skin_scale))(
        (ConfigOptionInt, fuzzy_skin_octaves))((ConfigOptionFloat, fuzzy_skin_persistence))(
        (ConfigOptionEnum<FuzzySkinPointPlacement>,
         fuzzy_skin_point_placement))((ConfigOptionEnum<FuzzySkinPaintedPerimeters>, fuzzy_skin_painted_perimeters))(
        (ConfigOptionBool, fuzzy_skin_on_top))((ConfigOptionEnum<FuzzySkinVisibilityDetection>,
                                                fuzzy_skin_visibility_detection))(
        (ConfigOptionEnum<PerimeterCompression>, perimeter_compression))((ConfigOptionPercent, max_perimeter_width))(
        (ConfigOptionEnum<ThinWallPrecision>, thin_wall_precision))((ConfigOptionFloatOrPercent, infill_anchor))(
        (ConfigOptionFloatOrPercent, infill_anchor_max))((ConfigOptionInt, infill_extruder))(
        (ConfigOptionFloatOrPercent, infill_extrusion_width))((ConfigOptionInt, infill_every_layers))(
        (ConfigOptionFloatOrPercent, infill_overlap))((ConfigOptionFloatOrPercent, external_perimeter_overlap))(
        (ConfigOptionFloatOrPercent, perimeter_perimeter_overlap))((ConfigOptionFloatOrPercent, bridge_infill_overlap))(
        (ConfigOptionFloatOrPercent, bridge_infill_perimeter_overlap))((ConfigOptionFloat, infill_speed))(
        (ConfigOptionBool, interlock_perimeters_enabled))((ConfigOptionInt, interlock_perimeter_count))(
        (ConfigOptionInt, interlock_regular_perimeters))((ConfigOptionInt, interlock_solid_layers_top))(
        (ConfigOptionInt, interlock_solid_layers_bottom))((ConfigOptionFloatOrPercent, interlock_perimeter_overlap))(
        (ConfigOptionInt, interlocking_perimeter_extruder))((ConfigOptionEnum<InterlockFlowDetection>,
                                                             interlock_flow_detection))
    // Serpentine fill
    ((ConfigOptionBool, serpentine_enabled))((ConfigOptionFloatOrPercent, serpentine_extrusion_width))(
        (ConfigOptionFloatOrPercent, serpentine_overlap))((ConfigOptionPercent, serpentine_max_bead))(
        (ConfigOptionBool, serpentine_relaxed))((ConfigOptionFloat, serpentine_spacing))(
        (ConfigOptionBool, serpentine_outer_loop))((ConfigOptionBool, serpentine_limit_depth))(
        (ConfigOptionFloat, serpentine_depth))((ConfigOptionBool, serpentine_solid_surfaces))(
        (ConfigOptionEnum<SerpentineRidges>, serpentine_ridges))((ConfigOptionEnum<SerpentineAimType>, serpentine_aim))
    // Ironing options
    ((ConfigOptionBool, ironing))((ConfigOptionEnum<IroningType>, ironing_type))(
        (ConfigOptionPercent, ironing_flowrate))((ConfigOptionFloat, ironing_spacing))((ConfigOptionFloat,
                                                                                        ironing_speed))
    // Detect bridging perimeters
    ((ConfigOptionBool, overhangs))((ConfigOptionInt, perimeter_extruder))(
        (ConfigOptionFloatOrPercent, perimeter_extrusion_width))((ConfigOptionFloat, perimeter_speed))
    // Total number of perimeters.
    ((ConfigOptionInt, perimeters))((ConfigOptionPercent, print_flow_ratio))(
        (ConfigOptionFloat, small_perimeter_diameter))((ConfigOptionFloatOrPercent, small_perimeter_speed))(
        (ConfigOptionFloat, solid_infill_below_area))((ConfigOptionInt, solid_infill_extruder))(
        (ConfigOptionFloatOrPercent, solid_infill_extrusion_width))((ConfigOptionInt, solid_infill_every_layers))(
        (ConfigOptionEnum<InfillPattern>, solid_fill_pattern))((ConfigOptionFloatOrPercent, solid_infill_speed))(
        (ConfigOptionFloatOrPercent, top_infill_extrusion_width))((ConfigOptionInt, top_solid_layers))(
        (ConfigOptionFloat, top_solid_min_thickness))((ConfigOptionPercent, top_surface_flow_reduction))(
        (ConfigOptionEnum<TopSurfaceVisibilityDetection>, top_surface_visibility_detection))(
        (ConfigOptionBool, merge_top_solid_infills))((ConfigOptionBool, narrow_to_athena))(
        (ConfigOptionFloat, narrow_to_athena_threshold))((ConfigOptionBool, narrow_to_athena_top_bottom))(
        (ConfigOptionFloatOrPercent, top_solid_infill_speed))((ConfigOptionBool, wipe_into_infill))
    // Single perimeter.
    ((ConfigOptionEnum<TopOnePerimeterType>, top_one_perimeter_type))((ConfigOptionBool,
                                                                       only_one_perimeter_first_layer))

    // Seam type (Regular, Nip/Tuck, Nip, Tuck)
    ((ConfigOptionEnum<SeamNotchType>, seam_type))((ConfigOptionFloat, seam_notch_width))((ConfigOptionFloat,
                                                                                           seam_notch_angle))

        ((ConfigOptionEnum<ScarfSeamPlacement>, scarf_seam_placement))((ConfigOptionBool, scarf_seam_only_on_smooth))(
            (ConfigOptionPercent, scarf_seam_start_height))((ConfigOptionBool, scarf_seam_entire_loop))(
            (ConfigOptionFloat, scarf_seam_length))((ConfigOptionFloat, scarf_seam_max_segment_length))(
            (ConfigOptionBool, scarf_seam_on_inner_perimeters)))

PRINT_CONFIG_CLASS_DEFINE(
    MachineEnvelopeConfig,

    // Allowing the machine limits to be completely ignored or used just for time estimator.
    ((ConfigOptionEnum<MachineLimitsUsage>, machine_limits_usage))
    // M201 X... Y... Z... E... [mm/sec^2]
    ((ConfigOptionFloats, machine_max_acceleration_x))((ConfigOptionFloats, machine_max_acceleration_y))(
        (ConfigOptionFloats, machine_max_acceleration_z))((ConfigOptionFloats, machine_max_acceleration_e))
    // M203 X... Y... Z... E... [mm/sec]
    ((ConfigOptionFloats, machine_max_feedrate_x))((ConfigOptionFloats, machine_max_feedrate_y))(
        (ConfigOptionFloats, machine_max_feedrate_z))((ConfigOptionFloats, machine_max_feedrate_e))

    // M204 P... R... T...[mm/sec^2]
    ((ConfigOptionFloats, machine_max_acceleration_extruding))((
        ConfigOptionFloats, machine_max_acceleration_retracting))((ConfigOptionFloats, machine_max_acceleration_travel))

    // M205 X... Y... Z... E... [mm/sec]
    ((ConfigOptionFloats, machine_max_jerk_x))((ConfigOptionFloats, machine_max_jerk_y))(
        (ConfigOptionFloats, machine_max_jerk_z))((ConfigOptionFloats, machine_max_jerk_e))
    // M205 T... [mm/sec]
    ((ConfigOptionFloats, machine_min_travel_rate))
    // M205 J... [mm]
    ((ConfigOptionFloats, machine_max_junction_deviation))
    // M205 S... [mm/sec]
    ((ConfigOptionFloats, machine_min_extruding_rate))
    // Each field holds a single M-code line from the user's config.g
    ((ConfigOptionString, machine_rrf_m566)) // Jerk limits + P parameter
    ((ConfigOptionString, machine_rrf_m201)) // Max acceleration per axis
    ((ConfigOptionString, machine_rrf_m203)) // Max feedrate per axis
    ((ConfigOptionString, machine_rrf_m204)) // Print/Travel acceleration (optional)
    ((ConfigOptionString, machine_rrf_m207)) // Firmware retraction settings (optional)
    // Klipper printer.cfg fields
    ((ConfigOptionFloat, machine_klipper_max_velocity))           // [printer] max_velocity (mm/s)
    ((ConfigOptionFloat, machine_klipper_max_accel))              // [printer] max_accel (mm/s^2)
    ((ConfigOptionFloat, machine_klipper_square_corner_velocity)) // [printer] square_corner_velocity (mm/s)
    ((ConfigOptionFloat, machine_klipper_minimum_cruise_ratio))   // [printer] minimum_cruise_ratio (0-1)
    ((ConfigOptionPercent, machine_time_compensation)))

PRINT_CONFIG_CLASS_DEFINE(
    GCodeConfig,

    ((ConfigOptionBool, autoemit_temperature_commands))((ConfigOptionInt, bed_temperature_extruder))(
        (ConfigOptionString, before_layer_gcode))((ConfigOptionString, between_objects_gcode))(
        (ConfigOptionBool, binary_gcode))((ConfigOptionFloats, deretract_speed))((ConfigOptionString, end_gcode))(
        (ConfigOptionStrings, end_filament_gcode))((ConfigOptionString, extrusion_axis))(
        (ConfigOptionFloats, extrusion_multiplier))((ConfigOptionFloats, filament_diameter))(
        (ConfigOptionFloats, filament_density))((ConfigOptionStrings, filament_type))(
        (ConfigOptionBools, filament_soluble))((ConfigOptionBools, filament_abrasive))(
        (ConfigOptionBools, filament_enable_pressure_advance))((ConfigOptionFloats, filament_pressure_advance))(
        (ConfigOptionBools, filament_enable_pressure_advance_high_flow))(
        (ConfigOptionFloats, filament_pressure_advance_high_flow))((ConfigOptionFloats, filament_cost))(
        (ConfigOptionFloats, filament_spool_weight))((ConfigOptionFloats, filament_max_volumetric_speed))(
        (ConfigOptionFloats, filament_max_volumetric_flow))((ConfigOptionFloats, filament_max_print_speed))(
        (ConfigOptionFloats, filament_infill_max_speed))((ConfigOptionFloats, filament_infill_max_crossing_speed))(
        (ConfigOptionFloats, filament_max_volumetric_flow_high_flow))((ConfigOptionFloats,
                                                                       filament_max_print_speed_high_flow))(
        (ConfigOptionFloats, filament_infill_max_speed_high_flow))((ConfigOptionFloats,
                                                                    filament_infill_max_crossing_speed_high_flow))(
        (ConfigOptionFloats, filament_loading_speed))((ConfigOptionFloats, filament_loading_speed_start))(
        (ConfigOptionFloats, filament_load_time))((ConfigOptionFloats, filament_unloading_speed))(
        (ConfigOptionFloats, filament_unloading_speed_start))((ConfigOptionFloats, filament_toolchange_delay))(
        (ConfigOptionFloats, filament_unload_time))((ConfigOptionInts, filament_cooling_moves))(
        (ConfigOptionFloats, filament_cooling_initial_speed))((ConfigOptionFloats,
                                                               filament_minimal_purge_on_wipe_tower))(
        (ConfigOptionFloats, filament_cooling_final_speed))((ConfigOptionPercents, filament_purge_multiplier))(
        (ConfigOptionStrings, filament_ramming_parameters))((ConfigOptionBools, filament_multitool_ramming))(
        (ConfigOptionFloats, filament_multitool_ramming_volume))((ConfigOptionFloats, filament_multitool_ramming_flow))(
        (ConfigOptionFloats, filament_stamping_loading_speed))((ConfigOptionFloats, filament_stamping_distance))(
        (ConfigOptionFloatsOrPercentsNullable,
         filament_external_seam_gap_distance))((ConfigOptionFloatsOrPercentsNullable, filament_seam_gap_distance))(
        (ConfigOptionPercents, filament_shrinkage_compensation_x))((ConfigOptionPercents,
                                                                    filament_shrinkage_compensation_y))(
        (ConfigOptionPercents, filament_shrinkage_compensation_z))((ConfigOptionBool, gcode_comments))(
        (ConfigOptionEnum<GCodeFlavor>, gcode_flavor))((ConfigOptionEnum<LabelObjectsStyle>, gcode_label_objects))
    // Triples of strings: "search pattern", "replace with pattern", "attribs"
    // where "attribs" are one of:
    //      r - regular expression
    //      i - case insensitive
    //      w - whole word
    ((ConfigOptionStrings, gcode_substitutions))((ConfigOptionString, layer_gcode))(
        (ConfigOptionFloat, max_volumetric_extrusion_rate_slope_positive))(
        (ConfigOptionFloat, max_volumetric_extrusion_rate_slope_negative))((ConfigOptionBools, travel_ramping_lift))(
        (ConfigOptionFloats, travel_max_lift))((ConfigOptionFloats, travel_slope))(
        (ConfigOptionBools, travel_lift_before_obstacle))((ConfigOptionBools, nozzle_high_flow))((ConfigOptionPercents,
                                                                                                  retract_before_wipe))(
        (ConfigOptionBools, wipe_extend))((ConfigOptionFloats, wipe_length))((ConfigOptionFloats, retract_length))(
        (ConfigOptionFloats, retract_length_toolchange))((ConfigOptionFloats, retract_lift))(
        (ConfigOptionFloats, retract_lift_above))((ConfigOptionFloats, retract_lift_below))(
        (ConfigOptionFloats, retract_restart_extra))((ConfigOptionFloats, retract_restart_extra_toolchange))(
        (ConfigOptionFloats, retract_speed))((ConfigOptionString, custom_parameters_printer))(
        (ConfigOptionString, start_gcode))((ConfigOptionStrings, start_filament_gcode))(
        (ConfigOptionStrings, custom_parameters_filament))((ConfigOptionBool, single_extruder_multi_material))(
        (ConfigOptionBool, single_extruder_multi_material_priming))((ConfigOptionBool, wipe_tower_no_sparse_layers))(
        (ConfigOptionString, toolchange_gcode))((ConfigOptionFloat, travel_speed))((ConfigOptionFloat, travel_speed_z))(
        (ConfigOptionBool, use_firmware_retraction))((ConfigOptionBool, use_relative_e_distances))(
        (ConfigOptionBool, use_volumetric_e))((ConfigOptionBool, variable_layer_height))(
        (ConfigOptionFloat, cooling_tube_retraction))((ConfigOptionFloat, cooling_tube_length))(
        (ConfigOptionBool, high_current_on_filament_swap))((ConfigOptionFloat, parking_pos_retraction))(
        (ConfigOptionBool, remaining_times))((ConfigOptionBool, silent_mode))((ConfigOptionFloat, extra_loading_move))(
        (ConfigOptionFloat, multimaterial_purging))((ConfigOptionString, color_change_gcode))(
        (ConfigOptionString, pause_print_gcode))((ConfigOptionString, template_custom_gcode)))

static inline std::string get_extrusion_axis(const GCodeConfig &cfg)
{
    return ((cfg.gcode_flavor.value == gcfMach3) || (cfg.gcode_flavor.value == gcfMachinekit)) ? "A"
           : (cfg.gcode_flavor.value == gcfNoExtrusion) ? ""
                                                        : cfg.extrusion_axis.value;
}

PRINT_CONFIG_CLASS_DERIVED_DEFINE(
    PrintConfig, (MachineEnvelopeConfig, GCodeConfig),

    ((ConfigOptionBool, automatic_extrusion_widths))((ConfigOptionPoints, bed_shape))(
        (ConfigOptionInts, bed_temperature))((ConfigOptionInts, bridge_fan_speed))((ConfigOptionBools,
                                                                                    enable_manual_fan_speeds))(
        (ConfigOptionInts, manual_fan_speed_external_perimeter))((ConfigOptionInts, manual_fan_speed_internal_infill))(
        (ConfigOptionInts, manual_fan_speed_interlocking_perimeter))((ConfigOptionInts, manual_fan_speed_ironing))(
        (ConfigOptionInts, manual_fan_speed_overhang_external_perimeter))(
        (ConfigOptionInts, manual_fan_speed_overhang_perimeter))((ConfigOptionInts, manual_fan_speed_perimeter))(
        (ConfigOptionInts, manual_fan_speed_serpentine))((ConfigOptionInts, manual_fan_speed_serpentine_overhang))(
        (ConfigOptionInts, manual_fan_speed_skirt))((ConfigOptionInts, manual_fan_speed_solid_infill))(
        (ConfigOptionInts, manual_fan_speed_support_interface))((ConfigOptionInts, manual_fan_speed_support_material))(
        (ConfigOptionInts, manual_fan_speed_top_solid_infill))((ConfigOptionBools, enable_dynamic_fan_speeds))(
        (ConfigOptionInts, overhang_fan_speed_0))((ConfigOptionInts, overhang_fan_speed_1))(
        (ConfigOptionInts, overhang_fan_speed_2))((ConfigOptionInts, overhang_fan_speed_3))(
        (ConfigOptionInts, chamber_temperature))((ConfigOptionInts, chamber_minimal_temperature))(
        (ConfigOptionBool, complete_objects))((ConfigOptionFloats, colorprint_heights))((ConfigOptionBools, cooling))(
        (ConfigOptionEnums<CoolingSlowdownLogicType>, cooling_slowdown_logic))(
        (ConfigOptionFloats, cooling_perimeter_transition_distance))((ConfigOptionInts, disable_fan_first_layers))(
        (ConfigOptionEnum<DraftShield>, draft_shield))((ConfigOptionFloat, duplicate_distance))(
        (ConfigOptionFloat, extruder_clearance_height))((ConfigOptionFloat, extruder_clearance_radius))(
        (ConfigOptionStrings, extruder_colour))((ConfigOptionPoints, extruder_offset))(
        (ConfigOptionEnums<ExtruderType>, extruder_type))((ConfigOptionBools, fan_always_on))(
        (ConfigOptionInts, fan_below_layer_time))((ConfigOptionInts, fan_lowest_speed))(
        (ConfigOptionInts, fan_spinup_time))((ConfigOptionEnums<FanSpinupResponseType>, fan_spinup_response_type))(
        (ConfigOptionBools, fan_spinup_bridge_infill))((ConfigOptionBools, fan_spinup_overhang_external_perimeter))(
        (ConfigOptionBools, fan_spinup_overhang_perimeter))((ConfigOptionBools, fan_spinup_serpentine_overhang))(
        (ConfigOptionStrings, filament_colour))((ConfigOptionFloats, filament_transmission_distance))(
        (ConfigOptionStrings, filament_notes))((ConfigOptionInts, first_layer_bed_temperature))(
        (ConfigOptionFloatOrPercent, first_layer_height))((ConfigOptionFloatOrPercent, first_layer_travel_speed))(
        (ConfigOptionInts, first_layer_temperature))((ConfigOptionBool, first_travel_combine_z))(
        (ConfigOptionIntsNullable, idle_temperature))((ConfigOptionInts, full_fan_speed_layer))(
        (ConfigOptionInts, max_fan_speed))((ConfigOptionFloats, max_layer_height))((ConfigOptionInts, min_fan_speed))(
        (ConfigOptionFloats, min_layer_height))((ConfigOptionFloat, max_print_height))(
        (ConfigOptionFloats, min_print_speed))((ConfigOptionFloat, min_skirt_length))((ConfigOptionString, notes))(
        (ConfigOptionString, custom_parameters_print))((ConfigOptionFloats, nozzle_diameter))(
        (ConfigOptionStrings, nozzles))((ConfigOptionStrings, nozzle))((ConfigOptionBools, nozzle_hardened))(
        (ConfigOptionInts, nozzle_temperature_max))((ConfigOptionPercents, nozzle_width_warning_min))(
        (ConfigOptionPercents, nozzle_width_warning_max))((ConfigOptionStrings, print_nozzles))(
        (ConfigOptionBool, ooze_prevention))((ConfigOptionString, output_filename_format))(
        (ConfigOptionStrings, post_process))((ConfigOptionBool, export_script_enabled))(
        (ConfigOptionString, export_script))((ConfigOptionBool, preprocessing_enabled_filament))(
        (ConfigOptionBool, preprocessing_enabled_print))((ConfigOptionBool, preprocessing_enabled_printer))(
        (ConfigOptionStrings, preprocessing_scripts_filament))((ConfigOptionStrings, preprocessing_scripts_print))(
        (ConfigOptionStrings, preprocessing_scripts_printer))((ConfigOptionBool, prefer_clockwise_movements))(
        (ConfigOptionString, printer_model))((ConfigOptionString, printer_notes))(
        (ConfigOptionFloats, retract_before_travel))((ConfigOptionBools, retract_layer_change))(
        (ConfigOptionFloat, skirt_distance))((ConfigOptionInt, skirt_height))((ConfigOptionInt, skirts))(
        (ConfigOptionInts, slowdown_below_layer_time))((ConfigOptionBools, dont_slow_down_outer_wall))(
        (ConfigOptionBool, spiral_vase))((ConfigOptionInt, standby_temperature_delta))((ConfigOptionInts, temperature))(
        (ConfigOptionString, thumbnails))((ConfigOptionEnum<GCodeThumbnailsFormat>, thumbnails_format))(
        (ConfigOptionFloat, travel_acceleration))((ConfigOptionFloat, travel_short_distance_acceleration))(
        (ConfigOptionBools, wipe))((ConfigOptionBool, wipe_tower))((ConfigOptionFloat, wipe_tower_acceleration))(
        (ConfigOptionFloat, wipe_tower_width))((ConfigOptionFloat, wipe_tower_brim_width))(
        (ConfigOptionFloat, wipe_tower_cone_angle))((ConfigOptionPercent, wipe_tower_extra_spacing))(
        (ConfigOptionPercent, wipe_tower_extra_flow))((ConfigOptionFloat, wipe_tower_bridging))((ConfigOptionInt,
                                                                                                 wipe_tower_extruder))(
        (ConfigOptionFloats, wiping_volumes_matrix))((ConfigOptionBool, wiping_volumes_use_custom_matrix))(
        (ConfigOptionFloat, z_offset))((ConfigOptionStrings, bed_types))((ConfigOptionString, bed_type))(
        (ConfigOptionFloat, bed_type_z_offset))((ConfigOptionFloat, time_cost))((ConfigOptionString, currency_symbol)))

PRINT_CONFIG_CLASS_DERIVED_DEFINE0(FullPrintConfig, (PrintObjectConfig, PrintRegionConfig, PrintConfig))

// Validate the FullPrintConfig. Returns an empty string on success, otherwise an error message is returned.
std::string validate(const FullPrintConfig &config);

#undef STATIC_PRINT_CONFIG_CACHE
#undef STATIC_PRINT_CONFIG_CACHE_BASE
#undef STATIC_PRINT_CONFIG_CACHE_DERIVED
#undef PRINT_CONFIG_CLASS_ELEMENT_DEFINITION
#undef PRINT_CONFIG_CLASS_ELEMENT_EQUAL
#undef PRINT_CONFIG_CLASS_ELEMENT_LOWER
#undef PRINT_CONFIG_CLASS_ELEMENT_HASH
#undef PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION
#undef PRINT_CONFIG_CLASS_ELEMENT_INITIALIZATION2
#undef PRINT_CONFIG_CLASS_DEFINE
#undef PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST
#undef PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE0
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE1
#undef PRINT_CONFIG_CLASS_DERIVED_HASH
#undef PRINT_CONFIG_CLASS_DERIVED_EQUAL
#undef PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM
#undef PRINT_CONFIG_CLASS_DERIVED_INITCACHE
#undef PRINT_CONFIG_CLASS_DERIVED_INITIALIZER
#undef PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM

class CLIActionsConfigDef : public ConfigDef
{
public:
    CLIActionsConfigDef();
};

class CLITransformConfigDef : public ConfigDef
{
public:
    CLITransformConfigDef();
};

class CLIMiscConfigDef : public ConfigDef
{
public:
    CLIMiscConfigDef();
};

class CLIInputConfigDef : public ConfigDef
{
public:
    CLIInputConfigDef();
};

typedef std::string t_custom_gcode_key;
// This map containes list of specific placeholders for each custom G-code, if any exist
const std::map<t_custom_gcode_key, t_config_option_keys> &custom_gcode_specific_placeholders();

// Next classes define placeholders used by DSKY::EditGCodeDialog.

class ReadOnlySlicingStatesConfigDef : public ConfigDef
{
public:
    ReadOnlySlicingStatesConfigDef();
};

class ReadWriteSlicingStatesConfigDef : public ConfigDef
{
public:
    ReadWriteSlicingStatesConfigDef();
};

class OtherSlicingStatesConfigDef : public ConfigDef
{
public:
    OtherSlicingStatesConfigDef();
};

class PrintStatisticsConfigDef : public ConfigDef
{
public:
    PrintStatisticsConfigDef();
};

class ObjectsInfoConfigDef : public ConfigDef
{
public:
    ObjectsInfoConfigDef();
};

class DimensionsConfigDef : public ConfigDef
{
public:
    DimensionsConfigDef();
};

class TimestampsConfigDef : public ConfigDef
{
public:
    TimestampsConfigDef();
};

class OtherPresetsConfigDef : public ConfigDef
{
public:
    OtherPresetsConfigDef();
};

// This classes defines all custom G-code specific placeholders.
class CustomGcodeSpecificConfigDef : public ConfigDef
{
public:
    CustomGcodeSpecificConfigDef();
};
extern const CustomGcodeSpecificConfigDef custom_gcode_specific_config_def;

// This class defines the command line options representing actions including options representing profiles sharing commands.
extern const CLIActionsConfigDef cli_actions_config_def;

// This class defines the command line options representing transforms.
extern const CLITransformConfigDef cli_transform_config_def;

// This class defines all command line options that are not actions or transforms.
extern const CLIMiscConfigDef cli_misc_config_def;

// This class defines the command line options representing commands for loading configuration from CLI
extern const CLIInputConfigDef cli_input_config_def;

bool is_XL_printer(const DynamicPrintConfig &cfg);
bool is_XL_printer(const PrintConfig &cfg);

Points get_bed_shape(const DynamicPrintConfig &cfg);
Points get_bed_shape(const PrintConfig &cfg);

// ModelConfig is a wrapper around DynamicPrintConfig with an addition of a timestamp.
// Each change of ModelConfig is tracked by assigning a new timestamp from a global counter.
// The counter is used for faster synchronization of the background slicing thread
// with the front end by skipping synchronization of equal config dictionaries.
// The global counter is also used for avoiding unnecessary serialization of config
// dictionaries when taking an Undo snapshot.
//
// The global counter is NOT thread safe, therefore it is recommended to use ModelConfig from
// the main thread only.
//
// As there is a global counter and it is being increased with each change to any ModelConfig,
// if two ModelConfig dictionaries differ, they should differ with their timestamp as well.
// Therefore copying the ModelConfig including its timestamp is safe as there is no harm
// in having multiple ModelConfig with equal timestamps as long as their dictionaries are equal.
//
// The timestamp is used by the Undo/Redo stack. As zero timestamp means invalid timestamp
// to the Undo/Redo stack (zero timestamp means the Undo/Redo stack needs to serialize and
// compare serialized data for differences), zero timestamp shall never be used.
// Timestamp==1 shall only be used for empty dictionaries.
class ModelConfig
{
public:
    // Following method clears the config and increases its timestamp, so the deleted
    // state is considered changed from perspective of the undo/redo stack.
    void reset()
    {
        m_data.clear();
        touch();
    }

    void assign_config(const ModelConfig &rhs)
    {
        if (m_timestamp != rhs.m_timestamp)
        {
            m_data = rhs.m_data;
            m_timestamp = rhs.m_timestamp;
        }
    }
    void assign_config(ModelConfig &&rhs)
    {
        if (m_timestamp != rhs.m_timestamp)
        {
            m_data = std::move(rhs.m_data);
            m_timestamp = rhs.m_timestamp;
            rhs.reset();
        }
    }

    // Modification of the ModelConfig is not thread safe due to the global timestamp counter!
    // Don't call modification methods from the back-end!
    // Assign methods don't assign if src==dst to not having to bump the timestamp in case they are equal.
    void assign_config(const DynamicPrintConfig &rhs)
    {
        if (m_data != rhs)
        {
            m_data = rhs;
            this->touch();
        }
    }
    void assign_config(DynamicPrintConfig &&rhs)
    {
        if (m_data != rhs)
        {
            m_data = std::move(rhs);
            this->touch();
        }
    }
    void apply(const ModelConfig &other, bool ignore_nonexistent = false)
    {
        this->apply(other.get(), ignore_nonexistent);
    }
    void apply(const ConfigBase &other, bool ignore_nonexistent = false)
    {
        m_data.apply_only(other, other.keys(), ignore_nonexistent);
        this->touch();
    }
    void apply_only(const ModelConfig &other, const t_config_option_keys &keys, bool ignore_nonexistent = false)
    {
        this->apply_only(other.get(), keys, ignore_nonexistent);
    }
    void apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false)
    {
        m_data.apply_only(other, keys, ignore_nonexistent);
        this->touch();
    }
    bool set_key_value(const std::string &opt_key, ConfigOption *opt)
    {
        bool out = m_data.set_key_value(opt_key, opt);
        this->touch();
        return out;
    }
    template<typename T>
    void set(const std::string &opt_key, T value)
    {
        m_data.set(opt_key, value, true);
        this->touch();
    }
    void set_deserialize(const t_config_option_key &opt_key, const std::string &str,
                         ConfigSubstitutionContext &substitution_context, bool append = false)
    {
        m_data.set_deserialize(opt_key, str, substitution_context, append);
        this->touch();
    }
    void set_deserialize_strict(const t_config_option_key &opt_key, const std::string &str, bool append = false)
    {
        m_data.set_deserialize_strict(opt_key, str, append);
        this->touch();
    }
    bool erase(const t_config_option_key &opt_key)
    {
        bool out = m_data.erase(opt_key);
        if (out)
            this->touch();
        return out;
    }
    // An own extruder above extruder_count becomes 0 (default), an override naming one is removed so
    // the value follows the print settings again. Returns the number of assignments reset.
    size_t reset_extruders_above(size_t extruder_count);
    // Whether reset_extruders_above(extruder_count) would reset anything
    bool has_extruders_above(size_t extruder_count) const;

    // Getters are thread safe.
    // The following implicit conversion breaks the Cereal serialization.
    //    operator const DynamicPrintConfig&() const throw() { return this->get(); }
    const DynamicPrintConfig &get() const throw() { return m_data; }
    bool empty() const throw() { return m_data.empty(); }
    size_t size() const throw() { return m_data.size(); }
    auto cbegin() const { return m_data.cbegin(); }
    auto cend() const { return m_data.cend(); }
    t_config_option_keys keys() const { return m_data.keys(); }
    bool has(const t_config_option_key &opt_key) const { return m_data.has(opt_key); }
    const ConfigOption *option(const t_config_option_key &opt_key) const { return m_data.option(opt_key); }
    int opt_int(const t_config_option_key &opt_key) const { return m_data.opt_int(opt_key); }
    // The extruder key, or 0 (the default extruder) when the config does not hold it
    int extruder() const { return has("extruder") ? opt_int("extruder") : 0; }
    double opt_float(const t_config_option_key &opt_key) const { return m_data.opt_float(opt_key); }
    std::string opt_serialize(const t_config_option_key &opt_key) const { return m_data.opt_serialize(opt_key); }

    // Return an optional timestamp of this object.
    // If the timestamp returned is non-zero, then the serialization framework will
    // only save this object on the Undo/Redo stack if the timestamp is different
    // from the timestmap of the object at the top of the Undo / Redo stack.
    virtual uint64_t timestamp() const throw() { return m_timestamp; }
    bool timestamp_matches(const ModelConfig &rhs) const throw() { return m_timestamp == rhs.m_timestamp; }
    // Not thread safe! Should not be called from other than the main thread!
    void touch() { m_timestamp = ++s_last_timestamp; }

private:
    friend class cereal::access;
    template<class Archive>
    void serialize(Archive &ar)
    {
        ar(m_timestamp);
        ar(m_data);
    }

    uint64_t m_timestamp{1};
    DynamicPrintConfig m_data;

    static uint64_t s_last_timestamp;
};

} // namespace Luminary

// Serialization through the Cereal library
namespace cereal
{
// Let cereal know that there are load / save non-member functions declared for DynamicPrintConfig, ignore serialize / load / save from parent class DynamicConfig.
template<class Archive>
struct specialize<Archive, Luminary::DynamicPrintConfig, cereal::specialization::non_member_load_save>
{
};

template<class Archive>
void load(Archive &archive, Luminary::DynamicPrintConfig &config)
{
    size_t cnt;
    archive(cnt);
    config.clear();
    for (size_t i = 0; i < cnt; ++i)
    {
        size_t serialization_key_ordinal;
        archive(serialization_key_ordinal);
        assert(serialization_key_ordinal > 0);
        auto it = Luminary::print_config_def.by_serialization_key_ordinal.find(serialization_key_ordinal);
        assert(it != Luminary::print_config_def.by_serialization_key_ordinal.end());
        config.set_key_value(it->second->opt_key, it->second->load_option_from_archive(archive));
    }
}

template<class Archive>
void save(Archive &archive, const Luminary::DynamicPrintConfig &config)
{
    size_t cnt = config.size();
    archive(cnt);
    for (auto it = config.cbegin(); it != config.cend(); ++it)
    {
        const Luminary::ConfigOptionDef *optdef = Luminary::print_config_def.get(it->first);
        assert(optdef != nullptr);
        assert(optdef->serialization_key_ordinal > 0);
        archive(optdef->serialization_key_ordinal);
        optdef->save_option_to_archive(archive, it->second.get());
    }
}
} // namespace cereal
